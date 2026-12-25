#pragma once

// The DOM's rules for what may go where (DOM §4.2.3), over any parent, a
// document (Document::documentNode) among them. Node's own mutators check
// only what would break the tree.

#include "dom/node.h"

namespace bro::dom {

class TextNode;

enum class InsertError { None, HierarchyRequest, NotFound };

// Whether `node` may be inserted under `parent` before `child` (null: last),
// or, with `replacing`, in `child`'s place.
InsertError checkInsertion(Node* parent, Node* node, Node* child, bool replacing);

// Out of its parent, or its document's children; the live ranges follow.
void detachNode(Node* n);

// `n`, detached first, under `parent` before `before` (null: last). A
// document is given an element or doctype it has room for: checkInsertion.
void insertUnder(Node* parent, Node* n, Node* before);
/// The same within one tree, as a move and not a removal and an insertion: the
/// focus and the top-layer entries in `n` stay.
void moveUnder(Node* parent, Node* n, Node* before);

// The node after / before `n` under its parent, a document included.
Node* siblingAfter(const Node* n);
Node* siblingBefore(const Node* n);

// Node.normalize(): under `root`, empty text nodes go and adjacent ones
// become one. CDATA sections stay as they are.
void normalizeText(Node* root);
// The text node after `text`, joined onto it. Both have one parent.
void mergeText(TextNode* text, TextNode* next);

} // namespace bro::dom
