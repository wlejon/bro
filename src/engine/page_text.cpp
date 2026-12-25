// A page's encoding (page_text.h): HTML's "encoding sniffing algorithm" with
// its prescan of <meta>, and XML's declaration.

#include "engine/page_text.h"

#include "api/text_codec.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bro::engine {

namespace {

using brokit::api::TextEncoding;

constexpr size_t kPrescan = 1024;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

// `lowered` at `at` in `s`, whatever the case there.
bool startsWith(std::string_view s, size_t at, std::string_view lowered) {
    if (at > s.size() || s.size() - at < lowered.size()) return false;
    for (size_t i = 0; i < lowered.size(); ++i)
        if (lower(s[at + i]) != lowered[i]) return false;
    return true;
}

// HTML "extracting a character encoding from a meta element", and a MIME
// type's charset parameter, which is found the same way.
std::string charsetIn(std::string_view s) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (!startsWith(s, i, "charset")) continue;
        size_t at = i + 7;
        while (at < s.size() && isSpace(s[at])) ++at;
        if (at >= s.size() || s[at] != '=') continue;
        ++at;
        while (at < s.size() && isSpace(s[at])) ++at;
        if (at >= s.size()) return {};
        if (s[at] == '"' || s[at] == '\'') {
            const size_t end = s.find(s[at], at + 1);
            return end == std::string_view::npos ? std::string() : std::string(s.substr(at + 1, end - at - 1));
        }
        size_t end = at;
        while (end < s.size() && !isSpace(s[end]) && s[end] != ';') ++end;
        return std::string(s.substr(at, end - at));
    }
    return {};
}

// The prescan's reader of a tag's attributes, from after its name: each name
// (lowered) and value; false at the tag's end.
bool nextAttribute(std::string_view s, size_t& at, std::string& name, std::string& value) {
    name.clear();
    value.clear();
    while (at < s.size() && (isSpace(s[at]) || s[at] == '/')) ++at;
    if (at >= s.size() || s[at] == '>') return false;
    while (at < s.size() && !isSpace(s[at]) && s[at] != '/' && s[at] != '>' && (s[at] != '=' || name.empty()))
        name += lower(s[at++]);
    while (at < s.size() && isSpace(s[at])) ++at;
    if (at >= s.size() || s[at] != '=') return true;
    ++at;
    while (at < s.size() && isSpace(s[at])) ++at;
    if (at >= s.size()) return true;
    if (s[at] == '"' || s[at] == '\'') {
        const char quote = s[at++];
        while (at < s.size() && s[at] != quote) value += s[at++];
        if (at < s.size()) ++at;
        return true;
    }
    while (at < s.size() && !isSpace(s[at]) && s[at] != '>') value += s[at++];
    return true;
}

// A page cannot say in ASCII that it is in UTF-16: it is in UTF-8 then.
std::optional<TextEncoding> declared(std::string_view label) {
    std::optional<TextEncoding> e = brokit::api::encodingOfLabel(label);
    if (e == TextEncoding::Utf16Be || e == TextEncoding::Utf16Le) return TextEncoding::Utf8;
    if (e == TextEncoding::XUserDefined) return TextEncoding::Windows1252;
    return e;
}

std::optional<TextEncoding> prescan(std::string_view s) {
    s = s.substr(0, kPrescan);
    for (size_t at = 0; at < s.size(); ++at) {
        if (s[at] != '<') continue;
        if (startsWith(s, at, "<!--")) {
            // (`<!-->` is a whole comment: its dashes may be the opening's.)
            const size_t end = s.find("-->", at + 2);
            if (end == std::string_view::npos) return std::nullopt;
            at = end + 2;
            continue;
        }
        const char after = at + 5 < s.size() ? s[at + 5] : '\0';
        if (startsWith(s, at, "<meta") && (isSpace(after) || after == '/')) {
            size_t p = at + 5;
            std::string name, value;
            std::vector<std::string> seen;
            bool pragma = false;
            std::optional<bool> needsPragma;
            std::optional<TextEncoding> found;
            while (nextAttribute(s, p, name, value)) {
                if (std::find(seen.begin(), seen.end(), name) != seen.end()) continue;
                seen.push_back(name);
                if (name == "http-equiv") {
                    pragma = util::toLower(value) == "content-type";
                } else if (name == "content" && !found) {
                    if (const std::string label = charsetIn(value); !label.empty()) {
                        found = declared(label);
                        if (found) needsPragma = true;
                    }
                } else if (name == "charset") {
                    found = declared(value);
                    needsPragma = false;
                }
            }
            // One the bytes ended in does not count.
            if (p < s.size() && found && needsPragma && (!*needsPragma || pragma)) return found;
            at = p;
            continue;
        }
        const size_t letter = at + (at + 1 < s.size() && s[at + 1] == '/' ? 2 : 1);
        const char first = letter < s.size() ? lower(s[letter]) : '\0';
        if (first >= 'a' && first <= 'z') {
            size_t p = letter;
            while (p < s.size() && !isSpace(s[p]) && s[p] != '>') ++p;
            std::string name, value;
            while (nextAttribute(s, p, name, value)) {}
            at = p;
        } else if (at + 1 < s.size() && (s[at + 1] == '!' || s[at + 1] == '/' || s[at + 1] == '?')) {
            const size_t end = s.find('>', at);
            if (end == std::string_view::npos) return std::nullopt;
            at = end;
        }
    }
    return std::nullopt;
}

// <?xml version="1.0" encoding="..."?>, which is the first thing there.
std::optional<TextEncoding> xmlDeclaration(std::string_view s) {
    if (s.substr(0, 5) != "<?xml") return std::nullopt;
    const std::string_view head = s.substr(0, s.find("?>"));
    size_t at = 5;
    std::string name, value;
    while (nextAttribute(head, at, name, value))
        if (name == "encoding") return declared(value);
    return std::nullopt;
}

}  // namespace

std::string charsetOfMimeType(std::string_view type) {
    const size_t parameters = type.find(';');
    return parameters == std::string_view::npos ? std::string() : charsetIn(type.substr(parameters + 1));
}

PageText decodePage(std::string_view bytes, std::string_view charset, bool xml) {
    PageText out;
    size_t mark = 0;
    std::optional<TextEncoding> encoding;
    if (bytes.substr(0, 3) == "\xEF\xBB\xBF") {
        encoding = TextEncoding::Utf8;
        mark = 3;
    } else if (bytes.substr(0, 2) == "\xFE\xFF") {
        encoding = TextEncoding::Utf16Be;
        mark = 2;
    } else if (bytes.substr(0, 2) == "\xFF\xFE") {
        encoding = TextEncoding::Utf16Le;
        mark = 2;
    }
    if (!encoding && !charset.empty()) encoding = brokit::api::encodingOfLabel(charset);
    if (!encoding) encoding = xml ? xmlDeclaration(bytes) : prescan(bytes);
    const TextEncoding e = encoding.value_or(TextEncoding::Utf8);
    out.encoding = brokit::api::encodingName(e);
    const std::string_view body = bytes.substr(mark);
    if (e == TextEncoding::Utf8) {
        out.text = brokit::api::repairUtf8(body);
        return out;
    }
    const auto decoder = brokit::api::makeTextDecoder(e);
    decoder->decode(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(body.data()), body.size()),
                    /*last=*/true, /*fatal=*/false, out.text);
    return out;
}

}  // namespace bro::engine
