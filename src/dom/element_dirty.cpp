#include "dom/element.h"
#include "dom/anchor_follow.h"
#include "dom/base_select.h"
#include "dom/document.h"
#include "dom/element_scroll.h"
#include "dom/scroll_controls.h"
#include "dom/shadow_root.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bro::dom {

void Element::setScrollToBottom(bool v) {
    scrollToBottom_ = v;
    if (document_) {
        if (v) document_->addScrollToBottomElement(this);
        else   document_->removeScrollToBottomElement(this);
    }
}

namespace {
std::atomic<uint64_t> g_paintEpoch{1};

// The slot `child` is shown in, when `parent` is a shadow host: what is round
// that slot in the shadow tree holds the child too, though the child's parents
// do not lead through it. Every slot while the assignment is to be worked out.
template <class Fn>
void forSlotsShowing(const Node* child, Node* parent, Fn&& fn) {
    if (!child || !parent || parent->nodeType() != NodeType::Element) return;
    ShadowRoot* root = static_cast<Element*>(parent)->shadowRoot();
    if (!root) return;
    if (root->slotsValid()) {
        if (Element* slot = root->assignedSlot(const_cast<Node*>(child))) fn(slot);
        return;
    }
    for (Element* slot : root->findSlots()) fn(slot);
}
}  // namespace

uint64_t Element::paintEpoch() { return g_paintEpoch.load(std::memory_order_relaxed); }
uint64_t Element::advancePaintEpoch() { return g_paintEpoch.fetch_add(1, std::memory_order_relaxed) + 1; }

void Element::notePaintChanged() { stampPaint(this); }

void Element::stampPaint(Node* from) {
    const uint64_t epoch = paintEpoch();
    for (Node* p = from; p; ) {
        if (p->nodeType() == NodeType::Element) {
            auto* e = static_cast<Element*>(p);
            if (e->paintStamp_.load(std::memory_order_relaxed) == epoch) return;
            e->paintStamp_.store(epoch, std::memory_order_relaxed);
            forSlotsShowing(p, p->parentNode(), [](Element* slot) { stampPaint(slot); });
            p = p->parentNode();
        } else if (p->nodeType() == NodeType::DocumentFragment) {
            auto* sr = dynamic_cast<ShadowRoot*>(p);
            p = sr ? static_cast<Node*>(sr->host()) : nullptr;
        } else {
            p = p->parentNode();
        }
    }
}

void Element::noteScrollContainerStyle() {
    if (!document_) return;
    const auto& s = computedStyle_;
    // Cheap first: no overflow declared at all is the common case.
    if (s.find("overflow-x") == s.end() && s.find("overflow-y") == s.end() && s.find("overflow") == s.end()) {
        document_->noteScrollContainer(this, false);
        return;
    }
    auto scrolls = [](const std::string& ov) { return ov == "auto" || ov == "scroll"; };
    document_->noteScrollContainer(this, scrolls(usedOverflow(s, false)) || scrolls(usedOverflow(s, true)));
}

// A scroll moves what the scroller paints and nothing it paints changes: it
// stamps the scroller's ancestors, whose spans hold its content where the
// scroll had it, and not the scroller, so its content's spans and its scroll
// layer's recording stand (its own span keys its scroll: SpanKey::scrollY).
// A scroll the document's absorber takes (a scroll layer's picture moved by
// the compositor) stamps nothing.
void Element::setScrollTopValue(float v) {
    if (v != scrollTop_) {
        scrollAbsorbed_ = document_ && !hasAnchoredBoxes(*document_) && document_->absorbScroll(this, scrollLeft_, v);
        if (!scrollAbsorbed_) {
            forSlotsShowing(this, parentNode(), [](Element* slot) { stampPaint(slot); });
            stampPaint(parentNode());
        }
        if (document_) document_->noteScrolled(this, scrollLeft_, scrollTop_);
    }
    const bool moved = v != scrollTop_;
    scrollTop_ = v;
    if (document_) document_->noteScrollOffset(this, scrollTop_ != 0.0f || scrollLeft_ != 0.0f);
    if (moved && document_) {
        noteAnchorScroll(*document_);
        noteScrollControls(*document_, this);
    }
}

void Element::setScrollLeftValue(float v) {
    if (v != scrollLeft_) {
        scrollAbsorbed_ = document_ && !hasAnchoredBoxes(*document_) && document_->absorbScroll(this, v, scrollTop_);
        if (!scrollAbsorbed_) {
            forSlotsShowing(this, parentNode(), [](Element* slot) { stampPaint(slot); });
            stampPaint(parentNode());
        }
        if (document_) document_->noteScrolled(this, scrollLeft_, scrollTop_);
    }
    const bool moved = v != scrollLeft_;
    scrollLeft_ = v;
    if (document_) document_->noteScrollOffset(this, scrollTop_ != 0.0f || scrollLeft_ != 0.0f);
    if (moved && document_) {
        noteAnchorScroll(*document_);
        noteScrollControls(*document_, this);
    }
}

void Element::notePathDirty(bool style, bool layout) {
    notePaintChanged();
    if (layout && document_) document_->promoteLayoutDirty();
    const Node* child = this;
    for (Node* p = parent_; p; ) {
        if (p->nodeType() == NodeType::Element) {
            auto* e = static_cast<Element*>(p);
            forSlotsShowing(child, p, [style, layout](Element* slot) { slot->notePathDirty(style, layout); });
            e->noteMarkedChild(child, style, layout);
            if (style) e->styleDescDirty_ = true;
            if (layout) e->layoutDescDirty_ = true;
            child = p;
            p = p->parentNode();
        } else if (p->nodeType() == NodeType::DocumentFragment) {
            // A shadow root: the walk reaches its children from the host.
            auto* sr = dynamic_cast<ShadowRoot*>(p);
            child = nullptr;
            p = sr ? static_cast<Node*>(sr->host()) : nullptr;
            // One laid out beside its host is among what holds the host.
            if (p && sr->options().beside)
                if (Element* around = sr->host()->layoutParent()) around->noteMarkedChild(nullptr, style, layout);
        } else {
            child = p;
            p = p->parentNode();
        }
    }
}

namespace {
constexpr size_t kLongList = 64;   // children
constexpr size_t kFewMarked = 32;
}

void Element::noteMarkedChild(const Node* child, bool style, bool layout) {
    if (!marked_) {
        if (childNodes().size() < kLongList) return;
        marked_ = std::make_unique<MarkedChildren>();
    }
    const auto add = [child](std::vector<const Node*>& list, bool& all, bool flagged) {
        if (all) return;
        if (child && std::find(list.begin(), list.end(), child) != list.end()) return;
        // Flagged with nothing on record: marked while the list was short.
        if (!child || (flagged && list.empty()) || list.size() >= kFewMarked) {
            all = true;
            list.clear();
            return;
        }
        list.push_back(child);
    };
    if (style) add(marked_->style, marked_->allStyle, styleDescDirty_);
    if (layout) add(marked_->layout, marked_->allLayout, layoutDescDirty_);
}

bool Element::takeMarkedChildren(bool style, std::vector<const Node*>& out) {
    out.clear();
    if (!marked_) return false;
    auto& list = style ? marked_->style : marked_->layout;
    bool& all = style ? marked_->allStyle : marked_->allLayout;
    // In a shadow tree, or over one, the children a walk goes through are not
    // the ones the marks came through.
    const bool known = (style ? styleDescDirty_ : layoutDescDirty_) && !all && !list.empty() && !hasShadow() &&
                       !containingShadowRoot();
    if (known) out.swap(list);
    list.clear();
    all = false;
    return known;
}

void Element::markDirty() {
    dirty_ = true;
    layoutDirty_ = true;
    selectorDirty_ = true;
    notePathDirty(true, true);
    if (document_) {
        // Attributed: the document knows *which* element changed, so the layout
        // pass can recompute this element's chain and reuse the rest of the
        // tree. Document::markDirty() — the same call without an element — has
        // to relayout everything instead.
        document_->markElementDirty();
    }
}

void Element::markPaintDirty() {
    // Element still re-resolves (dirty_), but the document is only paint-dirtied
    // so the layout pass can skip the full layoutTree() pass unless the
    // re-resolve turns up an actual geometry change (promoteLayoutDirty).
    dirty_ = true;
    selectorDirty_ = true;   // class / id — descendant rules may re-match
    notePathDirty(true, false);
    if (document_) {
        document_->markPaintDirty();
    }
}

void Element::markLaterSiblingsDirty() {
    Node* p = parentNode();
    if (!p) return;
    bool after = false;
    for (Node* s : p->childNodes()) {
        if (s == this) { after = true; continue; }
        if (after && s->nodeType() == NodeType::Element) static_cast<Element*>(s)->markPaintDirty();
    }
}

void Element::markHoverScopeDirty() {
    // Not dirty_ itself: the pointer entering a descendant does not change this
    // element's own :hover (it was hovered before and after). It only opens the
    // subtree to the scoped hover re-match — see takeHoverScopeDirty.
    hoverScopeDirty_ = true;
    notePathDirty(true, false);
    if (document_) {
        document_->markPaintDirty();
    }
}

void Element::markStyleDirty() {
    // selectorDirty_ stays put: no descendant's rule set can change because of
    // this, and only the inherited values this element hands down can reach
    // them. What the element itself matches can.
    selfMatchDirty_ = true;
    markInlineStyleDirty();
}

void Element::markInlineStyleDirty() {
    // Inline style is not a selector input at all: neither the subtree's
    // matches nor this element's move.
    dirty_ = true;
    notePathDirty(true, false);
    if (document_) {
        document_->markPaintDirty();
    }
}

// Layout does not descend into every element. A <select>/<textarea>/<iframe>
// owns its children (the control reads them straight from the DOM), and an <svg>
// subtree is painted straight from the DOM by layout/svg_paint — none of them
// have layout nodes, so a structural mark left on one would never be consumed
// and the change would silently never reach the screen. The element layout
// stops at does have a node, and re-laying it out is what re-measures the
// control, so redirect there.
static bool layoutOwnsChildren(const Element* e) {
    std::string_view tag = e->tagName();
    return (tag != "SELECT" || isBaseSelect(e)) && tag != "TEXTAREA" && tag != "SVG" && !e->isFrameHost();
}

void Element::markStructureDirty() {
    // A :has() on this element or above (or beside) it can read its children.
    // A sibling combinator (.box:empty + .sib, .box:has(...) ~ .sib) can also
    // read this element's child list from its later siblings.
    if (document_) {
        document_->invalidateHasAround(this, /*includeSelf=*/true);
        if (document_->siblingQualifiers()) markLaterSiblingsDirty();
    }
    Element* target = this;
    // A <slot> is replaced by the nodes assigned to it, so it has no layout node
    // of its own. Its parent's children are what get rebuilt.
    if (tagName() == "SLOT") {
        if (Element* p = parentElement()) target = p;
        else if (ShadowRoot* sr = containingShadowRoot()) target = sr->host();
    }
    if (!target) {
        // Nowhere to pin it — fall back to rebuilding the whole tree, which is
        // slow but always right.
        if (document_) document_->markStructureDirty();
        return;
    }
    for (Element* p = target->parentElement(); p; p = p->parentElement())
        if (!layoutOwnsChildren(p)) target = p;

    target->dirty_ = true;
    target->structureDirty_ = true;
    // The child list is a selector input: inserting an <li> changes which
    // sibling matches :last-child, and :nth-child renumbers from the insertion
    // point on. So the children re-match (childListDirty_), and the restyle
    // walk carries it further down only where a child's move or new place can
    // reach (Document::resolveStylesRecursive). A list whose change was pinned
    // on an ancestor that owns layout (an <svg>'s, a <select>'s) re-matches
    // that ancestor's whole subtree, as a class change does.
    if (target == this) target->childListDirty_ = true;
    else target->selectorDirty_ = true;
    target->notePathDirty(true, true);
    if (document_) document_->markElementStructureDirty();
}

}  // namespace bro::dom
