// The top layer: an ordered set of elements painted over the whole document,
// each above its own ::backdrop, outside every ancestor's stacking context and
// overflow clip, and hit-tested before anything else (CSS Position 4 §top
// layer; HTML's "add an element to the top layer" / "remove ... immediately").
//
// The Document only keeps the set and answers the questions everything else
// asks of it: is this element in it, which entry blocks the rest of the page
// (the topmost modal one), and is a node inert because of that. Painting it
// is DrawTraversal's (paintTopLayer), hit testing it is the engine's
// (Engine::hitTest), and entering or leaving it is the client's: a modal
// dialog (bronze_host/host_dialog.cpp), a popover (host_popover.cpp) or an
// element shown fullscreen (host_fullscreen.cpp).

#include "dom/base_select.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/shadow_root.h"

#include <algorithm>
#include <iterator>

namespace bro::dom {

namespace {

// The shadow-including parent: a shadow root's parent is its host.
const Node* composedParent(const Node* n) {
    if (!n) return nullptr;
    if (const Node* p = n->parentNode()) return p;
    if (auto* sr = dynamic_cast<const ShadowRoot*>(n)) return sr->host();
    return nullptr;
}

bool isShadowIncludingInclusiveAncestor(const Node* ancestor, const Node* node) {
    for (const Node* cur = node; cur; cur = composedParent(cur)) {
        if (cur == ancestor) return true;
    }
    return false;
}

bool hasOverlay(const Element* el) {
    const auto it = el->computedStyle().find("overlay");
    return it != el->computedStyle().end() && it->second == "auto";
}

}  // namespace

void Document::addToTopLayer(Element* el, bool modal, std::string requiredAttribute) {
    if (!el) return;
    removeFromTopLayer(el);
    topLayer_.push_back({el, modal, std::move(requiredAttribute)});
    // :modal and the paint order both changed; the element also leaves its
    // ancestors' stacking contexts, which is a re-record, not only a restyle.
    el->markDirty();
    if (Element* select = selectOfPart(el)) select->markDirty();   // its :open
    markDirty();
}

void Document::addPopover(Element* el, Element* invoker, Element* focusBefore) {
    addToTopLayer(el, /*modal=*/false, "popover");
    if (el) topLayer_.back().popover = true, topLayer_.back().invoker = invoker, topLayer_.back().focusBefore = focusBefore;
}

void Document::addFullscreen(Element* el) {
    if (!el) return;
    removeFullscreen(el);
    if (el != documentElement_) {
        addToTopLayer(el, /*modal=*/false);
        topLayer_.back().fullscreen = true;
    }
    fullscreen_.push_back(el == documentElement_ ? nullptr : el);
    el->markDirty();
    markDirty();
}

bool Document::removeFullscreen(Element* el) {
    if (!el) return false;
    const auto isIt = [&](const Element* e) { return e == el || (!e && el == documentElement_); };
    if (std::erase_if(fullscreen_, isIt) == 0) return false;
    removeFromTopLayer(el);
    el->markDirty();
    markDirty();
    return true;
}

bool Document::isFullscreen(const Element* el) const {
    if (!el) return false;
    for (const Element* e : fullscreen_)
        if (e == el || (!e && el == documentElement_)) return true;
    return false;
}

Element* Document::fullscreenElement() const {
    if (fullscreen_.empty()) return nullptr;
    return fullscreen_.back() ? fullscreen_.back() : documentElement_;
}

bool Document::removeFromTopLayer(Element* el) {
    auto it = std::find_if(topLayer_.begin(), topLayer_.end(),
                           [el](const TopLayerEntry& e) { return e.element == el; });
    if (it == topLayer_.end()) return false;
    if (it->fullscreen) std::erase(fullscreen_, el);
    const Element* under = it == topLayer_.begin() ? nullptr : std::prev(it)->element;
    topLayer_.erase(it);
    // A freed element (freeNode) is no longer safe to touch: only mark the
    // document. A live one re-resolves its :modal styles.
    if (ownsNode(el)) {
        if (hasOverlay(el)) leavingTopLayer_.push_back({el, el->nodeId(), under});
        el->markDirty();
        if (Element* select = selectOfPart(el)) select->markDirty();
    }
    markDirty();
    return true;
}

void Document::setOverlay(Element* el, htmlayout::css::ComputedStyle& style) const {
    if (!topLayer_.empty() && isInTopLayer(el)) style["overlay"] = "auto";
    else if (const auto it = style.find("overlay"); it != style.end()) style.erase(it);
}

std::vector<Element*> Document::topLayerPainted() const {
    std::vector<Element*> order;
    for (const auto& e : topLayer_) order.push_back(e.element);
    // The last to leave first: another that left was put over what was there.
    for (auto l = leavingTopLayer_.rbegin(); l != leavingTopLayer_.rend(); ++l) {
        if (!resolveNode(l->el, l->id) || !hasOverlay(l->el)) continue;
        if (std::find(order.begin(), order.end(), l->el) != order.end()) continue;
        const auto under = std::find(order.begin(), order.end(), l->under);
        order.insert(under == order.end() ? order.begin() : std::next(under), l->el);
    }
    return order;
}

bool Document::paintsInTopLayer(const Element* el) const {
    if (isInTopLayer(el)) return true;
    return std::any_of(leavingTopLayer_.begin(), leavingTopLayer_.end(),
                       [&](const LeavingTopLayer& l) { return l.el == el && l.id == el->nodeId() && hasOverlay(el); });
}

bool Document::isInTopLayer(const Element* el) const {
    for (const auto& e : topLayer_) {
        if (e.element == el) return true;
    }
    return false;
}

Element* Document::topLayerBlockingElement() const {
    for (auto it = topLayer_.rbegin(); it != topLayer_.rend(); ++it) {
        if (it->modal) return it->element;
    }
    return nullptr;
}

bool Document::isInert(const Node* node) const {
    if (!node) return false;
    for (const Node* n = node; n; n = n->parentNode())
        if (n->nodeType() == NodeType::Element && static_cast<const Element*>(n)->hasAttribute("inert")) return true;
    if (topLayer_.empty()) return false;
    // The blocking element and every entry above it stay live; everything
    // else in the document is inert.
    size_t blocking = topLayer_.size();
    for (size_t i = topLayer_.size(); i-- > 0;) {
        if (topLayer_[i].modal) { blocking = i; break; }
    }
    if (blocking == topLayer_.size()) return false;
    for (size_t i = blocking; i < topLayer_.size(); ++i) {
        if (isShadowIncludingInclusiveAncestor(topLayer_[i].element, node)) return false;
    }
    return true;
}

bool Document::pruneTopLayer() {
    std::erase_if(leavingTopLayer_, [&](const LeavingTopLayer& l) { return !resolveNode(l.el, l.id) || !hasOverlay(l.el); });
    if (topLayer_.empty()) return false;
    std::vector<Element*> gone;
    for (const auto& e : topLayer_) {
        Element* el = e.element;
        bool keep = ownsNode(el) && documentElement_ &&
                    isShadowIncludingInclusiveAncestor(documentElement_, el);
        if (keep && !e.requiredAttribute.empty() && !el->hasAttribute(e.requiredAttribute)) {
            keep = false;
        }
        if (!keep) gone.push_back(el);
    }
    for (Element* el : gone) removeFromTopLayer(el);
    return !gone.empty();
}

}  // namespace bro::dom
