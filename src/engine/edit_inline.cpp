#include "engine/edit_inline.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace bro::engine::edit {

namespace {

const Format kFormats[] = {
    {"bold", "formatBold", "B", {"B", "STRONG"}, "font-weight", "normal"},
    {"italic", "formatItalic", "I", {"I", "EM"}, "font-style", "normal"},
    {"underline", "formatUnderline", "U", {"U", "INS"}, "text-decoration-line", "none"},
    {"strikethrough", "formatStrikeThrough", "S", {"S", "STRIKE", "DEL"}, "text-decoration-line", "none"},
    {"subscript", "formatSubscript", "SUB", {"SUB"}, "", ""},
    {"superscript", "formatSuperscript", "SUP", {"SUP"}, "", ""},
    {"forecolor", "formatFontColor", "SPAN", {}, "color", nullptr},
    {"backcolor", "formatBackColor", "SPAN", {}, "background-color", nullptr},
    {"hilitecolor", "formatBackColor", "SPAN", {}, "background-color", nullptr},
    {"fontname", "formatFontName", "SPAN", {}, "font-family", nullptr},
    {"fontsize", "formatFontSize", "SPAN", {}, "font-size", nullptr},
    {"createlink", "insertLink", "A", {"A"}, "", nullptr},
};

bool named(const dom::Element* el, const Format& f) {
    return std::any_of(f.tags.begin(), f.tags.end(), [&](const char* t) { return el->tagName() == t; });
}

std::string computed(dom::Element* el, const char* property) {
    const auto& style = el->computedStyle();
    const auto it = style.find(property);
    return it == style.end() ? std::string() : it->second;
}

bool heavy(const std::string& weight) { return weight == "bold" || weight == "bolder" || std::atoi(weight.c_str()) >= 600; }

/// Whether an element's own look has it: what shows `property` as on.
bool shows(const Format& f, dom::Element* el) {
    const std::string p = f.property, v = computed(el, f.property);
    if (p == "font-weight") return heavy(v);
    if (p == "font-style") return v == "italic" || v.rfind("oblique", 0) == 0;
    if (p == "text-decoration-line") {
        const char* line = f.command == std::string("underline") ? "underline" : "line-through";
        return v.find(line) != std::string::npos || computed(el, "text-decoration").find(line) != std::string::npos;
    }
    return false;
}

/// An element that is there for the format's sake: `<b>`, or a style of its own that sets it.
bool carries(const Format& f, dom::Element* el) {
    if (named(el, f)) return true;
    if (!*f.property || isBlock(el)) return false;
    if (!el->style().getProperty(f.property).empty()) return true;
    if (std::string(f.property) == "text-decoration-line") return !el->style().getProperty("text-decoration").empty();
    return std::string(f.property) == "background-color" && !el->style().getProperty("background").empty();
}

/// Takes the format from an element that carries it: the element goes, unless it is there for more.
void strip(dom::Document* doc, const Format& f, dom::Element* el) {
    if (*f.property) el->style().removeProperty(f.property);
    if (std::string(f.property) == "text-decoration-line") el->style().removeProperty("text-decoration");
    if (std::string(f.property) == "background-color") el->style().removeProperty("background");
    const bool plain = el->style().empty();
    if (plain) el->removeAttribute("style");
    if (!named(el, f) && el->tagName() != "SPAN") return;
    const bool bare = el->attributes().empty() || (plain && el->attributes().size() == 1 && el->hasAttribute("style"));
    if (f.command == std::string("createlink") || bare) unwrap(el);
    else if (el->tagName() != "SPAN") rename(doc, el, "span");
}

/// Cuts `el` so that it holds `leaf` and nothing beside it.
dom::Element* alone(dom::Element* el, dom::Node* leaf) {
    dom::Element* rest = splitAt(el, after(leaf));
    if (!hasContent(rest)) rest->parentNode()->removeChild(rest);
    dom::Element* mid = splitAt(el, before(leaf));
    if (!hasContent(el)) el->parentNode()->removeChild(el);
    return mid;
}

void strips(dom::Document* doc, dom::Element* host, dom::Node* leaf, const Format& f) {
    for (;;) {
        dom::Element* found = nullptr;
        for (dom::Node* n = leaf->parentNode(); n && n != host; n = n->parentNode())
            if (dom::Element* el = asElement(n); el && !isBlock(el) && carries(f, el)) found = el;
        if (!found) return;
        strip(doc, f, alone(found, leaf));
    }
}

bool sameShell(const dom::Element* a, const dom::Element* b) {
    if (a->tagName() != b->tagName() || a->style().cssText() != b->style().cssText()) return false;
    const auto& x = a->attributes();
    const auto& y = b->attributes();
    if (x.size() != y.size() || a->hasAttribute("id")) return false;
    return std::all_of(x.begin(), x.end(), [&](const auto& kv) {
        const auto it = y.find(kv.first);
        return it != y.end() && it->second == kv.second;
    });
}

/// `<b>a</b><b>b</b>` is one.
void mergeSides(dom::Element* el) {
    auto side = [&](int by) -> dom::Element* {
        const auto& kids = el->parentNode()->childNodes();
        const int i = indexOf(el) + by;
        dom::Element* s = i >= 0 && i < static_cast<int>(kids.size()) ? asElement(kids[static_cast<size_t>(i)]) : nullptr;
        return s && !isBlock(s) && !s->childNodes().empty() && sameShell(s, el) ? s : nullptr;
    };
    if (dom::Element* next = side(1)) {
        moveChildren(next, el);
        next->parentNode()->removeChild(next);
    }
    if (dom::Element* prev = side(-1)) {
        moveChildren(el, prev);
        el->parentNode()->removeChild(el);
    }
}

/// Puts the leaves, those side by side together, each run in what `make` gives.
template <class Make>
void wrapRuns(dom::Element* host, const std::vector<dom::Node*>& leaves, Make make) {
    // The largest inline elements that hold nothing but leaves of ours.
    std::vector<dom::Node*> tops;
    auto whole = [&](auto& self, dom::Node* n) -> bool {
        if (n->childNodes().empty())
            return std::find(leaves.begin(), leaves.end(), n) != leaves.end() || !hasContent(n);
        return std::all_of(n->childNodes().begin(), n->childNodes().end(), [&](dom::Node* k) { return self(self, k); });
    };
    for (dom::Node* leaf : leaves) {
        dom::Node* top = leaf;
        while (dom::Element* p = asElement(top->parentNode())) {
            if (p == host || isBlock(p) || !whole(whole, p)) break;
            top = p;
        }
        if (std::find(tops.begin(), tops.end(), top) == tops.end()) tops.push_back(top);
    }
    for (size_t i = 0; i < tops.size();) {
        size_t end = i + 1;
        while (end < tops.size() && tops[end]->parentNode() == tops[i]->parentNode() &&
               indexOf(tops[end]) == indexOf(tops[end - 1]) + 1)
            ++end;
        dom::Element* box = make();
        tops[i]->parentNode()->insertBefore(box, tops[i]);
        for (; i < end; ++i) {
            tops[i]->parentNode()->removeChild(tops[i]);
            box->appendChild(tops[i]);
        }
        mergeSides(box);
    }
}

}  // namespace

const Format* formatOf(const std::string& command) {
    for (const Format& f : kFormats)
        if (command == f.command) return &f;
    return nullptr;
}

bool hasFormat(const Format& f, dom::Node* leaf, dom::Element* host) {
    dom::Element* own = asElement(leaf) ? asElement(leaf) : asElement(leaf ? leaf->parentNode() : nullptr);
    if (!own) return false;
    // Weight and slant are inherited; a line under the text is drawn by whatever stands round it.
    const std::string p = f.property;
    if (p == "font-weight" || p == "font-style") return shows(f, own);
    for (dom::Element* el = own; el; el = el->parentElement()) {
        if (named(el, f) || (p == "text-decoration-line" && shows(f, el))) return true;
        if (el == host) break;
    }
    return false;
}

std::string formatValue(const Format& f, dom::Node* leaf, dom::Element* host) {
    dom::Element* own = asElement(leaf) ? asElement(leaf) : asElement(leaf ? leaf->parentNode() : nullptr);
    if (!own || f.off) return "";
    if (*f.property && std::string(f.property) != "background-color") return computed(own, f.property);
    for (dom::Element* el = own; el; el = el->parentElement()) {
        if (!*f.property) {
            if (named(el, f)) return el->getAttribute("href");
        } else if (const std::string v = computed(el, f.property); !v.empty() && v != "transparent" && v != "rgba(0, 0, 0, 0)") {
            return v;
        }
        if (el == host) break;
    }
    return "";
}

void clearFormat(dom::Document* doc, dom::Element* host, const std::vector<dom::Node*>& leaves, const Format& f) {
    std::vector<dom::Node*> held;  // by the look of their block: a heading's bold
    for (dom::Node* leaf : leaves) {
        strips(doc, host, leaf, f);
        const std::string p = f.property;
        if (f.off && (p == "font-weight" || p == "font-style") && shows(f, holderOf(leaf, host))) held.push_back(leaf);
    }
    if (!held.empty())
        wrapRuns(host, held, [&] {
            dom::Element* span = doc->createElement("span");
            span->style().setProperty(f.property, f.off);
            return span;
        });
}

void setFormat(dom::Document* doc, dom::Element* host, const std::vector<dom::Node*>& leaves, const Format& f,
               const std::string& value) {
    for (dom::Node* leaf : leaves) strips(doc, host, leaf, f);
    // One raises or lowers, never both.
    const std::string command = f.command;
    if (command == "subscript" || command == "superscript")
        for (dom::Node* leaf : leaves) strips(doc, host, leaf, *formatOf(command == "subscript" ? "superscript" : "subscript"));
    std::vector<dom::Node*> want;
    const std::string p = f.property;
    for (dom::Node* leaf : leaves)
        if (!(f.off && (p == "font-weight" || p == "font-style") && shows(f, holderOf(leaf, host)))) want.push_back(leaf);
    wrapRuns(host, want, [&] {
        std::string tag = f.tag;
        std::transform(tag.begin(), tag.end(), tag.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        dom::Element* el = doc->createElement(tag);
        if (tag == "a") el->setAttribute("href", value);
        else if (tag == "span") el->style().setProperty(f.property, value);
        return el;
    });
}

void clearAll(dom::Document* doc, dom::Element* host, const std::vector<dom::Node*>& leaves) {
    for (const Format& f : kFormats)
        if (std::string(f.command) != "createlink") clearFormat(doc, host, leaves, f);
    for (const char* tag : {"CODE", "FONT", "SMALL", "BIG", "MARK", "TT", "SAMP", "KBD", "VAR", "CITE", "DFN"}) {
        const Format any{"", "", tag, {tag}, "", ""};
        for (dom::Node* leaf : leaves) strips(doc, host, leaf, any);
    }
}

}  // namespace bro::engine::edit
