#include "dom/accessibility.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/math_text.h"
#include "dom/text_node.h"

#include <cctype>

namespace bro::dom {

std::string lowerTagName(const Element* el) {
    if (!el) return {};
    std::string tag = el->localName();
    for (char& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return tag;
}

namespace {

bool attrIs(const Element* el, const char* name, const char* value) {
    return el->hasAttribute(name) && el->getAttribute(name) == value;
}

bool isHeadingTag(const std::string& t) {
    return t.size() == 2 && t[0] == 'h' && t[1] >= '1' && t[1] <= '6';
}

// Inline by default, for a tree with no computed style yet.
bool isInlineTag(const std::string& t) {
    static const char* const kInline[] = {"a",   "abbr", "b",    "bdi",  "bdo", "cite", "code", "data", "dfn",
                                          "em",  "i",    "kbd",  "mark", "q",   "s",    "samp", "small", "span",
                                          "strong", "sub", "sup", "time", "u",  "var",  "label"};
    for (const char* k : kInline)
        if (t == k) return true;
    return false;
}

void appendBounded(std::string& out, std::string_view chunk, size_t maxBytes) {
    if (out.size() >= maxBytes) return;
    const size_t avail = maxBytes - out.size();
    out.append(chunk.substr(0, avail));
}

bool isMathRoot(const Element* el, const std::string& tag) {
    return tag == "math" && el->ns() == Element::Namespace::MathML;
}

void appendRendered(const Node* n, std::string& out, size_t maxBytes) {
    if (out.size() >= maxBytes) return;
    if (n->nodeType() == NodeType::Text) {
        appendBounded(out, static_cast<const TextNode*>(n)->data(), maxBytes);
        return;
    }
    if (n->nodeType() != NodeType::Element) return;
    const auto* el = static_cast<const Element*>(n);
    if (el->hasAttribute("hidden") || ariaValue(el, "aria-hidden") == "true") return;
    const auto& style = el->computedStyle();
    if (auto it = style.find("display"); it != style.end() && it->second == "none") return;
    if (auto it = style.find("visibility"); it != style.end() && it->second == "hidden") return;
    const std::string tag = lowerTagName(el);
    if (tag == "script" || tag == "style" || tag == "template") return;
    if (el->ns() == Element::Namespace::SVG && (tag == "title" || tag == "desc" || tag == "metadata")) return;
    if (tag == "img") {
        if (el->hasAttribute("alt")) {
            appendBounded(out, " ", maxBytes);
            appendBounded(out, el->getAttribute("alt"), maxBytes);
            appendBounded(out, " ", maxBytes);
        }
        return;
    }
    // A block's text is a word apart; an inline element's runs on.
    const auto d = style.find("display");
    const std::string display = d != style.end() ? d->second : std::string();
    if (isMathRoot(el, tag)) {
        const bool block = display == "block math" || display == "block";
        if (block) appendBounded(out, " ", maxBytes);
        appendBounded(out, mathText(el), maxBytes);
        if (block) appendBounded(out, " ", maxBytes);
        return;
    }
    const bool inlineBox = display.empty() ? isInlineTag(tag) : display.rfind("inline", 0) == 0;
    if (!inlineBox) appendBounded(out, " ", maxBytes);
    if (el->hasShadow()) {
        for (const Node* c : el->composedChildNodes()) appendRendered(c, out, maxBytes);
    } else {
        for (const Node* c : el->childNodes()) appendRendered(c, out, maxBytes);
    }
    if (!inlineBox) appendBounded(out, " ", maxBytes);
}

std::string labelledBy(const Element* el, Document* doc) {
    if (!doc) return {};
    const std::string& ids = el->getAttribute("aria-labelledby");
    std::string out;
    size_t i = 0;
    while (i < ids.size()) {
        while (i < ids.size() && std::isspace(static_cast<unsigned char>(ids[i]))) ++i;
        size_t j = i;
        while (j < ids.size() && !std::isspace(static_cast<unsigned char>(ids[j]))) ++j;
        if (j > i) {
            if (const Element* l = doc->getElementById(ids.substr(i, j - i))) out += " " + renderedText(l);
        }
        i = j;
    }
    return collapseWhitespace(out);
}

const Element* findLabelForId(const Node* node, const std::string& targetId) {
    if (!node || node->nodeType() != NodeType::Element) return nullptr;
    const auto* el = static_cast<const Element*>(node);
    if (lowerTagName(el) == "label" && el->getAttribute("for") == targetId) return el;
    for (const Node* c : el->childNodes()) {
        if (const Element* hit = findLabelForId(c, targetId)) return hit;
    }
    return nullptr;
}

// A form control's <label>: one naming it with for=, else one wrapping it.
std::string labelFor(const Element* el, Document* doc) {
    if (doc && !el->id().empty()) {
        if (const Element* root = doc->documentElement()) {
            if (const Element* l = findLabelForId(root, el->id())) {
                std::string t = renderedText(l);
                if (!t.empty()) return t;
            }
        }
    }
    for (const Element* p = el->parentElement(); p; p = p->parentElement()) {
        if (lowerTagName(p) == "label") return renderedText(p);
    }
    return {};
}

}  // namespace

bool isFormula(const Element* el) {
    return el && el->ns() == Element::Namespace::MathML && isMathRoot(el, lowerTagName(el));
}

std::string collapseWhitespace(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool space = false;
    for (unsigned char c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
            space = !out.empty();
            continue;
        }
        if (space) out += ' ';
        space = false;
        out += static_cast<char>(c);
    }
    return out;
}

std::string renderedText(const Element* el, size_t maxBytes) {
    if (!el) return {};
    std::string out;
    if (el->hasShadow()) {
        for (const Node* c : el->composedChildNodes()) appendRendered(c, out, maxBytes);
    } else {
        for (const Node* c : el->childNodes()) appendRendered(c, out, maxBytes);
    }
    return collapseWhitespace(out);
}

std::string accessibleRole(const Element* el) {
    if (!el) return {};
    if (const std::string& r = ariaValue(el, "role"); !r.empty()) {
        // The first token of a role list; "presentation"/"none" strip it.
        const size_t sp = r.find(' ');
        std::string first = sp == std::string::npos ? r : r.substr(0, sp);
        if (first == "presentation" || first == "none") return {};
        if (!first.empty()) return first;
    }
    const std::string tag = lowerTagName(el);
    if (tag == "button") return "button";
    if (tag == "a") return el->hasAttribute("href") ? "link" : "";
    if (tag == "input") {
        const std::string& type = el->getAttribute("type");
        if (type == "checkbox") return "checkbox";
        if (type == "radio") return "radio";
        if (type == "range") return "slider";
        if (type == "number") return "spinbutton";
        if (type == "button" || type == "submit" || type == "reset" || type == "image") return "button";
        if (type == "hidden") return {};
        if (type == "search") return "searchbox";
        return "textbox";
    }
    if (tag == "textarea") return "textbox";
    if (tag == "select") return el->hasAttribute("multiple") ? "listbox" : "combobox";
    if (tag == "option") return "option";
    if (tag == "dialog") return "dialog";
    if (tag == "terminal") return "terminal";
    if (isHeadingTag(tag)) return "heading";
    if (tag == "ul" || tag == "ol" || tag == "menu") return "list";
    if (tag == "li") return "listitem";
    if (tag == "img") return el->hasAttribute("alt") && el->getAttribute("alt").empty() ? "" : "img";
    if (isMathRoot(el, tag)) return "math";
    if (tag == "canvas") return "canvas";
    if (tag == "table") return "table";
    if (tag == "tr") return "row";
    if (tag == "td") return "cell";
    if (tag == "th") return "columnheader";
    if (tag == "nav") return "navigation";
    if (tag == "aside") return "complementary";
    if (tag == "main") return "main";
    if (tag == "header") return "banner";
    if (tag == "footer") return "contentinfo";
    if (tag == "section") return "region";
    if (tag == "form") return "form";
    if (tag == "progress") return "progressbar";
    if (tag == "meter") return "meter";
    if (tag == "output") return "status";
    if (tag == "details") return "group";
    if (tag == "summary") return "button";
    if (tag == "html" || tag == "body") return "document";
    if (attrIs(el, "contenteditable", "true") || attrIs(el, "contenteditable", "")) return "textbox";
    return {};
}

bool isInteractiveRole(const std::string& r) {
    return r == "button" || r == "link" || r == "textbox" || r == "searchbox" || r == "checkbox" || r == "radio" ||
           r == "switch" || r == "slider" || r == "spinbutton" || r == "combobox" || r == "option" ||
           r == "menuitem" || r == "menuitemcheckbox" || r == "menuitemradio" || r == "tab" || r == "treeitem";
}

bool roleNamedFromContent(const std::string& r) {
    return r == "button" || r == "link" || r == "option" || r == "menuitem" || r == "menuitemcheckbox" ||
           r == "menuitemradio" || r == "tab" || r == "treeitem" || r == "heading" || r == "cell" ||
           r == "columnheader" || r == "rowheader" || r == "listitem" || r == "checkbox" || r == "radio" ||
           r == "switch" || r == "tooltip" || r == "status" || r == "alert";
}

std::string accessibleName(const Element* el, Document* doc) { return accessibleName(el, doc, accessibleRole(el)); }

std::string accessibleName(const Element* el, Document* doc, const std::string& role) {
    if (!el) return {};
    if (el->hasAttribute("aria-labelledby")) {
        std::string n = labelledBy(el, doc);
        if (!n.empty()) return n;
    } else if (const ElementInternalsData* d = el->internals()) {
        std::string n;
        for (const ElementHandle& h : d->labelledBy)
            if (const Element* l = h.get()) n += " " + renderedText(l);
        n = collapseWhitespace(n);
        if (!n.empty()) return n;
    }
    if (const std::string& label = ariaValue(el, "aria-label"); !label.empty()) {
        std::string n = collapseWhitespace(label);
        if (!n.empty()) return n;
    }
    const std::string tag = lowerTagName(el);
    const bool control = tag == "input" || tag == "textarea" || tag == "select" || tag == "meter" ||
                         tag == "progress" || tag == "output" || isFormAssociatedCustom(el);
    if (control) {
        const std::string& type = el->getAttribute("type");
        if (tag == "input" && (type == "button" || type == "submit" || type == "reset")) {
            std::string v = el->getAttribute("value");  // what its button shows
            if (v.empty()) v = type == "submit" ? "Submit" : type == "reset" ? "Reset" : "";
            if (!v.empty()) return collapseWhitespace(v);
        }
        std::string n = labelFor(el, doc);
        if (!n.empty()) return n;
    }
    if (isMathRoot(el, tag)) return mathText(el);
    if ((tag == "img" || isImageButton(el)) && el->hasAttribute("alt")) return collapseWhitespace(el->getAttribute("alt"));
    if (roleNamedFromContent(role) && (!control || isFormAssociatedCustom(el))) {
        std::string n = renderedText(el);
        if (!n.empty()) return n;
    }
    if (el->hasAttribute("title")) return collapseWhitespace(el->getAttribute("title"));
    if (el->hasAttribute("placeholder")) return collapseWhitespace(el->getAttribute("placeholder"));
    return {};
}

}  // namespace bro::dom
