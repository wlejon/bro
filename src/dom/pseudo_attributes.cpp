// See pseudo_attributes.h.

#include "dom/pseudo_attributes.h"

#include <cstddef>
#include <cstdint>

namespace bro::dom {

namespace {

constexpr char32_t kBad = 0xFFFFFFFFu;

// The character at `at`, which moves past it; kBad for what is not UTF-8.
char32_t next(std::string_view s, size_t& at) {
    const auto lead = static_cast<unsigned char>(s[at++]);
    if (lead < 0x80) return lead;
    const int more = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
    if (more == 0 || at + static_cast<size_t>(more) > s.size()) return kBad;
    char32_t c = lead & (0x3Fu >> more);
    for (int i = 0; i < more; ++i) {
        const auto b = static_cast<unsigned char>(s[at++]);
        if ((b & 0xC0) != 0x80) return kBad;
        c = (c << 6) | (b & 0x3Fu);
    }
    return c;
}

void append(std::string& out, char32_t c) {
    if (c < 0x80) {
        out += static_cast<char>(c);
        return;
    }
    if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
    } else {
        if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        }
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    }
    out += static_cast<char>(0x80 | (c & 0x3F));
}

bool isChar(char32_t c) {
    return c == 9 || c == 10 || c == 13 || (c >= 0x20 && c <= 0xD7FF) || (c >= 0xE000 && c <= 0xFFFD) ||
           (c >= 0x10000 && c <= 0x10FFFF);
}

bool isNameStart(char32_t c) {
    struct Span { char32_t first, last; };
    static constexpr Span kSpans[] = {
        {':', ':'},         {'A', 'Z'},         {'_', '_'},         {'a', 'z'},         {0xC0, 0xD6},
        {0xD8, 0xF6},       {0xF8, 0x2FF},      {0x370, 0x37D},     {0x37F, 0x1FFF},    {0x200C, 0x200D},
        {0x2070, 0x218F},   {0x2C00, 0x2FEF},   {0x3001, 0xD7FF},   {0xF900, 0xFDCF},   {0xFDF0, 0xFFFD},
        {0x10000, 0xEFFFF}};
    for (const Span& s : kSpans)
        if (c >= s.first && c <= s.last) return true;
    return false;
}

bool isNameChar(char32_t c) {
    return isNameStart(c) || c == '-' || c == '.' || (c >= '0' && c <= '9') || c == 0xB7 || (c >= 0x300 && c <= 0x36F) ||
           c == 0x203F || c == 0x2040;
}

struct Reader {
    std::string_view s;
    size_t at = 0;

    bool space() {
        const size_t from = at;
        while (at < s.size() && (s[at] == ' ' || s[at] == '\t' || s[at] == '\n' || s[at] == '\r')) ++at;
        return at > from;
    }

    bool name(std::string& out) {
        const size_t from = at;
        while (at < s.size()) {
            size_t after = at;
            const char32_t c = next(s, after);
            if (!(at == from ? isNameStart(c) : isNameChar(c))) break;
            at = after;
        }
        out.assign(s.substr(from, at - from));
        return at > from;
    }

    // At the '&'.
    bool reference(std::string& out) {
        const size_t end = s.find(';', at);
        if (end == std::string_view::npos) return false;
        std::string_view ref = s.substr(at + 1, end - at - 1);
        at = end + 1;
        if (ref.empty() || ref[0] != '#') {
            const char c = ref == "amp" ? '&' : ref == "lt" ? '<' : ref == "gt" ? '>' : ref == "quot" ? '"' : ref == "apos" ? '\'' : 0;
            if (c) out += c;
            return c != 0;
        }
        ref.remove_prefix(1);
        const bool hex = !ref.empty() && ref[0] == 'x';
        if (hex) ref.remove_prefix(1);
        if (ref.empty()) return false;
        uint32_t code = 0;
        for (const char c : ref) {
            uint32_t digit = 0;
            if (c >= '0' && c <= '9') digit = static_cast<uint32_t>(c - '0');
            else if (hex && c >= 'a' && c <= 'f') digit = static_cast<uint32_t>(c - 'a') + 10;
            else if (hex && c >= 'A' && c <= 'F') digit = static_cast<uint32_t>(c - 'A') + 10;
            else return false;
            code = code * (hex ? 16u : 10u) + digit;
            if (code > 0x10FFFF) return false;
        }
        if (!isChar(code)) return false;
        append(out, code);
        return true;
    }

    bool value(std::string& out) {
        if (at >= s.size() || (s[at] != '"' && s[at] != '\'')) return false;
        const char quote = s[at++];
        while (at < s.size()) {
            const char c = s[at];
            if (c == quote) {
                ++at;
                return true;
            }
            if (c == '<') return false;
            if (c == '&') {
                if (!reference(out)) return false;
                continue;
            }
            const size_t from = at;
            if (!isChar(next(s, at))) return false;
            out.append(s.substr(from, at - from));
        }
        return false;
    }
};

}  // namespace

PseudoAttributes parsePseudoAttributes(std::string_view data) {
    PseudoAttributes out;
    Reader r{data};
    r.space();
    bool apart = true;
    while (r.at < data.size()) {
        std::string name, value;
        if (!apart || !r.name(name)) return {};
        r.space();
        if (r.at >= data.size() || data[r.at] != '=') return {};
        ++r.at;
        r.space();
        if (!r.value(value)) return {};
        for (const auto& known : out)
            if (known.first == name) return {};
        out.emplace_back(std::move(name), std::move(value));
        apart = r.space();
    }
    return out;
}

std::string writePseudoAttributes(const PseudoAttributes& attributes) {
    std::string out;
    for (const auto& [name, value] : attributes) {
        if (!out.empty()) out += ' ';
        out += name + "=\"";
        for (const char c : value) {
            if (c == '&') out += "&amp;";
            else if (c == '"') out += "&quot;";
            else if (c == '<') out += "&lt;";
            else if (c == '>') out += "&gt;";
            else out += c;
        }
        out += '"';
    }
    return out;
}

bool isXmlName(std::string_view name) {
    Reader r{name};
    std::string whole;
    return r.name(whole) && r.at == name.size();
}

bool isXmlText(std::string_view text) {
    for (size_t at = 0; at < text.size();)
        if (!isChar(next(text, at))) return false;
    return true;
}

}  // namespace bro::dom
