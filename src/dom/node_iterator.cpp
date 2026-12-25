#include "dom/node_iterator.h"

#include "dom/document_type.h"
#include "dom/insertion.h"
#include "dom/node.h"

#include <unordered_set>

namespace bro::dom {

namespace {

std::unordered_set<IteratorPosition*>& positions() {
    static thread_local std::unordered_set<IteratorPosition*> live;
    return live;
}

bool containsNode(const Node* ancestor, const Node* n) {
    for (; n; n = treeParent(n))
        if (n == ancestor) return true;
    return false;
}

Node* deepestLast(Node* n) {
    while (!n->childNodes().empty()) n = n->childNodes().back();
    return n;
}

} // namespace

Node* followingUnder(Node* node, const Node* root, bool skipChildren) {
    if (!skipChildren && !node->childNodes().empty()) return node->childNodes().front();
    for (Node* n = node; n && n != root; n = treeParent(n))
        if (Node* next = siblingAfter(n)) return next;
    return nullptr;
}

Node* precedingUnder(Node* node, const Node* root) {
    if (node == root) return nullptr;
    if (Node* prev = siblingBefore(node)) return deepestLast(prev);
    return treeParent(node);
}

bool shownBy(uint32_t whatToShow, const Node* node) {
    return (whatToShow >> (node->domType() - 1)) & 1u;
}

IteratorPosition::IteratorPosition(Node* root) : root_(root), node_(root) { positions().insert(this); }
IteratorPosition::~IteratorPosition() { positions().erase(this); }

Node* IteratorPosition::step(bool forward, uint32_t whatToShow) {
    Node* node = node_;
    bool before = before_;
    while (node) {
        if (before == forward) before = !forward;
        else node = forward ? followingUnder(node, root_) : precedingUnder(node, root_);
        if (node && shownBy(whatToShow, node)) {
            node_ = node;
            before_ = before;
            return node;
        }
    }
    return nullptr;
}

void IteratorPosition::onNodeRemoving(Node* removed) {
    if (positions().empty()) return;
    for (IteratorPosition* p : positions()) {
        if (!p->node_ || !containsNode(removed, p->node_) || containsNode(removed, p->root_)) continue;
        if (p->before_) {
            if (Node* next = followingUnder(removed, p->root_, /*skipChildren=*/true)) {
                p->node_ = next;
                continue;
            }
            p->before_ = false;
        }
        p->node_ = precedingUnder(removed, p->root_);
    }
}

void IteratorPosition::onNodeFreed(const Node* node) {
    if (positions().empty()) return;
    for (IteratorPosition* p : positions())
        if (p->root_ == node || p->node_ == node) p->root_ = p->node_ = nullptr;
}

void IteratorPosition::onDocumentGone(const Document* doc) {
    if (positions().empty()) return;
    for (IteratorPosition* p : positions())
        if (p->root_ && p->root_->document() == doc) p->root_ = p->node_ = nullptr;
}

} // namespace bro::dom
