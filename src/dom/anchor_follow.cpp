#include "dom/anchor_follow.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/layout_node_adapter.h"

#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace bro::dom {

namespace {

using htmlayout::layout::LayoutNode;

// The nodes are the layout tree's own: good until it changes, and it changes
// only in Document::performLayout, which takes the list again. One whose
// element has gone is not touched, since that dirties the layout first.
using Anchored = std::vector<LayoutNode*>;
const std::string kSlot = "anchored";

Anchored* anchoredOf(Document& doc) {
    auto& slots = doc.hostSlots();
    if (slots.empty()) return nullptr;
    const auto it = slots.find(kSlot);
    return it == slots.end() ? nullptr : static_cast<Anchored*>(it->second.get());
}

struct Followed { bool changed = false, relayout = false; };
Followed follow(const Anchored& boxes) {
    Followed out;
    for (LayoutNode* node : boxes) {
        const auto f = htmlayout::layout::followAnchor(node);
        out.relayout = out.relayout || f.relayout;
        if (!f.changed) continue;
        out.changed = true;
        if (Element* e = LayoutNodeAdapter::elementFor(node)) e->notePaintChanged();
    }
    return out;
}

// The layout node of an element: down from the root by its ancestors.
LayoutNode* adapterOf(LayoutNode* root, const Element* el) {
    std::unordered_set<const Element*> chain;
    for (const Element* e = el; e; e = e->layoutParent()) chain.insert(e);
    for (LayoutNode* at = root; at;) {
        if (static_cast<LayoutNodeAdapter*>(at)->element() == el) return at;
        LayoutNode* next = nullptr;
        for (LayoutNode* c : at->children()) {
            const Element* e = static_cast<LayoutNodeAdapter*>(c)->element();
            if (e && chain.count(e)) { next = c; break; }
        }
        at = next;
    }
    return nullptr;
}

} // namespace

bool takeAnchoredBoxes(Document& doc) {
    const auto& boxes = htmlayout::layout::anchoredBoxes();
    if (boxes.empty()) {
        if (!doc.hostSlots().empty()) doc.hostSlots().erase(kSlot);
        return false;
    }
    auto kept = std::make_shared<Anchored>(boxes);
    doc.hostSlots()[kSlot] = kept;
    return follow(*kept).relayout;
}

void noteAnchorScroll(Document& doc) {
    if (doc.isLayoutDirty()) return;   // the coming layout places them afresh
    const Anchored* boxes = anchoredOf(doc);
    if (!boxes) return;
    const Followed f = follow(*boxes);
    if (f.relayout) doc.markElementDirty();
    else if (f.changed) doc.markPaintDirty();
}

bool hasAnchoredBoxes(Document& doc) { return anchoredOf(doc) != nullptr; }

// ---------------------------------------------------------------------------
// What htmlayout asks of a node
// ---------------------------------------------------------------------------

LayoutNode* LayoutNodeAdapter::implicitAnchor() const {
    if (pseudoHost_) return pseudoIsText_ ? nullptr : parent_;
    Document* doc = elem_ ? elem_->document() : nullptr;
    if (!doc || !doc->layoutRoot()) return nullptr;
    for (const auto& entry : doc->topLayer()) {
        if (entry.element != elem_) continue;
        if (!entry.popover || !entry.invoker || !doc->ownsNode(entry.invoker)) return nullptr;
        return adapterOf(doc->layoutRoot(), entry.invoker);
    }
    return nullptr;
}

const htmlayout::css::PositionTryRule* LayoutNodeAdapter::positionTryRule(std::string_view name) const {
    const Element* e = pseudoHost_ ? pseudoHost_ : elem_;
    Document* doc = e ? e->document() : nullptr;
    return doc ? doc->cascade().positionTry(name) : nullptr;
}

bool LayoutNodeAdapter::paintsInTopLayer() const {
    const Document* doc = elem_ ? elem_->document() : nullptr;
    return doc && !doc->topLayer().empty() && doc->isInTopLayer(elem_);
}

void LayoutNodeAdapter::viewportScrollPx(float& x, float& y) const {
    const Document* doc = elem_ ? elem_->document() : nullptr;
    x = doc ? doc->viewportScrollX() : 0.0f;
    y = doc ? doc->viewportScrollY() : 0.0f;
}

} // namespace bro::dom
