#include "pdf/write/doc.h"

#include <miniz.h>

#include <cmath>
#include <cstdio>
#include <initializer_list>

namespace bro::pdf::write {

std::string num(double v, int decimals) {
    if (!std::isfinite(v)) v = 0;
    if (v > 1e9) v = 1e9;
    if (v < -1e9) v = -1e9;
    // By hand, so that no locale can put a comma in it.
    int64_t scale = 1;
    for (int k = 0; k < decimals; ++k) scale *= 10;
    int64_t n = std::llround(v * double(scale));
    std::string out;
    if (n < 0) {
        out += '-';
        n = -n;
    }
    out += std::to_string(n / scale);
    int64_t rest = n % scale;
    if (rest != 0) {
        std::string digits = std::to_string(rest);
        digits.insert(0, size_t(decimals) - digits.size(), '0');
        while (digits.back() == '0') digits.pop_back();
        out += '.';
        out += digits;
    }
    return out;
}

void putNums(std::string& out, std::initializer_list<double> v, int decimals) {
    for (double d : v) {
        out += num(d, decimals);
        out += ' ';
    }
}

std::string literal(std::string_view bytes) {
    std::string out = "(";
    for (char ch : bytes) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == '(' || c == ')' || c == '\\') {
            out += '\\';
            out += ch;
        } else if (c < 0x20 || c >= 0x7f) {
            char buf[8];
            std::snprintf(buf, sizeof buf, "\\%03o", c);
            out += buf;
        } else {
            out += ch;
        }
    }
    return out + ")";
}

std::string hexString(std::string_view bytes) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "<";
    for (char ch : bytes) {
        const auto c = static_cast<unsigned char>(ch);
        out += kHex[c >> 4];
        out += kHex[c & 15];
    }
    return out + ">";
}

namespace {

// The next character of `s` from `i` on, U+FFFD for a byte that starts none.
char32_t nextChar(std::string_view s, size_t& i) {
    const auto at = [&](size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned char c = at(i++);
    if (c < 0x80) return c;
    int more = 0;
    char32_t v = 0;
    if (c >= 0xC2 && c < 0xE0) more = 1, v = c & 0x1F;
    else if (c >= 0xE0 && c < 0xF0) more = 2, v = c & 0x0F;
    else if (c >= 0xF0 && c < 0xF5) more = 3, v = c & 0x07;
    else return 0xFFFD;
    if (i + size_t(more) > s.size()) return 0xFFFD;
    for (int k = 0; k < more; ++k) {
        if ((at(i + size_t(k)) & 0xC0) != 0x80) return 0xFFFD;
        v = v << 6 | (at(i + size_t(k)) & 0x3F);
    }
    if (v > 0x10FFFF || (v >= 0xD800 && v < 0xE000)) return 0xFFFD;
    i += size_t(more);
    return v;
}

void put16(std::string& out, unsigned v) {
    out += char(v >> 8 & 0xFF);
    out += char(v & 0xFF);
}

} // namespace

std::string utf16be(std::string_view utf8) {
    std::string out;
    for (size_t i = 0; i < utf8.size();) {
        const char32_t c = nextChar(utf8, i);
        if (c >= 0x10000) {
            put16(out, 0xD800 + unsigned((c - 0x10000) >> 10));
            put16(out, 0xDC00 + unsigned((c - 0x10000) & 0x3FF));
        } else {
            put16(out, unsigned(c));
        }
    }
    return out;
}

std::string utf8Of(char32_t c) {
    std::string out;
    if (c < 0x80) {
        out += char(c);
    } else if (c < 0x800) {
        out += char(0xC0 | c >> 6);
        out += char(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += char(0xE0 | c >> 12);
        out += char(0x80 | (c >> 6 & 0x3F));
        out += char(0x80 | (c & 0x3F));
    } else {
        out += char(0xF0 | c >> 18);
        out += char(0x80 | (c >> 12 & 0x3F));
        out += char(0x80 | (c >> 6 & 0x3F));
        out += char(0x80 | (c & 0x3F));
    }
    return out;
}

std::string textString(std::string_view utf8) {
    for (char ch : utf8)
        if (static_cast<unsigned char>(ch) >= 0x7f || (static_cast<unsigned char>(ch) < 0x20 && ch != '\n' && ch != '\t'))
            return hexString("\xFE\xFF" + utf16be(utf8));
    return literal(utf8);
}

std::string name(std::string_view text) {
    std::string out = "/";
    for (char ch : text) {
        const auto c = static_cast<unsigned char>(ch);
        const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' ||
                           c == '_' || c == '.' || c == '+' || c == ',';
        if (plain) {
            out += ch;
        } else {
            char buf[4];
            std::snprintf(buf, sizeof buf, "#%02X", c);
            out += buf;
        }
    }
    return out;
}

std::string deflate(std::string_view bytes) {
    mz_ulong size = mz_compressBound(mz_ulong(bytes.size()));
    std::string out(size_t(size), '\0');
    if (mz_compress2(reinterpret_cast<unsigned char*>(out.data()), &size,
                     reinterpret_cast<const unsigned char*>(bytes.data()), mz_ulong(bytes.size()), 6) != MZ_OK)
        return {};
    out.resize(size_t(size));
    return out;
}

uint64_t hash64(std::string_view bytes, uint64_t seed) {
    uint64_t h = seed;
    for (char ch : bytes) {
        h ^= static_cast<unsigned char>(ch);
        h *= 0x100000001b3ull;
    }
    return h;
}

int Doc::reserve() {
    bodies_.emplace_back();
    return int(bodies_.size());
}

void Doc::set(int id, std::string body) { bodies_[size_t(id - 1)] = std::move(body); }

int Doc::add(std::string body) {
    bodies_.push_back(std::move(body));
    return int(bodies_.size());
}

void Doc::setStream(int id, std::string_view dict, std::string_view data, bool compress) {
    std::string packed;
    if (compress && data.size() > 64) packed = deflate(data);
    const bool use = !packed.empty() && packed.size() < data.size();
    const std::string_view bytes = use ? std::string_view(packed) : data;
    std::string body = "<< ";
    body += dict;
    if (use) body += " /Filter /FlateDecode";
    body += " /Length " + std::to_string(bytes.size()) + " >>\nstream\n";
    body += bytes;
    body += "\nendstream";
    set(id, std::move(body));
}

int Doc::addStream(std::string_view dict, std::string_view data, bool compress) {
    const int id = reserve();
    setStream(id, dict, data, compress);
    return id;
}

std::string Doc::finish(int catalog, int info) {
    std::string out = "%PDF-1.7\n%\xE2\xE3\xCF\xD3\n";
    std::vector<size_t> at;
    at.reserve(bodies_.size());
    for (size_t k = 0; k < bodies_.size(); ++k) {
        at.push_back(out.size());
        out += std::to_string(k + 1) + " 0 obj\n";
        out += bodies_[k].empty() ? std::string("null") : bodies_[k];
        out += "\nendobj\n";
    }
    const uint64_t h1 = hash64(out), h2 = hash64(out, 0x9e3779b97f4a7c15ull);
    std::string id;
    for (int k = 56; k >= 0; k -= 8) id += char(h1 >> k & 0xFF);
    for (int k = 56; k >= 0; k -= 8) id += char(h2 >> k & 0xFF);
    id = hexString(id);

    const size_t table = out.size();
    out += "xref\n0 " + std::to_string(bodies_.size() + 1) + "\n0000000000 65535 f \n";
    for (size_t offset : at) {
        char line[24];
        std::snprintf(line, sizeof line, "%010llu 00000 n \n", static_cast<unsigned long long>(offset));
        out += line;
    }
    out += "trailer\n<< /Size " + std::to_string(bodies_.size() + 1) + " /Root " + ref(catalog) + " /Info " + ref(info) +
           " /ID [" + id + " " + id + "] >>\nstartxref\n" + std::to_string(table) + "\n%%EOF\n";
    return out;
}

} // namespace bro::pdf::write
