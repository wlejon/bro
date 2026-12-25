#pragma once
#include "layout/layout_node_adapter.h"
#include "layout/text_geometry.h"
#include "dom/text_node.h"
#include <vector>

// Bridge between bro::dom::Range / bro::dom::Selection and
// htmlayout::layout::{hitTestText, getCaretRect, getSelectionRects}.
//
// htmlayout's geometry queries operate on LayoutNode*; these helpers resolve
// bro::dom::TextNode ↔ LayoutNodeAdapter* and return coordinates in the
// absolute layout space the renderer uses.

namespace bro::dom { class Document; class Node; }
namespace htmlayout::layout { struct TextMetrics; struct Rect; }

namespace bro::layout {

struct TextHit {
    dom::TextNode* textNode = nullptr;
    int            srcOffset = 0;
};

// (x, y) are document-space coordinates (y already adjusted for scroll) of
// where the point is seen: text is hit through its transforms.
//
// `scope` limits the search to one element's subtree. A hit that misses every
// run still resolves — to the nearest run — and without a scope "nearest" is
// measured across the WHOLE document, so a press in the blank right-hand part
// of a wide editable box lands on whatever unrelated text happens to be
// closest, typically the line below it. Pass the editing host to keep the
// caret inside the element the user actually pressed. Null searches the
// document, which is what a press outside any editable region wants.
TextHit hitTestText(dom::Document* doc, float x, float y,
                    htmlayout::layout::TextMetrics& metrics,
                    dom::Element* scope = nullptr);

// The point of `el`'s content seen at (x, y), in the coordinates the functions
// below give: those of layout, which know of no transforms.
void toLayoutPoint(dom::Document* doc, dom::Element* el, float& x, float& y);

// Caret geometry for (textNode, srcOffset) within document.
// Returns false if the text node has no placed runs.
bool getCaretRect(dom::Document* doc, dom::TextNode* textNode, int srcOffset,
                  htmlayout::layout::TextMetrics& metrics,
                  float& x, float& y, float& height);

// Normalize a boundary (Node, offset) to (TextNode, offset). Element
// boundaries are collapsed to the nearest text descendant.
void toTextBoundary(dom::Node* node, int off, bool preferLeading,
                    dom::TextNode*& outNode, int& outOff);

// Per-line highlight rectangles for a (startNode/off → endNode/off) range.
// Accepts any bro::dom::Node — Element ranges are approximated by walking
// into the first/last descendant text node. Non-text ranges return empty.
// `clipToOverflow`: see htmlayout::layout::getSelectionRects (true for paint,
// false for Range geometry).
std::vector<htmlayout::layout::Rect>
getSelectionRects(dom::Document* doc,
                  dom::Node* startNode, int startOff,
                  dom::Node* endNode,   int endOff,
                  htmlayout::layout::TextMetrics& metrics,
                  bool clipToOverflow = true);

// A rectangle over text, where the block the text is in puts its children.
struct BlockRect {
    dom::Element* block = nullptr;
    float x = 0, y = 0, width = 0, height = 0;
};

// getSelectionRects for painting: each with its block, whole (the block is
// painted under the clips it is in).
std::vector<BlockRect> selectionBlockRects(dom::Document* doc, dom::Node* startNode, int startOff, dom::Node* endNode,
                                           int endOff, htmlayout::layout::TextMetrics& metrics);

// The block `el` is or is in, and where layout puts its children in the space
// of getCaretRect and getSelectionRects. A null block when it is not laid out.
BlockRect blockOrigin(dom::Document* doc, dom::Element* el);

// The border boxes of a `display: inline` element's fragments, one per line
// box it occupies (CSSOM getClientRects), in document space — not projected
// through transforms, not offset by the viewport scroll. Built from the
// element's descendant text: each line's text extent, widened by the
// element's vertical padding + border on every fragment and by its
// inline-start / inline-end padding + border on the first / last one (the
// `box-decoration-break: slice` default). Empty when the element has no laid
// out text, which callers answer with its layout box instead.
std::vector<htmlayout::layout::Rect>
inlineFragmentRects(dom::Document* doc, dom::Element* el,
                    htmlayout::layout::TextMetrics& metrics);

} // namespace bro::layout
