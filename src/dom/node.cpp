#include "dom/node.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/shadow_root.h"

#include <algorithm>

namespace bro::dom {

// Walk up from any node to its owning Document (via node or ancestor).
static Document* findDocument(Node* node) {
    for (Node* n = node; n; n = n->parentNode()) {
        if (n->document()) return n->document();
    }
    return nullptr;
}

// A child list changed under `parent` — tell layout.
//
// This lives in the DOM layer on purpose. Layout invalidation is a consequence
// of the tree changing shape, not of *who* changed it, and leaving it to every
// caller made the raw mutators a trap: a node appended through them never got a
// layout adapter and silently never rendered, and any caller that forgot to
// compensate — the JS host, engine C++ such as the editing caret's text node,
// any host calling Node::appendChild from C++ — hit it with no clue why.
//
// What deliberately stays OUT of here, because it is realm-scoped rather than
// tree-scoped and needs a JSContext the DOM layer does not have:
//   - custom-element connectedCallback (runs script)
//   - MutationObserver DELIVERY (per-realm observer lists, JS callbacks)
// Those remain in the JS bindings. What the tree does now report is the plain
// NOTICE that a mutation happened — Document::notifyMutation, fired below —
// because what changed is a property of the tree and not of who changed it;
// document.h has the argument.
//
// Attributed to the parent element where there is one: Element::
// markStructureDirty rebuilds that node's children and keeps every other
// subtree's cached geometry, where the document-wide form throws the whole
// layout tree away (~150ms on a few-thousand-element document). Idempotent —
// it sets flags — so a caller that also marks explicitly costs nothing.
//
// `child` is what came (`added`) or went.
static void notifyChildListChanged(Node* parent, Node* child, bool added) {
    if (!parent) return;
    if (Document* doc = parent->document()) doc->noteValidityChange();
    if (parent->nodeType() == NodeType::Element) {
        auto* el = static_cast<Element*>(parent);
        el->markStructureDirty();
        if (el->tagName() == "STYLE" && el->document()) el->document()->forgetSheetEdit(el);
        // A SHADOW HOST's child list is its shadow tree's slot input: the
        // light-DOM children are what `distributeSlots` hands to the <slot>
        // elements, so adding or removing one leaves the assignment cache
        // stale. A component that appends into itself after attaching its
        // shadow root — the ordinary build order — otherwise sees the new
        // child rendered nowhere and `assignedSlot` answer null forever.
        if (ShadowRoot* sr = el->shadowRoot()) sr->lightChildChanged(child, added);
        // And a <slot> may have come or gone anywhere inside a shadow tree.
        if (ShadowRoot* sr = el->containingShadowRoot()) sr->shadowChildChanged(el, child);
        return;
    }
    // A ShadowRoot's child list is a SCOPE as well as a tree. Two things have
    // to happen that no other parent owes: the slot assignment cache is stale
    // (a <slot> may have appeared, moved or left), and a <style> that just
    // arrived carries rules nothing has put in the cascade yet. Both used to
    // live in the JS binding's own appendChild/insertBefore/removeChild, so a
    // shadow tree built any other way — bronze-compiled code calling
    // Node::appendChild, ShadowRoot::setInnerHTML, engine C++ — got neither,
    // and shadow CSS simply never reached the cascade.
    if (auto* sr = dynamic_cast<ShadowRoot*>(parent)) {
        sr->shadowChildChanged(sr, child);
        Document* doc = sr->document();
        if (!doc && sr->host()) doc = sr->host()->document();
        sr->registerStyleElements(doc);
        if (sr->host()) {
            sr->host()->markDirty();
            sr->host()->markStructureDirty();
        }
        if (doc) doc->markStructureDirty();
        return;
    }
    // Nothing in a plain fragment is laid out.
    if (parent->nodeType() == NodeType::DocumentFragment) return;
    if (auto* doc = findDocument(parent)) {
        doc->markStructureDirty();
    }
}

// A childList notice, if anyone is listening. `added` and `removed` are what
// this one mutation did; the siblings are read from the tree as it stands,
// which is why the removal path calls this BEFORE it detaches.
static void notifyChildListMutation(Node* parent, Node* added, Node* removed,
                                    Node* prev, Node* next) {
    Document* doc = findDocument(parent);
    if (!doc || !doc->hasMutationObservers()) return;
    Document::MutationNotice notice;
    notice.kind = Document::MutationNotice::Kind::ChildList;
    notice.target = parent;
    notice.added = added;
    notice.removed = removed;
    notice.previousSibling = prev;
    notice.nextSibling = next;
    doc->notifyMutation(notice);
}

// DOM "pre-insert" step 2: a node entering a tree that belongs to a different
// document is adopted into it first.
//
// This is not a notice and could not be one — it is an ACTION that has to
// happen before the tree changes, which is why it sat in the JS bindings under
// the heading of things that "genuinely need a JS realm". It never needed one.
// A document pointer comparison and a call to Document::adoptNode name no
// context and no realm; what actually kept it up there was that the JS
// bindings were the only inserter anyone had written.
//
// They are not any more. A bronze-compiled program appends through
// Node::appendChild directly, and without this its DOMParser nodes stayed
// owned by the parser document while living in the live tree — rendering
// correctly right up until that document was destroyed and took them with it.
// Leaving the step with the callers means every future inserter has to know to
// perform it, and the failure when it doesn't is a use-after-free that looks
// like a rendering bug.
//
// Cost when it does not apply is one pointer comparison, which is what a node
// created by the document it is being appended to always is.
static void adoptIntoParentDocument(Node* parent, Node* node) {
    if (!parent || !node) return;
    // The parent's own document first, and the walk only as a fallback: a
    // DocumentFragment and a TextNode are both legal parents here and neither
    // is an Element, which is all findDocument knows how to read.
    Document* target = parent->document();
    if (!target) target = findDocument(parent);
    // No document to adopt INTO — an offscreen subtree being assembled before
    // it is attached. Insertion into a real tree adopts the whole thing later.
    if (!target || node->document() == target) return;
    // adoptNode detaches from the current parent, which is the same thing the
    // caller below is about to do; doing it here just means it happens once.
    target->adoptNode(node);
}

static bool isAncestorOrSelf(const Node* candidateAncestor, const Node* node) {
    for (const Node* p = node; p; p = p->parentNode()) {
        if (p == candidateAncestor) return true;
    }
    return false;
}

void Node::appendChild(Node* child) {
    if (!child || isAncestorOrSelf(child, this)) return;
    adoptIntoParentDocument(this, child);
    if (child->parent_) {
        child->parent_->removeChild(child);
    }
    Node* prev = children_.empty() ? nullptr : children_.back();
    child->parent_ = this;
    child->templateCopy_ = false;
    children_.edit().push_back(child);
    // Live ranges: boundary points past the insertion index shift (DOM "insert").
    if (auto* doc = findDocument(this))
        doc->notifyChildInserted(this, static_cast<int>(children_.size()) - 1);
    notifyChildListChanged(this, child, true);
    notifyChildListMutation(this, child, nullptr, prev, nullptr);
}

void Node::removeChild(Node* child) {
    if (!child) return;
    auto it = std::find(children_.begin(), children_.end(), child);
    if (it != children_.end()) {
        // Notify live ranges BEFORE detaching so they can still see the
        // child's former parent/index.
        if (auto* doc = findDocument(this)) {
            doc->notifyNodeRemoved(child);
        }
        // Same reason, one step further: the record names the siblings the
        // node HAD, and a moment from now it has none.
        Node* prev = it == children_.begin() ? nullptr : *(it - 1);
        Node* next = (it + 1) == children_.end() ? nullptr : *(it + 1);
        notifyChildListMutation(this, nullptr, child, prev, next);
        (*it)->setParent(nullptr);
        children_.edit().erase(it);
        notifyChildListChanged(this, child, false);
    }
}

void Node::releaseChildren() {
    for (auto* child : children_) child->setParent(nullptr);
    children_.edit().clear();
}

void Node::insertBefore(Node* newChild, Node* refChild) {
    if (!newChild) return;
    if (!refChild) {
        appendChild(newChild);  // invalidates, adopts, and fires its own notice
        return;
    }
    if (newChild == refChild || isAncestorOrSelf(newChild, this)) return;
    if (std::find(children_.begin(), children_.end(), refChild) == children_.end()) return;
    adoptIntoParentDocument(this, newChild);
    if (newChild->parent_) {
        newChild->parent_->removeChild(newChild);
    }
    auto it = std::find(children_.begin(), children_.end(), refChild);
    if (it != children_.end()) {
        Node* prev = it == children_.begin() ? nullptr : *(it - 1);
        newChild->parent_ = this;
        newChild->templateCopy_ = false;
        const int index = static_cast<int>(it - children_.begin());
        children_.edit().insert(it, newChild);
        if (auto* doc = findDocument(this)) doc->notifyChildInserted(this, index);
        notifyChildListChanged(this, newChild, true);
        notifyChildListMutation(this, newChild, nullptr, prev, refChild);
    }
}

Element* Node::parentElement() const {
    if (parent_ && parent_->nodeType() == NodeType::Element) {
        return static_cast<Element*>(parent_);
    }
    return nullptr;
}

}  // namespace bro::dom
