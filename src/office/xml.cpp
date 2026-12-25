#include "office/xml.h"

#include <algorithm>

namespace bro::office {

namespace {

constexpr size_t kMaxDepth = 2000;
constexpr size_t kMaxAttrs = 4096;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool endsName(char c) {
    return isSpace(c) || c == '/' || c == '>' || c == '=' || c == '<' || c == '"' || c == '\'' || c == '&';
}
bool startsName(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == ':' || static_cast<uint8_t>(c) >= 0x80;
}

void appendCodePoint(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0u | (cp >> 6));
        out += static_cast<char>(0x80u | (cp & 0x3Fu));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0u | (cp >> 12));
        out += static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
        out += static_cast<char>(0x80u | (cp & 0x3Fu));
    } else {
        out += static_cast<char>(0xF0u | (cp >> 18));
        out += static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu));
        out += static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
        out += static_cast<char>(0x80u | (cp & 0x3Fu));
    }
}

bool allowedChar(uint32_t cp) {
    return cp == 9 || cp == 10 || cp == 13 || (cp >= 0x20 && cp < 0xD800) || (cp >= 0xE000 && cp < 0xFFFE) ||
           (cp >= 0x10000 && cp <= 0x10FFFF);
}

// `ref` is what is between '&' and ';'. 0 when it is not a reference XML has.
uint32_t reference(std::string_view ref) {
    if (ref == "lt") return '<';
    if (ref == "gt") return '>';
    if (ref == "amp") return '&';
    if (ref == "quot") return '"';
    if (ref == "apos") return '\'';
    if (ref.size() < 2 || ref[0] != '#') return 0;
    const bool hex = ref[1] == 'x';
    const std::string_view digits = ref.substr(hex ? 2 : 1);
    if (digits.empty()) return 0;
    uint32_t cp = 0;
    for (const char c : digits) {
        uint32_t d;
        if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
        else if (hex && c >= 'a' && c <= 'f') d = static_cast<uint32_t>(c - 'a') + 10;
        else if (hex && c >= 'A' && c <= 'F') d = static_cast<uint32_t>(c - 'A') + 10;
        else return 0;
        cp = cp * (hex ? 16 : 10) + d;
        if (cp > 0x10FFFF) return 0;
    }
    return allowedChar(cp) ? cp : 0;
}

void appendDecoded(std::string& out, std::string_view raw, bool attribute) {
    for (size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '&') {
            const size_t end = raw.find(';', i);
            if (end == std::string_view::npos) return;
            if (const uint32_t cp = reference(raw.substr(i + 1, end - i - 1))) appendCodePoint(out, cp);
            i = end;
        } else if (c == '\r') {  // a line end is one newline however it was written
            if (i + 1 < raw.size() && raw[i + 1] == '\n') ++i;
            out += attribute ? ' ' : '\n';
        } else if (attribute && (c == '\n' || c == '\t')) {
            out += ' ';
        } else {
            out += c;
        }
    }
}

}  // namespace

std::string xmlDecode(std::string_view raw, bool attribute) {
    if (raw.find_first_of(attribute ? "&\r\n\t" : "&\r") == std::string_view::npos) return std::string(raw);
    std::string out;
    out.reserve(raw.size());
    appendDecoded(out, raw, attribute);
    return out;
}

std::string xmlText(std::vector<uint8_t> b) {
    size_t skip = b.size() >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF ? 3 : 0;
    const bool le = b.size() >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == '<' && b[1] == 0));
    const bool be = b.size() >= 2 && ((b[0] == 0xFE && b[1] == 0xFF) || (b[0] == 0 && b[1] == '<'));
    if (!le && !be) return std::string(b.begin() + static_cast<std::ptrdiff_t>(skip), b.end());
    skip = b[0] == '<' || b[1] == '<' ? 0 : 2;
    std::string out;
    out.reserve(b.size());
    const auto unit = [&](size_t i) { return le ? uint32_t{b[i]} | (uint32_t{b[i + 1]} << 8) : (uint32_t{b[i]} << 8) | b[i + 1]; };
    for (size_t i = skip; i + 1 < b.size(); i += 2) {
        uint32_t cp = unit(i);
        if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < b.size()) {
            const uint32_t low = unit(i + 2);
            if (low >= 0xDC00 && low < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                i += 2;
            }
        }
        appendCodePoint(out, cp >= 0xD800 && cp < 0xE000 ? 0xFFFD : cp);
    }
    return out;
}

void xmlEscape(std::string& out, std::string_view text) {
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\r': out += "&#13;"; break;
            default:
                if (static_cast<uint8_t>(c) < 0x20 && c != '\n' && c != '\t') break;
                // U+FFFE and U+FFFF
                if (c == '\xEF' && i + 2 < text.size() && text[i + 1] == '\xBF' &&
                    (text[i + 2] == '\xBE' || text[i + 2] == '\xBF')) {
                    i += 2;
                    break;
                }
                out += c;
        }
    }
}

void XmlReader::appendText(std::string& out) const {
    if (cdata_) out.append(text_);
    else appendDecoded(out, text_, false);
}

std::string_view XmlReader::attr(std::string_view local) const {
    for (const XmlAttr& a : attrs_)
        if (xmlLocal(a.name) == local && !a.name.starts_with("xmlns")) return a.raw;
    return {};
}

XmlReader::Event XmlReader::fail(const char* why) {
    failed_ = true;
    const auto lines = std::count(doc_.begin(), doc_.begin() + static_cast<std::ptrdiff_t>(std::min(from_, doc_.size())), '\n');
    error_ = std::string(why) + " (line " + std::to_string(lines + 1) + ")";
    return Event::Error;
}

void XmlReader::skipSpace() {
    while (at_ < doc_.size() && isSpace(doc_[at_])) ++at_;
}

std::string_view XmlReader::readName() {
    const size_t start = at_;
    if (at_ >= doc_.size() || !startsName(doc_[at_])) return {};
    while (at_ < doc_.size() && !endsName(doc_[at_])) ++at_;
    return doc_.substr(start, at_ - start);
}

bool XmlReader::checkReferences(std::string_view s) {
    for (size_t i = s.find('&'); i != std::string_view::npos; i = s.find('&', i)) {
        const size_t end = s.find(';', i);
        if (end == std::string_view::npos || end - i > 12 || !reference(s.substr(i + 1, end - i - 1))) return false;
        i = end;
    }
    return true;
}

XmlReader::Event XmlReader::startTag() {
    name_ = readName();
    if (name_.empty()) return fail("a tag has no name");
    attrs_.clear();
    for (;;) {
        const size_t before = at_;
        skipSpace();
        if (at_ >= doc_.size()) return fail("a tag does not end");
        const char c = doc_[at_];
        if (c == '>') {
            ++at_;
            break;
        }
        if (c == '/') {
            if (at_ + 1 >= doc_.size() || doc_[at_ + 1] != '>') return fail("a '/' inside a tag");
            at_ += 2;
            selfClosed_ = true;
            break;
        }
        if (at_ == before) return fail("no space before an attribute");
        XmlAttr a;
        a.name = readName();
        if (a.name.empty()) return fail("an attribute has no name");
        skipSpace();
        if (at_ >= doc_.size() || doc_[at_] != '=') return fail("an attribute has no value");
        ++at_;
        skipSpace();
        if (at_ >= doc_.size() || (doc_[at_] != '"' && doc_[at_] != '\'')) return fail("an attribute is not quoted");
        const char quote = doc_[at_++];
        const size_t end = doc_.find(quote, at_);
        if (end == std::string_view::npos) return fail("an attribute does not end");
        a.raw = doc_.substr(at_, end - at_);
        at_ = end + 1;
        if (a.raw.find('<') != std::string_view::npos) return fail("a '<' inside an attribute");
        if (!checkReferences(a.raw)) return fail("a reference to an entity that is not one of XML's own");
        for (const XmlAttr& b : attrs_)
            if (b.name == a.name) return fail("an attribute is given twice");
        if (attrs_.size() >= kMaxAttrs) return fail("too many attributes");
        attrs_.push_back(a);
    }
    if (open_.empty() && hadRoot_) return fail("more than one root element");
    if (open_.size() >= kMaxDepth) return fail("elements are nested too deeply");
    hadRoot_ = true;
    open_.push_back(name_);
    return Event::Start;
}

XmlReader::Event XmlReader::next() {
    if (failed_) return Event::Error;
    cdata_ = false;
    if (selfClosed_) {
        selfClosed_ = false;
        name_ = open_.back();
        open_.pop_back();
        from_ = at_;
        attrs_.clear();
        return Event::End;
    }
    for (;;) {
        from_ = at_;
        if (at_ >= doc_.size()) {
            if (!open_.empty()) return fail("the document is cut short");
            if (!hadRoot_) return fail("there is no root element");
            return Event::Eof;
        }
        if (doc_[at_] != '<') {
            size_t end = doc_.find('<', at_);
            if (end == std::string_view::npos) end = doc_.size();
            text_ = doc_.substr(at_, end - at_);
            at_ = end;
            if (open_.empty()) {
                if (std::all_of(text_.begin(), text_.end(), isSpace)) continue;
                return fail("text outside the root element");
            }
            if (!checkReferences(text_)) return fail("a reference to an entity that is not one of XML's own");
            return Event::Text;
        }
        const std::string_view rest = doc_.substr(at_);
        if (rest.starts_with("</")) {
            at_ += 2;
            name_ = readName();
            skipSpace();
            if (name_.empty() || at_ >= doc_.size() || doc_[at_] != '>') return fail("a closing tag is damaged");
            ++at_;
            if (open_.empty() || open_.back() != name_) return fail("a closing tag does not match its opening one");
            open_.pop_back();
            attrs_.clear();
            return Event::End;
        }
        if (rest.starts_with("<!--")) {
            const size_t end = doc_.find("-->", at_ + 4);
            if (end == std::string_view::npos) return fail("a comment does not end");
            at_ = end + 3;
            continue;
        }
        if (rest.starts_with("<![CDATA[")) {
            const size_t end = doc_.find("]]>", at_ + 9);
            if (end == std::string_view::npos || open_.empty()) return fail("a CDATA section is misplaced");
            text_ = doc_.substr(at_ + 9, end - at_ - 9);
            at_ = end + 3;
            cdata_ = true;
            return Event::Text;
        }
        if (rest.starts_with("<?")) {
            const size_t end = doc_.find("?>", at_ + 2);
            if (end == std::string_view::npos) return fail("a processing instruction does not end");
            at_ = end + 2;
            continue;
        }
        if (rest.starts_with("<!")) return fail("a document type is not allowed");
        ++at_;
        return startTag();
    }
}

const char* xmlKnownPrefix(std::string_view uri) {
    struct Known {
        std::string_view transitional;  // after http://schemas.openxmlformats.org/
        std::string_view strict;        // after http://purl.oclc.org/ooxml/
        const char* prefix;
    };
    static constexpr Known kKnown[] = {
        {"spreadsheetml/2006/main", "spreadsheetml/main", ""},
        {"package/2006/relationships", "", ""},
        {"package/2006/content-types", "", ""},
        {"officeDocument/2006/extended-properties", "officeDocument/extendedProperties", ""},
        {"wordprocessingml/2006/main", "wordprocessingml/main", "w"},
        {"presentationml/2006/main", "presentationml/main", "p"},
        {"drawingml/2006/main", "drawingml/main", "a"},
        {"drawingml/2006/chart", "drawingml/chart", "c"},
        {"drawingml/2006/picture", "drawingml/picture", "pic"},
        {"drawingml/2006/wordprocessingDrawing", "drawingml/wordprocessingDrawing", "wp"},
        {"drawingml/2006/spreadsheetDrawing", "drawingml/spreadsheetDrawing", "xdr"},
        {"officeDocument/2006/relationships", "officeDocument/relationships", "r"},
        {"officeDocument/2006/math", "officeDocument/math", "m"},
        {"package/2006/metadata/core-properties", "", "cp"},
        {"markup-compatibility/2006", "", "mc"},
    };
    constexpr std::string_view kUsual = "http://schemas.openxmlformats.org/", kStrict = "http://purl.oclc.org/ooxml/";
    if (uri == "urn:schemas-microsoft-com:vml") return "v";
    if (uri == "http://purl.org/dc/elements/1.1/") return "dc";
    if (uri == "http://purl.org/dc/terms/") return "dcterms";
    if (uri.starts_with(kUsual)) {
        for (const Known& k : kKnown)
            if (uri.substr(kUsual.size()) == k.transitional) return k.prefix;
    } else if (uri.starts_with(kStrict)) {
        for (const Known& k : kKnown)
            if (!k.strict.empty() && uri.substr(kStrict.size()) == k.strict) return k.prefix;
    }
    return nullptr;
}

}  // namespace bro::office
