#include "pdf/read/object.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

namespace bro::pdf::read {

namespace {

constexpr int kDeepest = 64;   // arrays and dictionaries within one another

int hexDigit(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace

bool isSpace(int c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0; }
bool isDelimiter(int c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}

// ---- Object ----------------------------------------------------------------

Object Object::ofBool(bool v) {
    Object o;
    o.kind_ = Kind::Bool;
    o.num_ = v ? 1 : 0;
    return o;
}
Object Object::ofInt(int64_t v) {
    Object o;
    o.kind_ = Kind::Int;
    o.num_ = static_cast<double>(v);
    return o;
}
Object Object::ofReal(double v) {
    Object o;
    o.kind_ = Kind::Real;
    o.num_ = std::isfinite(v) ? v : 0;
    return o;
}
Object Object::ofText(Kind kind, std::string text) {
    Object o;
    o.kind_ = kind;
    o.p_ = std::make_shared<const std::string>(std::move(text));
    return o;
}
Object Object::ofRef(int num, int gen) {
    Object o;
    o.kind_ = Kind::Ref;
    o.num_ = num;
    o.gen_ = gen;
    return o;
}
Object Object::ofArray(std::vector<Object> items) {
    Object o;
    o.kind_ = Kind::Array;
    o.p_ = std::make_shared<const std::vector<Object>>(std::move(items));
    return o;
}
Object Object::ofDict(read::Dict dict) {
    Object o;
    o.kind_ = Kind::Dict;
    o.p_ = std::make_shared<const read::Dict>(std::move(dict));
    return o;
}
Object Object::ofStream(StreamBody body) {
    Object o;
    o.kind_ = Kind::Stream;
    o.p_ = std::make_shared<const StreamBody>(std::move(body));
    return o;
}
Object Object::end() {
    Object o;
    o.kind_ = Kind::End;
    return o;
}

double Object::number(double other) const { return isNumber() ? num_ : other; }
int Object::integer(int other) const {
    if (!isNumber()) return other;
    return static_cast<int>(std::clamp(num_, static_cast<double>(std::numeric_limits<int>::min()),
                                       static_cast<double>(std::numeric_limits<int>::max())));
}
bool Object::boolean(bool other) const { return kind_ == Kind::Bool ? num_ != 0 : other; }

const std::string& Object::text() const {
    static const std::string none;
    if (kind_ != Kind::String && kind_ != Kind::Name && kind_ != Kind::Keyword) return none;
    return *static_cast<const std::string*>(p_.get());
}
const std::vector<Object>& Object::items() const {
    static const std::vector<Object> none;
    return kind_ == Kind::Array ? *static_cast<const std::vector<Object>*>(p_.get()) : none;
}
const Dict& Object::dict() const {
    static const read::Dict none;
    if (kind_ == Kind::Dict) return *static_cast<const read::Dict*>(p_.get());
    if (kind_ == Kind::Stream) return static_cast<const StreamBody*>(p_.get())->dict;
    return none;
}
const StreamBody* Object::stream() const {
    return kind_ == Kind::Stream ? static_cast<const StreamBody*>(p_.get()) : nullptr;
}
Ref Object::ref() const { return kind_ == Kind::Ref ? Ref{static_cast<int>(num_), gen_} : Ref{}; }

// ---- Dict ------------------------------------------------------------------

const Object& Dict::operator[](std::string_view key) const {
    static const Object none;
    const auto it = std::lower_bound(entries_.begin(), entries_.end(), key,
                                     [](const auto& e, std::string_view k) { return std::string_view(e.first) < k; });
    return it != entries_.end() && it->first == key ? it->second : none;
}

void Dict::settle() {
    std::stable_sort(entries_.begin(), entries_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    size_t n = 0;
    for (size_t i = 0; i < entries_.size(); ++i) {
        if (i + 1 < entries_.size() && entries_[i + 1].first == entries_[i].first) continue;
        if (n != i) entries_[n] = std::move(entries_[i]);
        ++n;
    }
    entries_.resize(n);
}

// ---- Parser ----------------------------------------------------------------

void Parser::skipSpace() {
    while (at < size_) {
        if (isSpace(data_[at])) ++at;
        else if (data_[at] == '%') while (at < size_ && data_[at] != '\n' && data_[at] != '\r') ++at;
        else break;
    }
}

Object Parser::read(int depth) {
    skipSpace();
    if (at >= size_) return Object::end();
    const int c = data_[at];
    if ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.') return number();
    if (c == '/') return name();
    if (c == '(') return literal();
    if (c == '<' && !(at + 1 < size_ && data_[at + 1] == '<')) return hex();
    if (c == '[' || c == '<') {
        at += c == '[' ? 1 : 2;
        if (depth >= kDeepest) {
            at = size_;
            return Object::end();
        }
        std::vector<Object> items;
        const std::string_view close = c == '[' ? "]" : ">>";
        for (;;) {
            const size_t before = at;
            Object o = read(depth + 1);
            if (o.kind() == Object::Kind::End) break;
            if (o.kind() == Object::Kind::Keyword) {
                if (o.text() == close) break;
                // The end was left out: what follows is not part of it.
                if (o.text() == "endobj" || o.text() == "stream") {
                    at = before;
                    break;
                }
                continue;
            }
            items.push_back(std::move(o));
        }
        if (c == '[') return Object::ofArray(std::move(items));
        read::Dict d;
        for (size_t i = 0; i + 1 < items.size();) {
            if (!items[i].isName()) { ++i; continue; }
            d.add(items[i].text(), std::move(items[i + 1]));
            i += 2;
        }
        d.settle();
        return Object::ofDict(std::move(d));
    }
    if (c == '>' && at + 1 < size_ && data_[at + 1] == '>') {
        at += 2;
        return Object::ofText(Object::Kind::Keyword, ">>");
    }
    if (isDelimiter(c)) {
        ++at;
        return Object::ofText(Object::Kind::Keyword, std::string(1, static_cast<char>(c)));
    }
    const size_t from = at;
    while (at < size_ && !isSpace(data_[at]) && !isDelimiter(data_[at])) ++at;
    std::string word(reinterpret_cast<const char*>(data_ + from), std::min<size_t>(at - from, 128));
    if (word == "true") return Object::ofBool(true);
    if (word == "false") return Object::ofBool(false);
    if (word == "null") return {};
    return Object::ofText(Object::Kind::Keyword, std::move(word));
}

Object Parser::number() {
    bool negative = false, real = false, digits = false;
    while (at < size_ && (data_[at] == '+' || data_[at] == '-')) negative = data_[at++] == '-' || negative;
    double v = 0, unit = 1;
    for (; at < size_; ++at) {
        const int c = data_[at];
        if (c >= '0' && c <= '9') {
            digits = true;
            if (!real) v = v * 10 + (c - '0');
            else if (unit > 1e-12) v += (c - '0') * (unit *= 0.1);
        } else if (c == '.' && !real) {
            real = true;
        } else if (c == '-' && digits) {
            // "12-34", from writers that lost a space: the first is meant.
            while (at < size_ && !isSpace(data_[at]) && !isDelimiter(data_[at])) ++at;
            break;
        } else {
            break;
        }
    }
    if (negative) v = -v;
    if (real) return Object::ofReal(v);
    if (std::fabs(v) > 9e15) return Object::ofReal(v);
    Object ref;
    if (refs_ && digits && !negative && v < 2147483647.0 && reference(static_cast<int>(v), ref)) return ref;
    return Object::ofInt(static_cast<int64_t>(v));
}

bool Parser::reference(int num, Object& out) {
    size_t p = at;
    const auto spaces = [&] {
        const size_t from = p;
        while (p < size_ && isSpace(data_[p]) && p - from < 32) ++p;
        return p > from;
    };
    if (!spaces()) return false;
    int gen = 0;
    const size_t digits = p;
    while (p < size_ && data_[p] >= '0' && data_[p] <= '9' && p - digits < 6) gen = gen * 10 + (data_[p++] - '0');
    if (p == digits || !spaces()) return false;
    if (p >= size_ || data_[p] != 'R') return false;
    if (p + 1 < size_ && !isSpace(data_[p + 1]) && !isDelimiter(data_[p + 1])) return false;
    at = p + 1;
    out = Object::ofRef(num, gen);
    return true;
}

Object Parser::literal() {
    std::string s;
    int depth = 1;
    ++at;
    while (at < size_) {
        int c = data_[at++];
        if (c == '(') ++depth;
        else if (c == ')') {
            if (--depth == 0) break;
        } else if (c == '\r') {
            if (at < size_ && data_[at] == '\n') ++at;
            c = '\n';
        } else if (c == '\\') {
            if (at >= size_) break;
            c = data_[at++];
            switch (c) {
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case '\r':
                if (at < size_ && data_[at] == '\n') ++at;
                continue;
            case '\n': continue;
            default:
                if (c >= '0' && c <= '7') {
                    int v = c - '0';
                    for (int i = 0; i < 2 && at < size_ && data_[at] >= '0' && data_[at] <= '7'; ++i) v = v * 8 + (data_[at++] - '0');
                    c = v & 255;
                }
            }
        }
        s.push_back(static_cast<char>(c));
    }
    return Object::ofText(Object::Kind::String, std::move(s));
}

Object Parser::hex() {
    std::string s;
    int high = -1;
    ++at;
    while (at < size_) {
        const int c = data_[at++];
        if (c == '>') break;
        const int d = hexDigit(c);
        if (d < 0) continue;
        if (high < 0) high = d;
        else {
            s.push_back(static_cast<char>(high << 4 | d));
            high = -1;
        }
    }
    if (high >= 0) s.push_back(static_cast<char>(high << 4));
    return Object::ofText(Object::Kind::String, std::move(s));
}

Object Parser::name() {
    std::string s;
    ++at;
    while (at < size_ && !isSpace(data_[at]) && !isDelimiter(data_[at])) {
        int c = data_[at++];
        if (c == '#' && at + 1 < size_) {
            const int a = hexDigit(data_[at]), b = hexDigit(data_[at + 1]);
            if (a >= 0 && b >= 0) {
                c = a << 4 | b;
                at += 2;
            }
        }
        s.push_back(static_cast<char>(c));
    }
    return Object::ofText(Object::Kind::Name, std::move(s));
}

// ---- Text ------------------------------------------------------------------

void appendUtf8(std::string& out, char32_t c) {
    if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 0xFFFD;
    if (c < 0x80) {
        out.push_back(static_cast<char>(c));
    } else if (c < 0x800) {
        out.push_back(static_cast<char>(0xC0 | c >> 6));
        out.push_back(static_cast<char>(0x80 | (c & 63)));
    } else if (c < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | c >> 12));
        out.push_back(static_cast<char>(0x80 | (c >> 6 & 63)));
        out.push_back(static_cast<char>(0x80 | (c & 63)));
    } else {
        out.push_back(static_cast<char>(0xF0 | c >> 18));
        out.push_back(static_cast<char>(0x80 | (c >> 12 & 63)));
        out.push_back(static_cast<char>(0x80 | (c >> 6 & 63)));
        out.push_back(static_cast<char>(0x80 | (c & 63)));
    }
}

std::u32string fromUtf8(std::string_view s) {
    std::u32string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const uint8_t c = static_cast<uint8_t>(s[i++]);
        int more = c >= 0xF0 && c < 0xF8 ? 3 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xC0 && c < 0xE0 ? 1 : 0;
        if (c < 0x80) {
            out.push_back(c);
            continue;
        }
        if (!more) {
            out.push_back(0xFFFD);
            continue;
        }
        char32_t v = c & (0x3F >> more);
        bool good = true;
        for (; more; --more) {
            if (i >= s.size() || (static_cast<uint8_t>(s[i]) & 0xC0) != 0x80) {
                good = false;
                break;
            }
            v = v << 6 | (static_cast<uint8_t>(s[i++]) & 63);
        }
        out.push_back(good && v <= 0x10FFFF ? v : 0xFFFD);
    }
    return out;
}

std::string textString(const std::string& s) {
    std::string out;
    const auto byte = [&](size_t i) { return static_cast<char32_t>(static_cast<uint8_t>(s[i])); };
    if (s.size() >= 2 && ((byte(0) == 0xFE && byte(1) == 0xFF) || (byte(0) == 0xFF && byte(1) == 0xFE))) {
        const bool big = byte(0) == 0xFE;
        const auto unit = [&](size_t i) { return big ? byte(i) << 8 | byte(i + 1) : byte(i + 1) << 8 | byte(i); };
        for (size_t i = 2; i + 1 < s.size(); i += 2) {
            char32_t c = unit(i);
            if (c == 0x1B) {   // a language, between two escapes
                size_t end = i + 2;
                while (end + 1 < s.size() && unit(end) != 0x1B) end += 2;
                if (end + 1 < s.size()) i = end;
                continue;
            }
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < s.size()) {
                const char32_t low = unit(i + 2);
                if (low >= 0xDC00 && low < 0xE000) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
                    i += 2;
                }
            }
            appendUtf8(out, c);
        }
        return out;
    }
    if (s.size() >= 3 && byte(0) == 0xEF && byte(1) == 0xBB && byte(2) == 0xBF) {
        for (char32_t c : fromUtf8(std::string_view(s).substr(3))) appendUtf8(out, c);
        return out;
    }
    static constexpr char16_t k18[] = {0x02D8, 0x02C7, 0x02C6, 0x02D9, 0x02DD, 0x02DB, 0x02DA, 0x02DC};
    static constexpr char16_t k80[] = {0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044, 0x2039, 0x203A, 0x2212,
                                       0x2030, 0x201E, 0x201C, 0x201D, 0x2018, 0x2019, 0x201A, 0x2122, 0xFB01, 0xFB02, 0x0141,
                                       0x0152, 0x0160, 0x0178, 0x017D, 0x0131, 0x0142, 0x0153, 0x0161, 0x017E, 0xFFFD, 0x20AC};
    for (size_t i = 0; i < s.size(); ++i) {
        const char32_t c = byte(i);
        if (c >= 0x18 && c < 0x20) appendUtf8(out, k18[c - 0x18]);
        else if (c >= 0x80 && c < 0x80 + std::size(k80)) appendUtf8(out, k80[c - 0x80]);
        else if (c) appendUtf8(out, c);
    }
    return out;
}

char32_t foldCase(char32_t c) {
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x1E00 && c <= 0x1E95) || (c >= 0x1EA0 && c <= 0x1EFF))
        return c | 1;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return c & 1 ? c + 1 : c;
    if (c == 0x178) return 0xFF;
    if (c >= 0x391 && c <= 0x3A9) return c + 32;
    if (c == 0x3C2) return 0x3C3;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    return c;
}

} // namespace bro::pdf::read
