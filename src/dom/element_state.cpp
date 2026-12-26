#include "dom/element_state.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "dom/scroll_motion.h"
#include "dom/shadow_root.h"
#include "dom/text_node.h"

#include <cstdint>

namespace bro::dom {

namespace {

bool isSubmitButton(const Element* el) { return buttonKindOf(el) == ButtonKind::Submit; }

const Element* firstSubmitButton(const Node* in, const Element* form) {
    for (const Node* n : in->childNodes()) {
        if (n->nodeType() != NodeType::Element) continue;
        const auto* el = static_cast<const Element*>(n);
        if (isSubmitButton(el) && formOwner(el) == form) return el;
        if (const Element* found = firstSubmitButton(el, form)) return found;
    }
    return nullptr;
}

// The first strong character's direction: 1 left to right, -1 right to left, 0 none.
int strongDirection(const std::string& text) {
    for (size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i]);
        const int more = c < 0xC0 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
        uint32_t cp = more == 0 ? c : c & (0x3Fu >> more);
        for (int k = 1; k <= more && i + static_cast<size_t>(k) < text.size(); ++k)
            cp = (cp << 6) | (static_cast<unsigned char>(text[i + static_cast<size_t>(k)]) & 0x3Fu);
        i += static_cast<size_t>(more) + 1;
        if ((cp >= 0x590 && cp <= 0x8FF && !(cp >= 0x660 && cp <= 0x669)) || cp == 0x200F || (cp >= 0xFB1D && cp <= 0xFDFF) ||
            (cp >= 0xFE70 && cp <= 0xFEFE) || (cp >= 0x10800 && cp <= 0x10FFF) || (cp >= 0x1E800 && cp <= 0x1EFFF))
            return -1;
        if ((cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') || cp == 0x200E) return 1;
        const bool neutral = cp < 0xAA || (cp >= 0x2000 && cp <= 0x2BFF) || (cp >= 0x3000 && cp <= 0x3004) || cp == 0xD7 || cp == 0xF7 || cp == 0xAB || cp == 0xBB;
        if (!neutral) return 1;
    }
    return 0;
}

int directionOfText(const Node* in) {
    for (const Node* n : in->childNodes()) {
        int found = 0;
        if (n->nodeType() == NodeType::Text) {
            found = strongDirection(static_cast<const TextNode*>(n)->data());
        } else if (n->nodeType() == NodeType::Element) {
            const auto* el = static_cast<const Element*>(n);
            const std::string& tag = el->tagName();
            if (tag == "SCRIPT" || tag == "STYLE" || tag == "BDI" || tag == "TEXTAREA" || el->hasAttribute("dir")) continue;
            found = directionOfText(el);
        }
        if (found) return found;
    }
    return 0;
}

std::string styleOf(const Element* el, const char* name) {
    const auto it = el->computedStyle().find(name);
    return it == el->computedStyle().end() ? std::string() : it->second;
}

}  // namespace

bool isDefaultControl(const Element* el) {
    if (!el) return false;
    if (isHtmlTag(el, "OPTION")) return el->hasAttribute("selected");
    if (isHtmlTag(el, "INPUT")) {
        const InputKind kind = inputKindOf(el);
        if (kind == InputKind::Checkbox || kind == InputKind::Radio) return el->hasAttribute("checked");
    }
    if (!isSubmitButton(el)) return false;
    const Element* form = formOwner(el);
    const Node* root = form ? treeRootOf(form) : nullptr;
    return root && firstSubmitButton(root, form) == el;
}

bool isRightToLeft(const Element* el) {
    while (el) {
        std::string dir = el->getAttribute("dir");
        for (char& c : dir) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        if (dir == "rtl" || dir == "ltr") return dir == "rtl";
        if (dir == "auto" || isHtmlTag(el, "BDI")) {
            const bool field = isHtmlTag(el, "INPUT") || isHtmlTag(el, "TEXTAREA");
            const int found = field ? strongDirection(liveValue(el)) : directionOfText(el);
            return found < 0;
        }
        if (isHtmlTag(el, "INPUT") && inputKindOf(el) == InputKind::Tel) return false;
        const Element* up = el->parentElement();
        if (!up)
            if (const ShadowRoot* root = el->containingShadowRoot()) up = root->host();
        el = up;
    }
    return false;
}

bool slotIsFilled(const Element* el) {
    if (!el || !isHtmlTag(el, "SLOT")) return false;
    ShadowRoot* root = el->containingShadowRoot();
    return root && !root->assignedNodes(const_cast<Element*>(el)).empty();
}

std::string scrollStateOf(const Element* el, std::string_view feature) {
    std::string out;
    const auto say = [&](const char* words) { out += out.empty() ? words : std::string(" ") + words; };
    if (!el) return out;
    const bool rtl = styleOf(el, "direction") == "rtl";
    const auto edges = [&](bool top, bool bottom, bool left, bool right) {
        if (top) say("top block-start");
        if (bottom) say("bottom block-end");
        if (left) say(rtl ? "left inline-end" : "left inline-start");
        if (right) say(rtl ? "right inline-start" : "right inline-end");
        if (top || bottom) say("y block");
        if (left || right) say("x inline");
    };
    if (feature == "stuck") {
        const AbsolutePoint d = stickyOffset(el);
        edges(d.y > 0, d.y < 0, d.x > 0, d.x < 0);
        return out;
    }
    if (feature == "scrollable") {
        const Document* doc = el->document();
        if (doc && doc->documentElement() == el) {
            const float y = doc->viewportScrollY(), most = el->layoutBox().fullHeight() - doc->layoutViewportHeight();
            edges(y > 0.5f, y < most - 0.5f, false, false);
            return out;
        }
        const float x = clampedScrollLeftOf(el), y = clampedScrollTopOf(el);
        const bool on = elementClipsOverflow(el) && styleOf(el, "overflow") != "clip";
        const ScrollRange rx = scrollRangeOf(el, true), ry = scrollRangeOf(el, false);
        if (on) edges(y > ry.min + 0.5f, y < ry.max - 0.5f, x > rx.min + 0.5f, x < rx.max - 0.5f);
        return out;
    }
    Document* doc = el->document();
    const ScrollMotion* motion = doc ? doc->scrollMotion() : nullptr;
    if (!motion) return out;
    if (feature == "snapped") {
        bool x = false, y = false;
        motion->snappedOn(el, x, y);
        if (x) say("x inline");
        if (y) say("y block");
        if (x && y) say("both");
    } else if (feature == "scrolled") {
        int x = 0, y = 0;
        motion->lastWay(el, x, y);
        edges(y < 0, y > 0, x < 0, x > 0);
    }
    return out;
}

}  // namespace bro::dom
