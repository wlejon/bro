#pragma once

// Tree order under a root, and a NodeIterator's place in it (DOM §6.1).

#include <cstdint>

namespace bro::dom {

class Document;
class Node;

// The next node in tree order under `root` (`node`'s subtree passed over with
// `skipChildren`), or the one before; null past either end.
Node* followingUnder(Node* node, const Node* root, bool skipChildren = false);
Node* precedingUnder(Node* node, const Node* root);

// Whether a `whatToShow` mask lets `node` through.
bool shownBy(uint32_t whatToShow, const Node* node);

// Beside `node`, before or after it. It stays in the tree as nodes go: a
// removal moves it to what is left. Null once the root is freed. Used on the
// thread of its document.
class IteratorPosition {
public:
    explicit IteratorPosition(Node* root);
    ~IteratorPosition();
    IteratorPosition(const IteratorPosition&) = delete;
    IteratorPosition& operator=(const IteratorPosition&) = delete;

    Node* node() const { return node_; }
    bool before() const { return before_; }
    void moveTo(const IteratorPosition& other) { node_ = other.node_; before_ = other.before_; }

    // Past the next node (or, going back, the previous) that `whatToShow`
    // lets through: that node, or null with the place as it was.
    Node* step(bool forward, uint32_t whatToShow);

    // `removed` is about to leave its parent.
    static void onNodeRemoving(Node* removed);
    static void onNodeFreed(const Node* node);
    static void onDocumentGone(const Document* doc);

private:
    Node* root_;
    Node* node_;
    bool before_ = true;
};

} // namespace bro::dom
