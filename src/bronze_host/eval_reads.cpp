#include "bronze_host/eval_reads.h"
#include "bronze_host/host_list_iteration.h"
#include "util/from_chars.h"

#include <charconv>
#include <cstdint>
#include <string>
#include <system_error>
#include <vector>

namespace bro::bronze_host {

namespace ev = bronze::embed;
using Value = bronze::Value;

namespace {

constexpr size_t kMaxText = 1024;
constexpr int kMaxDepth = 16;

struct Step {
    std::string name;    // the member's name, or
    uint32_t index = 0;  // its index
    bool indexed = false;
};

struct Read {
    enum class Kind { Undefined, Null, True, False, Number, String, Global, Array } kind = Kind::Undefined;
    double number = 0;
    std::string text;         // a string's characters, a global's name
    std::vector<Read> items;  // an array's
    std::vector<Step> path;   // the members read from it, in order
};

bool isNameStart(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
}
bool isDigit(char c) { return c >= '0' && c <= '9'; }
bool isNamePart(char c) { return isNameStart(c) || isDigit(c); }

// The whole text or nothing: a character this grammar has no place for
// (an operator, a call, a comment, an escape, a non-ASCII name) fails it.
class Parser {
public:
    explicit Parser(std::string_view text) : s_(text) {}

    bool program(Read& out) {
        if (!expression(out, 0)) return false;
        space();
        if (peek() == ';') {
            ++i_;
            space();
        }
        return i_ == s_.size();
    }

private:
    char peek() const { return i_ < s_.size() ? s_[i_] : '\0'; }

    void space() {
        while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\t' || s_[i_] == '\n' || s_[i_] == '\r')) ++i_;
    }

    bool name(std::string& out) {
        if (!isNameStart(peek())) return false;
        const size_t start = i_;
        while (i_ < s_.size() && isNamePart(s_[i_])) ++i_;
        out.assign(s_.substr(start, i_ - start));
        return true;
    }

    bool string(std::string& out) {
        const char quote = peek();
        const size_t start = ++i_;
        while (i_ < s_.size() && s_[i_] != quote) {
            if (s_[i_] == '\\' || s_[i_] == '\n' || s_[i_] == '\r') return false;
            ++i_;
        }
        if (i_ == s_.size()) return false;
        out.assign(s_.substr(start, i_ - start));
        ++i_;
        return true;
    }

    // Decimal, with a fraction and an exponent, or hexadecimal.
    bool number(double& out) {
        const char* first = s_.data() + i_;
        const char* last = s_.data() + s_.size();
        const char* end = first;
        if (last - first > 2 && first[0] == '0' && (first[1] == 'x' || first[1] == 'X')) {
            uint32_t bits = 0;
            const auto r = std::from_chars(first + 2, last, bits, 16);
            if (r.ec != std::errc()) return false;
            out = bits;
            end = r.ptr;
        } else {
            if (first[0] == '0' && last - first > 1 && isDigit(first[1])) return false;
            const auto r = util::from_chars(first, last, out);
            if (r.ec != std::errc()) return false;
            end = r.ptr;
        }
        i_ += static_cast<size_t>(end - first);
        return !isNamePart(peek()) && peek() != '.';
    }

    bool index(uint32_t& out) {
        if (peek() == '0' && i_ + 1 < s_.size() && isDigit(s_[i_ + 1])) return false;
        const char* first = s_.data() + i_;
        const auto r = std::from_chars(first, s_.data() + s_.size(), out);
        if (r.ec != std::errc() || out == UINT32_MAX) return false;
        i_ += static_cast<size_t>(r.ptr - first);
        return true;
    }

    bool array(Read& out, int depth) {
        out.kind = Read::Kind::Array;
        ++i_;
        space();
        if (peek() == ']') {
            ++i_;
            return true;
        }
        for (;;) {
            if (!expression(out.items.emplace_back(), depth + 1)) return false;
            space();
            const char c = peek();
            ++i_;
            if (c == ']') return true;
            if (c != ',') return false;
        }
    }

    bool expression(Read& out, int depth) {
        if (depth > kMaxDepth) return false;
        space();
        const char c = peek();
        if (c == '-' || isDigit(c)) {
            if (c == '-') ++i_;
            if (!isDigit(peek())) return false;
            out.kind = Read::Kind::Number;
            if (!number(out.number)) return false;
            if (c == '-') out.number = -out.number;
            return true;
        }
        if (c == '"' || c == '\'') {
            out.kind = Read::Kind::String;
            if (!string(out.text)) return false;
        } else if (c == '[') {
            if (!array(out, depth)) return false;
        } else {
            if (!name(out.text)) return false;
            if (out.text == "null") out.kind = Read::Kind::Null;
            else if (out.text == "true") out.kind = Read::Kind::True;
            else if (out.text == "false") out.kind = Read::Kind::False;
            else if (out.text == "undefined") out.kind = Read::Kind::Undefined;
            else if (out.text == "this") return false;
            else out.kind = Read::Kind::Global;
        }
        return members(out.path);
    }

    bool members(std::vector<Step>& path) {
        for (;;) {
            space();
            if (peek() == '.') {
                ++i_;
                space();
                if (!name(path.emplace_back().name)) return false;
            } else if (peek() == '[') {
                ++i_;
                space();
                Step& step = path.emplace_back();
                if (peek() == '"' || peek() == '\'') {
                    if (!string(step.name)) return false;
                } else {
                    step.indexed = true;
                    if (!index(step.index)) return false;
                }
                space();
                if (peek() != ']') return false;
                ++i_;
            } else {
                return true;
            }
        }
    }

    std::string_view s_;
    size_t i_ = 0;
};

// Asked of every name before the first member is read, so a text that is
// handed on has run no getter.
bool globalsFound(const Read& read) {
    if (read.kind == Read::Kind::Global && !ev::globalValue(read.text).found) return false;
    for (const Read& item : read.items) {
        if (!globalsFound(item)) return false;
    }
    return true;
}

Value member(Value baseIn, const Step& step) {
    const ev::Persistent base(baseIn);
    if (ev::isNull(base.get()) || ev::isUndefined(base.get())) {
        return ev::throwTypeError(std::string("Cannot read properties of ") +
                                  (ev::isNull(base.get()) ? "null" : "undefined") + " (reading '" +
                                  (step.indexed ? std::to_string(step.index) : step.name) + "')");
    }
    if (!ev::isObject(base.get())) {
        return step.indexed ? ev::getElement(base.get(), step.index) : ev::getProperty(base.get(), step.name);
    }
    // Through Reflect.get, which answers what a getter throws.
    const ev::Persistent key(step.indexed ? ev::fromDouble(step.index) : ev::fromUtf8(step.name));
    return reflectGet(base.get(), key.get(), base.get());
}

Value valueOf(const Read& read) {
    ev::Persistent value;
    switch (read.kind) {
        case Read::Kind::Undefined: value.set(ev::undefined()); break;
        case Read::Kind::Null: value.set(ev::null()); break;
        case Read::Kind::True: value.set(ev::fromBool(true)); break;
        case Read::Kind::False: value.set(ev::fromBool(false)); break;
        case Read::Kind::Number: value.set(ev::fromDouble(read.number)); break;
        case Read::Kind::String: value.set(ev::fromUtf8(read.text)); break;
        case Read::Kind::Global: value.set(ev::globalValue(read.text).value); break;
        case Read::Kind::Array: {
            value.set(ev::makeArray());
            for (size_t i = 0; i < read.items.size(); ++i) {
                const ev::Persistent item(valueOf(read.items[i]));
                ev::setElement(value.get(), static_cast<uint32_t>(i), item.get());
            }
            break;
        }
    }
    for (const Step& step : read.path) value.set(member(value.get(), step));
    return value.get();
}

}  // namespace

std::optional<Value> evalReads(std::string_view code) {
    if (code.size() > kMaxText) return std::nullopt;
    Read read;
    if (!Parser(code).program(read) || !globalsFound(read)) return std::nullopt;
    return valueOf(read);
}

}  // namespace bro::bronze_host
