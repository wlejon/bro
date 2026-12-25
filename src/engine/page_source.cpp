#include "engine/page_source.h"

#include "html/parser.h"
#include "util/string_utils.h"

#include <algorithm>
#include <cstddef>
#include <sstream>
#include <utility>

namespace bro::engine {

namespace {

namespace html = htmlayout::html;

std::string attrOf(const html::Node& n, std::string_view name) {
    const std::string* v = n.attr(name);
    return v ? *v : std::string();
}

std::string textOf(const html::Node& n) {
    std::string out;
    for (const html::Node* c = n.firstChild; c; c = c->next) {
        if (c->type == html::NodeType::Text) out += c->text;
    }
    return out;
}

// rel is a list: `stylesheet`, and not one that is off until chosen.
bool isStylesheetRel(const std::string& rel) {
    std::istringstream words(util::toLower(rel));
    bool sheet = false;
    for (std::string w; words >> w;) {
        if (w == "alternate") return false;
        sheet = sheet || w == "stylesheet";
    }
    return sheet;
}

// A <link>'s type: none, or CSS's. (As dom's isStylesheetLink has it: the
// page's sheets are matched to its links in order.)
bool isSheetType(const std::string& type) {
    return type.find_first_not_of(" \t\r\n\f") == std::string::npos ||
           util::toLower(type).find("text/css") != std::string::npos;
}

}  // namespace

PageSource readPageSource(std::string_view text) {
    const html::Tree tree = html::parse(text);
    PageSource out;
    bool haveBase = false;
    // Every node in document order; a template's contents are no children of it.
    for (const html::Node* n = tree.root; n;) {
        if (n->type == html::NodeType::Element) {
            const bool svg = n->ns == html::Ns::Svg;
            if (n->ns == html::Ns::Html && n->name == "base" && !haveBase && n->attr("href")) {
                out.base = attrOf(*n, "href");
                haveBase = true;
            } else if (n->ns == html::Ns::Html && n->name == "link" && isStylesheetRel(attrOf(*n, "rel")) &&
                       isSheetType(attrOf(*n, "type")) && !n->attr("disabled")) {
                if (std::string href = util::trim(attrOf(*n, "href")); !href.empty()) {
                    out.items.push_back({PageItem::Kind::StyleLink, std::move(href), {}, {}, n->line});
                }
            } else if (n->ns == html::Ns::Html && n->name == "style") {
                out.items.push_back({PageItem::Kind::Style, {}, textOf(*n), {}, n->line});
            } else if ((n->ns == html::Ns::Html || svg) && n->name == "script") {
                PageItem item{PageItem::Kind::Script, util::trim(attrOf(*n, svg ? "href" : "src")), {},
                              util::trim(util::toLower(attrOf(*n, "type"))), n->line};
                if (item.url.empty()) item.text = textOf(*n);
                // `nomodule` is the copy for browsers without modules.
                const bool fallback = n->attr("nomodule") && item.type != "module";
                if (!fallback && (!item.url.empty() || !item.text.empty())) out.items.push_back(std::move(item));
            }
        }
        if (n->firstChild) {
            n = n->firstChild;
            continue;
        }
        while (n && !n->next) n = n->parent;
        if (n) n = n->next;
    }
    return out;
}

// ---------------------------------------------------------------------------
// XML pages
// ---------------------------------------------------------------------------

namespace {

constexpr std::string_view kXhtml = "http://www.w3.org/1999/xhtml";
constexpr std::string_view kSvg = "http://www.w3.org/2000/svg";
constexpr std::string_view kXlink = "http://www.w3.org/1999/xlink";

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

void appendCodePoint(std::string& out, uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return;
    if (cp < 0x80) {
        out += static_cast<char>(cp);
        return;
    }
    if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
    } else {
        if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        }
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    }
    out += static_cast<char>(0x80 | (cp & 0x3F));
}

// `s` with its predefined entities and character references read.
std::string decoded(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const size_t semi = s[i] == '&' ? s.find(';', i) : std::string_view::npos;
        if (semi == std::string_view::npos) {
            out += s[i++];
            continue;
        }
        const std::string_view ref = s.substr(i + 1, semi - i - 1);
        if (ref == "lt") out += '<';
        else if (ref == "gt") out += '>';
        else if (ref == "amp") out += '&';
        else if (ref == "quot") out += '"';
        else if (ref == "apos") out += '\'';
        else if (ref.size() > 1 && ref[0] == '#') {
            const bool hex = ref[1] == 'x';
            uint32_t cp = 0;
            for (size_t k = hex ? 2 : 1; k < ref.size() && cp <= 0x10FFFF; ++k) {
                const char c = ref[k];
                const int d = c >= '0' && c <= '9' ? c - '0'
                              : c >= 'a' && c <= 'f' ? c - 'a' + 10
                              : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0;
                cp = cp * (hex ? 16 : 10) + static_cast<uint32_t>(d);
            }
            appendCodePoint(out, cp);
        } else {
            out += s.substr(i, semi - i + 1);
        }
        i = semi + 1;
    }
    return out;
}

// One pass over the text. It stops where the markup breaks: Document::parseXml
// says what is wrong there.
class XmlPageScan {
public:
    explicit XmlPageScan(std::string_view text) : s_(text) {}

    PageSource run() {
        while (p_ < s_.size()) {
            if (s_[p_] != '<') {
                const size_t end = std::min(s_.find('<', p_), s_.size());
                if (wanted()) text(decoded(s_.substr(p_, end - p_)));
                p_ = end;
            } else if (at("<!--")) {
                if (!skipPast("-->")) break;
            } else if (at("<![CDATA[")) {
                const size_t from = p_ + 9;
                if (!skipPast("]]>")) break;
                if (wanted()) text(std::string(s_.substr(from, p_ - 3 - from)));
            } else if (at("<?")) {
                const size_t from = p_ + 2;
                if (!skipPast("?>")) break;
                if (!rootSeen_) instruction(s_.substr(from, p_ - 2 - from));
            } else if (at("<!")) {
                if (!doctype()) break;
            } else if (at("</")) {
                if (!skipPast(">") || open_.empty()) break;
                close();
            } else if (!element()) {
                break;
            }
        }
        return std::move(out_);
    }

private:
    struct Attr {
        std::string_view name;
        std::string value;
    };
    struct Open {
        size_t scope = 0;    // the bindings in force outside it
        int item = -1;       // of out_.items, taking its text
        bool isTemplate = false;
    };

    std::string_view s_;
    size_t p_ = 0;
    PageSource out_;
    std::vector<Open> open_;
    std::vector<std::pair<std::string, std::string>> scope_;  // prefix ("" = default), URI
    int templates_ = 0;
    bool rootSeen_ = false, haveBase_ = false;

    bool at(std::string_view lit) const { return s_.substr(p_, lit.size()) == lit; }
    bool skipPast(std::string_view lit) {
        const size_t end = s_.find(lit, p_);
        if (end == std::string_view::npos) return false;
        p_ = end + lit.size();
        return true;
    }
    bool wanted() const { return !open_.empty() && open_.back().item >= 0; }
    void text(const std::string& t) { out_.items[static_cast<size_t>(open_.back().item)].text += t; }

    bool doctype() {
        int depth = 0;
        char quote = 0;
        for (; p_ < s_.size(); ++p_) {
            const char c = s_[p_];
            if (quote) {
                if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '[') {
                ++depth;
            } else if (c == ']') {
                --depth;
            } else if (c == '>' && depth <= 0) {
                ++p_;
                return true;
            }
        }
        return false;
    }

    // The attributes from `i` on, up to what is none.
    static std::vector<Attr> attributes(std::string_view s, size_t& i) {
        std::vector<Attr> out;
        for (;;) {
            while (i < s.size() && isSpace(s[i])) ++i;
            const size_t from = i;
            while (i < s.size() && !isSpace(s[i]) && s[i] != '=' && s[i] != '>' && s[i] != '/') ++i;
            if (i == from) return out;
            const std::string_view name = s.substr(from, i - from);
            while (i < s.size() && isSpace(s[i])) ++i;
            if (i >= s.size() || s[i] != '=') return out;
            ++i;
            while (i < s.size() && isSpace(s[i])) ++i;
            if (i >= s.size() || (s[i] != '"' && s[i] != '\'')) return out;
            const size_t end = s.find(s[i], i + 1);
            if (end == std::string_view::npos) return out;
            out.push_back({name, decoded(s.substr(i + 1, end - i - 1))});
            i = end + 1;
        }
    }

    static const std::string* find(const std::vector<Attr>& attrs, std::string_view name) {
        for (const Attr& a : attrs)
            if (a.name == name) return &a.value;
        return nullptr;
    }

    std::string_view uriOf(std::string_view prefix) const {
        for (size_t i = scope_.size(); i-- > 0;)
            if (scope_[i].first == prefix) return scope_[i].second;
        return {};
    }

    void instruction(std::string_view pi) {
        constexpr std::string_view kTarget = "xml-stylesheet";
        if (pi.substr(0, kTarget.size()) != kTarget) return;
        size_t i = kTarget.size();
        if (i < pi.size() && !isSpace(pi[i])) return;
        const std::vector<Attr> attrs = attributes(pi, i);
        const std::string* href = find(attrs, "href");
        const std::string* type = find(attrs, "type");
        const std::string* alternate = find(attrs, "alternate");
        if (!href || href->empty() || (alternate && *alternate == "yes")) return;
        if (type && util::toLower(*type).substr(0, 8) != "text/css") return;
        out_.items.push_back({PageItem::Kind::StyleLink, *href, {}, {}, 1});
    }

    bool element() {
        rootSeen_ = true;
        size_t i = p_ + 1;
        while (i < s_.size() && !isSpace(s_[i]) && s_[i] != '>' && s_[i] != '/') ++i;
        const std::string_view name = s_.substr(p_ + 1, i - p_ - 1);
        if (name.empty()) return false;
        const std::vector<Attr> attrs = attributes(s_, i);
        const bool empty = i < s_.size() && s_[i] == '/';
        if (empty) ++i;
        if (i >= s_.size() || s_[i] != '>') return false;
        p_ = i + 1;

        Open open;
        open.scope = scope_.size();
        for (const Attr& a : attrs) {
            if (a.name == "xmlns") scope_.emplace_back("", a.value);
            else if (a.name.substr(0, 6) == "xmlns:") scope_.emplace_back(std::string(a.name.substr(6)), a.value);
        }
        const size_t colon = name.find(':');
        const bool prefixed = colon != std::string_view::npos;
        const std::string_view local = prefixed ? name.substr(colon + 1) : name;
        const std::string_view ns = uriOf(prefixed ? name.substr(0, colon) : std::string_view());
        if (templates_ == 0) note(ns, local, attrs, open);
        open.isTemplate = ns == kXhtml && local == "template";
        if (open.isTemplate) ++templates_;
        open_.push_back(open);
        if (empty) close();
        return true;
    }

    void note(std::string_view ns, std::string_view local, const std::vector<Attr>& attrs, Open& open) {
        const bool html = ns == kXhtml, svg = ns == kSvg;
        const auto value = [&](std::string_view name) {
            const std::string* v = find(attrs, name);
            return v ? *v : std::string();
        };
        const auto line = [&] {
            return 1 + static_cast<uint32_t>(std::count(s_.begin(), s_.begin() + static_cast<ptrdiff_t>(p_), '\n'));
        };
        if (html && local == "base" && !haveBase_ && find(attrs, "href")) {
            out_.base = value("href");
            haveBase_ = true;
        } else if (html && local == "link" && isStylesheetRel(value("rel")) &&
                   isSheetType(value("type")) && !find(attrs, "disabled")) {
            if (std::string href = util::trim(value("href")); !href.empty())
                out_.items.push_back({PageItem::Kind::StyleLink, std::move(href), {}, {}, line()});
        } else if ((html || svg) && local == "style") {
            open.item = static_cast<int>(out_.items.size());
            out_.items.push_back({PageItem::Kind::Style, {}, {}, {}, line()});
        } else if ((html || svg) && local == "script") {
            std::string url = value(svg ? "href" : "src");
            if (svg && url.empty()) {
                for (const Attr& a : attrs) {
                    const size_t c = a.name.find(':');
                    if (c != std::string_view::npos && a.name.substr(c + 1) == "href" && uriOf(a.name.substr(0, c)) == kXlink)
                        url = a.value;
                }
            }
            PageItem item{PageItem::Kind::Script, util::trim(url), {}, util::trim(util::toLower(value("type"))), line()};
            if (find(attrs, "nomodule") && item.type != "module") return;
            if (item.url.empty()) open.item = static_cast<int>(out_.items.size());
            out_.items.push_back(std::move(item));
        }
    }

    void close() {
        const Open open = open_.back();
        open_.pop_back();
        scope_.resize(open.scope);
        if (open.isTemplate) --templates_;
        // A script with nothing in it is none.
        if (open.item >= 0 && static_cast<size_t>(open.item) + 1 == out_.items.size() && out_.items.back().text.empty())
            out_.items.pop_back();
    }
};

std::string extensionOf(const std::string& path) {
    const size_t dot = path.find_last_of("./\\");
    return dot == std::string::npos || path[dot] != '.' ? std::string() : util::toLower(path.substr(dot));
}

}  // namespace

PageSource readXmlPageSource(std::string_view xml) { return XmlPageScan(xml).run(); }

std::string xmlPageType(const std::string& path) {
    const std::string ext = extensionOf(path);
    if (ext == ".xhtml" || ext == ".xht") return "application/xhtml+xml";
    if (ext == ".svg") return "image/svg+xml";
    if (ext == ".xml") return "application/xml";
    return {};
}

bool isPageFile(const std::string& path) {
    const std::string ext = extensionOf(path);
    return ext == ".html" || ext == ".htm" || !xmlPageType(path).empty();
}

}  // namespace bro::engine
