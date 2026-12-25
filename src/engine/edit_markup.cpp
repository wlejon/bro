#include "engine/edit_markup.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/range.h"
#include "dom/serialize.h"
#include "dom/text_node.h"
#include "engine/edit_tree.h"
#include "engine/host_runtime_bridge.h"
#include "html/parser.h"

#include <algorithm>
#include <cctype>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace bro::engine::edit {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// ---- out of a page ------------------------------------------------------------

/// Whether text in `el` keeps its spaces and line ends.
bool keepsSpaces(const dom::Element* el) {
    const auto it = el->computedStyle().find("white-space");
    return it != el->computedStyle().end() && (it->second.rfind("pre", 0) == 0 || it->second == "break-spaces");
}

class RangeWriter {
public:
    RangeWriter(const dom::Range& r, bool absolute) : r_(r) {
        rewrite_ = [this, absolute](const std::string& name, const std::string& value) {
            const bool address = absolute && (name == "href" || name == "src") && !value.empty() && value[0] != '#';
            return address ? hostRuntimeBridge().absoluteUrl(r_.startContainer()->document(), value) : value;
        };
    }

    void children(dom::Node* n) {
        const auto& kids = n->childNodes();
        for (int i = 0; i <= static_cast<int>(kids.size()) && !done_; ++i) {
            if (n == r_.startContainer() && i == r_.startOffset()) started_ = true;
            if (n == r_.endContainer() && i == r_.endOffset()) done_ = true;
            if (!done_ && i < static_cast<int>(kids.size())) node(kids[static_cast<size_t>(i)]);
        }
    }

    void node(dom::Node* n) {
        if (dom::TextNode* t = asText(n)) {
            const std::string& data = t->data();
            size_t from = 0, to = data.size();
            if (n == r_.startContainer()) {
                started_ = true;
                from = std::min(to, static_cast<size_t>(r_.startOffset()));
            }
            if (n == r_.endContainer()) {
                done_ = true;
                to = std::min(to, static_cast<size_t>(r_.endOffset()));
            }
            if (started_ && from < to) out += dom::htmlText(data.substr(from, to - from));
            return;
        }
        dom::Element* el = asElement(n);
        if (!el || isTag(el, {"SCRIPT", "script"})) return;
        const bool whole = started_;
        const size_t at = out.size();
        out += dom::htmlStartTag(el, rewrite_);
        const size_t in = out.size();
        const std::string end = dom::htmlEndTag(el);
        if (!end.empty()) children(el);
        // One the range only touches the edge of is not in it.
        if (out.size() == in && (!whole || done_)) out.resize(at);
        else out += end;
    }

    void wrap(const dom::Element* el) { out = dom::htmlStartTag(el, rewrite_) + out + dom::htmlEndTag(el); }

    std::string out;

private:
    const dom::Range& r_;
    dom::AttributeRewrite rewrite_;
    bool started_ = false, done_ = false;
};

// ---- into a page --------------------------------------------------------------

using Names = std::unordered_set<std::string_view>;

const Names& textElements() {
    static const Names names = {
        "a", "abbr", "address", "article", "aside", "b", "bdi", "bdo", "big", "blockquote", "br", "caption", "center", "cite",
        "code", "col", "colgroup", "data", "dd", "del", "details", "dfn", "div", "dl", "dt", "em", "figcaption", "figure",
        "font", "footer", "h1", "h2", "h3", "h4", "h5", "h6", "header", "hgroup", "hr", "i", "img", "ins", "kbd", "li", "main",
        "mark", "menu", "nav", "ol", "p", "pre", "q", "rp", "rt", "ruby", "s", "samp", "search", "section", "small", "span",
        "strike", "strong", "sub", "summary", "sup", "table", "tbody", "td", "tfoot", "th", "thead", "time", "tr", "tt", "u",
        "ul", "var", "wbr"};
    return names;
}

// Those that go with all that is in them.
const Names& droppedElements() {
    static const Names names = {
        "applet", "audio", "base", "canvas", "datalist", "embed", "frame", "frameset", "head", "iframe", "input", "link", "map",
        "meta", "noembed", "noframes", "noscript", "object", "param", "plaintext", "script", "select", "source", "style",
        "template", "textarea", "title", "track", "video", "xmp"};
    return names;
}

const Names& textAttributes() {
    static const Names names = {
        "abbr", "align", "alt", "bgcolor", "border", "cellpadding", "cellspacing", "class", "color", "colspan", "datetime",
        "dir", "face", "headers", "height", "hreflang", "id", "lang", "rel", "reversed", "role", "rowspan", "scope", "size",
        "span", "start", "target", "title", "type", "valign", "value", "width"};
    return names;
}

/// Whether an address may stay: not one that is a script, nor a document or
/// (but in a picture) anything else written out in the address itself.
bool safeAddress(const std::string& url, bool picture) {
    std::string s;  // a browser takes no notice of control characters and spaces in a scheme
    for (char c : url)
        if (static_cast<unsigned char>(c) > ' ') s += c;
    const size_t end = s.find_first_of(":/?#");
    if (end == std::string::npos || s[end] != ':') return true;
    const std::string scheme = lower(std::string_view(s).substr(0, end));
    if (scheme == "data") return picture && lower(std::string_view(s).substr(0, 11)) == "data:image/";
    return scheme != "javascript" && scheme != "vbscript" && scheme != "livescript";
}

bool textProperty(const std::string& name) {
    static const Names names = {
        "background-color", "border-collapse", "border-spacing", "color", "direction", "height", "letter-spacing", "line-height",
        "list-style", "list-style-type", "unicode-bidi", "vertical-align", "white-space", "width", "word-spacing"};
    if (names.count(name)) return true;
    for (const char* family : {"font", "text", "margin", "padding", "border"})
        if (name.rfind(family, 0) == 0) return true;
    return false;
}

/// The declarations about how text looks, without any that load something.
std::string safeStyle(const std::string& style) {
    std::string out;
    size_t from = 0;
    char quote = 0;
    int depth = 0;
    const auto take = [&](std::string_view one) {
        const size_t colon = one.find(':');
        if (colon == std::string_view::npos) return;
        const auto trim = [](std::string_view s) {
            while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
            while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
            return s;
        };
        const std::string name = lower(trim(one.substr(0, colon)));
        const std::string_view value = trim(one.substr(colon + 1));
        if (!textProperty(name) || value.empty() || value.find('\\') != std::string_view::npos) return;
        const std::string plain = lower(value);
        for (const char* loads : {"url(", "image(", "image-set(", "src(", "expression("})
            if (plain.find(loads) != std::string::npos) return;
        if (!out.empty()) out += ' ';
        out += name + ": " + std::string(value) + ";";
    };
    for (size_t i = 0; i < style.size(); ++i) {
        const char c = style[i];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '(') {
            ++depth;
        } else if (c == ')') {
            depth = std::max(0, depth - 1);
        } else if (c == ';' && depth == 0) {
            take(std::string_view(style).substr(from, i - from));
            from = i + 1;
        }
    }
    take(std::string_view(style).substr(from));
    return out;
}

class Cleaner {
public:
    /// `pre`: the spaces and line ends of a text are its own.
    void children(const htmlayout::html::Node& of, bool pre, int depth) {
        using htmlayout::html::NodeType;
        // Deeper than anything written; each level is a call.
        if (depth > 400) return;
        for (const auto* n = of.firstChild; n; n = n->next) {
            if (n->type == NodeType::Text) text(*n, pre);
            else if (n->type == NodeType::Element) element(*n, pre, depth);
        }
    }

    std::string out;

private:
    static bool isBlockNode(const htmlayout::html::Node* n) {
        if (!n || n->type != htmlayout::html::NodeType::Element) return false;
        static const Names inlines = {"a", "abbr", "b", "bdi", "bdo", "big", "br", "cite", "code", "data", "del", "dfn", "em",
                                      "font", "i", "img", "ins", "kbd", "mark", "q", "rp", "rt", "ruby", "s", "samp", "small",
                                      "span", "strike", "strong", "sub", "sup", "time", "tt", "u", "var", "wbr"};
        return textElements().count(n->name) && !inlines.count(n->name);
    }

    void text(const htmlayout::html::Node& n, bool pre) {
        if (pre) {
            out += dom::htmlText(n.text);
            return;
        }
        // The white space markup is laid out with, between blocks, is not of the text.
        const bool blank = std::all_of(n.text.begin(), n.text.end(), isSpace);
        const bool edge = !n.prev || !n.next || isBlockNode(n.prev) || isBlockNode(n.next);
        const bool own = n.text.find_first_not_of(' ') == std::string::npos;
        if (blank && edge && (!own || isBlockNode(n.prev) || isBlockNode(n.next))) return;
        std::string s;
        for (char c : n.text) {
            if (!isSpace(c)) s += c;
            else if (s.empty() || s.back() != ' ') s += ' ';
        }
        out += dom::htmlText(s);
    }

    void element(const htmlayout::html::Node& n, bool pre, int depth) {
        if (n.ns != htmlayout::html::Ns::Html || droppedElements().count(n.name)) return;
        if (!textElements().count(n.name)) {
            children(n, pre, depth + 1);
            return;
        }
        const std::string* cls = n.attr("class");
        if (n.name == "br" && cls && *cls == "Apple-interchange-newline") return;  // the mark of a copy's end
        out += "<" + n.name;
        for (const auto& a : n.attrs) {
            const std::string name = lower(a.name);
            if (name == "style") {
                const std::string style = safeStyle(a.value);
                if (!style.empty()) attribute(name, style);
                const size_t space = style.find("white-space: ");
                if (space != std::string::npos) pre = style.compare(space + 13, 3, "pre") == 0;
                continue;
            }
            const bool picture = n.name == "img" && name == "src";
            const bool address = picture || (n.name == "a" && name == "href") || name == "cite";
            const bool chip = name == "contenteditable" && lower(a.value) == "false";
            if (address ? safeAddress(a.value, picture)
                        : chip || textAttributes().count(name) || name.rfind("data-", 0) == 0 || name.rfind("aria-", 0) == 0)
                attribute(name, a.value);
        }
        out += ">";
        if (n.name == "br" || n.name == "hr" || n.name == "img" || n.name == "wbr" || n.name == "col") return;
        if (n.name == "pre") {
            pre = true;
            // The parser takes the first line end after <pre> away.
            if (n.firstChild && !n.firstChild->text.empty() && n.firstChild->text[0] == '\n') out += '\n';
        }
        children(n, pre, depth + 1);
        out += "</" + n.name + ">";
    }

    void attribute(const std::string& name, const std::string& value) {
        out += " " + name + "=\"";
        for (char c : value) {
            if (c == '&') out += "&amp;";
            else if (c == '"') out += "&quot;";
            else if (c == '<') out += "&lt;";
            else if (c == '>') out += "&gt;";
            else out += c;
        }
        out += "\"";
    }
};

/// Rows and items copied out of a table or list by a program that puts the
/// rest outside its fragment: what the parser needs round them.
std::string withContext(const std::string& html) {
    size_t at = 0;
    for (;;) {
        while (at < html.size() && isSpace(html[at])) ++at;
        if (html.compare(at, 4, "<!--") != 0) break;
        const size_t end = html.find("-->", at + 4);
        if (end == std::string::npos) return html;
        at = end + 3;
    }
    if (at >= html.size() || html[at] != '<') return html;
    size_t end = at + 1;
    while (end < html.size() && std::isalnum(static_cast<unsigned char>(html[end]))) ++end;
    const std::string tag = lower(std::string_view(html).substr(at + 1, end - at - 1));
    if (tag == "td" || tag == "th") return "<table><tr>" + html + "</tr></table>";
    if (tag == "tr" || tag == "tbody" || tag == "thead" || tag == "tfoot" || tag == "col" || tag == "colgroup")
        return "<table>" + html + "</table>";
    if (tag == "li") return "<ul>" + html + "</ul>";
    return html;
}

}  // namespace

std::string markupOf(const dom::Range& range, bool absolute) {
    dom::Node* common = range.commonAncestorContainer();
    if (!common || range.collapsed()) return "";
    RangeWriter w(range, absolute);
    if (asText(common)) {
        w.node(common);
        common = common->parentNode();
    } else {
        w.children(common);
    }
    if (w.out.empty()) return "";

    dom::Element* const inner = asElement(common);
    const bool spaces = inner && keepsSpaces(inner) && w.out.find_first_of("\n\t") != std::string::npos;
    bool wrapped = false;
    for (dom::Node* n = common; dom::Element* el = asElement(n); n = n->parentNode()) {
        if (el->hasAttribute("contenteditable") && el->getAttribute("contenteditable") != "false") break;
        if (isFrame(el) || isTag(el, {"MENU"})) {
            w.wrap(el);
            wrapped = true;
            continue;
        }
        if (wrapped || isTag(el, {"HTML", "BODY"})) break;
        if (isBlock(el)) {
            const bool heading = isTag(el, {"H1", "H2", "H3", "H4", "H5", "H6"}) &&
                                 atStart(el, {range.startContainer(), range.startOffset()}) &&
                                 atEnd(el, {range.endContainer(), range.endOffset()});
            if (heading || isTag(el, {"PRE"})) {
                w.wrap(el);
                wrapped = true;
            }
            break;
        }
        if (isTag(el, {"A", "ABBR", "B", "BIG", "CITE", "CODE", "DEL", "EM", "FONT", "I", "INS", "KBD", "MARK", "Q", "S", "SAMP",
                       "SMALL", "SPAN", "STRIKE", "STRONG", "SUB", "SUP", "TT", "U", "VAR"}))
            w.wrap(el);
    }
    if (spaces && !wrapped) w.out = "<span style=\"white-space: pre-wrap;\">" + w.out + "</span>";
    return w.out;
}

std::string safeMarkup(const std::string& html) {
    const htmlayout::html::Tree tree = htmlayout::html::parseFragment(withContext(html), {});
    Cleaner c;
    c.children(*tree.root, false, 0);
    return c.out;
}

}  // namespace bro::engine::edit
