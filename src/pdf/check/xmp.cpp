#include "pdf/check/xmp.h"

#include "pdf/read/object.h"

#include <utility>
#include <vector>

namespace bro::pdf::check {

namespace {

constexpr std::string_view kRdf = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
constexpr std::string_view kXml = "http://www.w3.org/XML/1998/namespace";
constexpr std::string_view kSchema = "http://www.aiim.org/pdfa/ns/schema#";

struct Element {
    std::string space, name, text;
    std::vector<std::pair<std::string, std::string>> attributes;   // "namespace name" and value
    std::vector<Element> children;

    bool is(std::string_view s, std::string_view n) const { return space == s && name == n; }
};

bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// XML without a document type: elements, attributes, text.
class Reader {
public:
    explicit Reader(std::string_view text) : s_(text) {}

    bool read(Element& root, std::string& why) {
        const bool ok = around() && at("<") && element(root, {{"xml", std::string(kXml)}}, 0) && around();
        if (ok && at_ == s_.size()) return true;
        why = why_.empty() ? "it is not XML" : why_;
        return false;
    }

private:
    using Spaces = std::vector<std::pair<std::string, std::string>>;   // prefix to namespace, the inner last

    bool at(std::string_view what) const { return s_.substr(at_, what.size()) == what; }
    bool fail(const char* why) {
        if (why_.empty()) why_ = why;
        return false;
    }
    void skipSpace() {
        while (at_ < s_.size() && space(s_[at_])) ++at_;
    }
    bool pass(std::string_view end) {
        const size_t to = s_.find(end, at_);
        if (to == std::string_view::npos) return fail("something in it is not closed");
        at_ = to + end.size();
        return true;
    }
    // Comments, instructions and space, round the root.
    bool around() {
        for (;;) {
            skipSpace();
            if (at("<?")) {
                if (!pass("?>")) return false;
            } else if (at("<!--")) {
                if (!pass("-->")) return false;
            } else {
                return !at("<!") || fail("it has a document type");
            }
        }
    }
    std::string word() {
        const size_t from = at_;
        while (at_ < s_.size() && !space(s_[at_]) && std::string_view("<>/=\"'&?!").find(s_[at_]) == std::string_view::npos) ++at_;
        return std::string(s_.substr(from, at_ - from));
    }
    bool reference(std::string& out) {
        const size_t end = s_.find(';', at_);
        if (end == std::string_view::npos || end - at_ > 12) return fail("an & in it stands alone");
        const std::string_view name = s_.substr(at_ + 1, end - at_ - 1);
        at_ = end + 1;
        if (name == "amp") out += '&';
        else if (name == "lt") out += '<';
        else if (name == "gt") out += '>';
        else if (name == "quot") out += '"';
        else if (name == "apos") out += '\'';
        else if (name.size() > 1 && name[0] == '#') {
            const bool hex = name[1] == 'x';
            char32_t c = 0;
            for (const char ch : name.substr(hex ? 2 : 1)) {
                const int d = ch >= '0' && ch <= '9'          ? ch - '0'
                              : hex && ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                              : hex && ch >= 'A' && ch <= 'F' ? ch - 'A' + 10
                                                              : -1;
                if (d < 0) return fail("a character reference in it is not a number");
                c = c * (hex ? 16 : 10) + char32_t(d);
            }
            read::appendUtf8(out, c);
        } else {
            return fail("it names an entity XML does not have");
        }
        return true;
    }
    bool value(std::string& out) {
        const char quote = at_ < s_.size() ? s_[at_] : '\0';
        if (quote != '"' && quote != '\'') return fail("an attribute in it is not quoted");
        for (++at_; at_ < s_.size() && s_[at_] != quote;) {
            if (s_[at_] == '<') return fail("an attribute in it has a <");
            if (s_[at_] == '&') {
                if (!reference(out)) return false;
            } else {
                out += s_[at_++];
            }
        }
        if (at_ >= s_.size()) return fail("something in it is not closed");
        ++at_;
        return true;
    }
    bool resolve(const std::string& full, const Spaces& spaces, bool attribute, std::string& space, std::string& name) {
        const size_t colon = full.find(':');
        const std::string prefix = colon == std::string::npos ? std::string() : full.substr(0, colon);
        name = colon == std::string::npos ? full : full.substr(colon + 1);
        if (name.empty()) return fail("a name in it is missing");
        space.clear();
        if (attribute && prefix.empty()) return true;
        for (size_t k = spaces.size(); k-- > 0;)
            if (spaces[k].first == prefix) {
                space = spaces[k].second;
                return true;
            }
        return prefix.empty() || fail("a prefix in it has no namespace");
    }

    bool element(Element& out, Spaces spaces, int depth) {
        if (depth > 100) return fail("it is nested too deeply");
        ++at_;
        const std::string full = word();
        std::vector<std::pair<std::string, std::string>> given;
        bool closed = false;
        for (;;) {
            skipSpace();
            if (at("/>")) {
                at_ += 2;
                closed = true;
                break;
            }
            if (at(">")) {
                ++at_;
                break;
            }
            std::string name = word(), v;
            skipSpace();
            if (name.empty() || !at("=")) return fail("a tag in it is broken");
            ++at_;
            skipSpace();
            if (!value(v)) return false;
            if (name == "xmlns") spaces.emplace_back("", std::move(v));
            else if (name.compare(0, 6, "xmlns:") == 0) spaces.emplace_back(name.substr(6), std::move(v));
            else given.emplace_back(std::move(name), std::move(v));
        }
        if (!resolve(full, spaces, false, out.space, out.name)) return false;
        for (auto& [name, v] : given) {
            std::string space, own;
            if (!resolve(name, spaces, true, space, own)) return false;
            out.attributes.emplace_back(space + " " + own, std::move(v));
        }
        if (closed) return true;
        for (;;) {
            if (at_ >= s_.size()) return fail("something in it is not closed");
            if (at("</")) {
                at_ += 2;
                if (word() != full) return fail("a tag in it is closed by another's end");
                skipSpace();
                if (!at(">")) return fail("a tag in it is broken");
                ++at_;
                return true;
            }
            if (at("<!--")) {
                if (!pass("-->")) return false;
            } else if (at("<?")) {
                if (!pass("?>")) return false;
            } else if (at("<![CDATA[")) {
                const size_t from = at_ + 9;
                if (!pass("]]>")) return false;
                out.text += s_.substr(from, at_ - 3 - from);
            } else if (at("<")) {
                if (!element(out.children.emplace_back(), spaces, depth + 1)) return false;
            } else if (at("&")) {
                if (!reference(out.text)) return false;
            } else {
                out.text += s_[at_++];
            }
        }
    }

    std::string_view s_;
    size_t at_ = 0;
    std::string why_;
};

std::string trimmed(const std::string& s) {
    size_t from = 0, to = s.size();
    while (from < to && space(s[from])) ++from;
    while (to > from && space(s[to - 1])) --to;
    return s.substr(from, to - from);
}

// The value of a property: its text, or that of its first item.
std::string valueOf(const Element& e) {
    if (e.children.empty()) return trimmed(e.text);
    const Element& list = e.children.front();
    if (list.space == kRdf && !list.children.empty()) return valueOf(list.children.front());
    return {};
}

void findDescribed(const Element& e, std::set<std::string>& out) {
    if (e.is(kSchema, "namespaceURI")) out.insert(trimmed(e.text));
    for (const auto& [name, value] : e.attributes)
        if (name == std::string(kSchema) + " namespaceURI") out.insert(value);
    for (const Element& child : e.children) findDescribed(child, out);
}

const Element* find(const Element& e, std::string_view space, std::string_view name) {
    if (e.is(space, name)) return &e;
    for (const Element& child : e.children)
        if (const Element* found = find(child, space, name)) return found;
    return nullptr;
}

} // namespace

const std::string& Xmp::of(std::string_view space, std::string_view name) const {
    static const std::string none;
    const auto it = properties.find(std::string(space) + " " + std::string(name));
    return it == properties.end() ? none : it->second;
}

bool readXmp(std::string_view text, Xmp& out, std::string& why) {
    std::string own;
    if (text.substr(0, 2) == "\xFE\xFF" || text.substr(0, 2) == "\xFF\xFE") {
        own = read::textString(std::string(text));
        text = own;
    }
    if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    Element root;
    if (!Reader(text).read(root, why)) return false;
    const Element* rdf = find(root, kRdf, "RDF");
    if (!rdf) {
        why = "it has no RDF";
        return false;
    }
    for (const Element& about : rdf->children) {
        if (!about.is(kRdf, "Description")) continue;
        for (const auto& [name, value] : about.attributes) {
            const std::string space = name.substr(0, name.find(' '));
            if (space.empty() || space == kRdf || space == kXml) continue;
            out.spaces.insert(space);
            out.properties.emplace(name, value);
        }
        for (const Element& e : about.children) {
            out.spaces.insert(e.space);
            out.properties.emplace(e.space + " " + e.name, valueOf(e));
        }
    }
    findDescribed(*rdf, out.described);
    return true;
}

bool isKnownSchema(const std::string& space) {
    static const std::set<std::string, std::less<>> known = {
        std::string(kDublinCore),
        std::string(kArchiveId),
        "http://ns.adobe.com/xap/1.0/",
        "http://ns.adobe.com/xap/1.0/rights/",
        "http://ns.adobe.com/xap/1.0/mm/",
        "http://ns.adobe.com/xap/1.0/bj/",
        "http://ns.adobe.com/xap/1.0/t/pg/",
        "http://ns.adobe.com/xmp/1.0/DynamicMedia/",
        "http://ns.adobe.com/pdf/1.3/",
        "http://ns.adobe.com/photoshop/1.0/",
        "http://ns.adobe.com/camera-raw-settings/1.0/",
        "http://ns.adobe.com/tiff/1.0/",
        "http://ns.adobe.com/exif/1.0/",
        "http://ns.adobe.com/exif/1.0/aux/",
        "http://www.aiim.org/pdfa/ns/extension/",
    };
    return known.count(space) != 0;
}

} // namespace bro::pdf::check
