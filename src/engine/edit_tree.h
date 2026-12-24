#pragma once

// The tree under a contenteditable host as an editor sees it: blocks (the
// paragraphs, headings and list items) holding lines of text and inline
// elements. Everything here changes the tree only; events, the selection and
// undo are the callers' (input_editable.cpp, edit_commands.cpp).

#include "dom/document.h"
#include "dom/element.h"
#include "dom/node.h"
#include "dom/text_node.h"

#include <string>
#include <vector>

namespace bro::engine::edit {

/// A place in the tree, as Range and Selection have it: a byte offset in a
/// text, a child index in an element.
struct Place {
    dom::Node* node = nullptr;
    int offset = 0;
};

dom::Element* asElement(dom::Node* n);
dom::TextNode* asText(dom::Node* n);
bool isTag(const dom::Node* n, std::initializer_list<const char*> tags);

/// A block by its tag: P, DIV, H1, LI, UL, TD ...
bool isBlock(const dom::Node* n);
bool isList(const dom::Node* n);
/// A block that holds others as its parts and is no line itself: lists, tables, their rows.
bool isFrame(const dom::Node* n);

int indexOf(const dom::Node* n);
Place before(dom::Node* n);
Place after(dom::Node* n);
/// The nearest block round `n` inside `host`; null for a line lying in the host itself.
dom::Element* blockOf(dom::Node* n, dom::Element* host);
/// `blockOf`, or the host.
dom::Element* holderOf(dom::Node* n, dom::Element* host);

/// Whether `n` holds anything to see or to put a caret by: text, a break, a picture.
bool hasContent(const dom::Node* n);
/// Whether the block's content between the place and its start (or end) is
/// empty. A list under an item is no part of the item's own line.
bool atStart(dom::Element* holder, Place at);
bool atEnd(dom::Element* holder, Place at);

/// A `<br>` where a block has nothing in it, to give it a line; and the one
/// that does so, null when the block has anything else.
void keepOpen(dom::Document* doc, dom::Element* block);
dom::Node* fillerOf(dom::Element* block);
/// The leaf with content next to the place, before or after it.
dom::Node* leafBeside(dom::Element* host, Place at, bool backward);
/// The last break of a line that has nothing else after the place or on its row: typing there replaces it.
dom::Node* fillerAt(dom::Element* host, Place at);
/// The place for a caret at the front of `n`, and at its end.
Place frontOf(dom::Node* n);
Place backOf(dom::Node* n);
/// A place between blocks, after the last item of a list say, is in no line: the nearest place that is.
Place inLine(Place at);

/// Puts `el` where `n` is, and `n` in it. unwrap puts el's children in its place.
void moveChildren(dom::Node* from, dom::Element* to);
void unwrap(dom::Element* el);
/// The same element under another tag, attributes and children kept.
dom::Element* rename(dom::Document* doc, dom::Element* el, const std::string& tag);
/// Cuts `top` (an ancestor of the place's node, or it) in two at the place.
/// Returns the second part, put after the first: a copy of the elements cut
/// through, less their ids. Either part may be empty.
dom::Element* splitAt(dom::Element* top, Place at);

/// Joins texts that lie side by side and drops empty ones under `root`,
/// keeping `marks` on the characters they are at.
void tidy(dom::Node* root, std::vector<Place*> marks);

/// The next block's content goes to the end of `first`; what `second` leaves
/// empty goes too, up to the host.
Place join(dom::Document* doc, dom::Element* host, dom::Element* first, dom::Element* second);

/// The lines from one place to the other: blocks that hold no block, a line
/// lying among blocks put in a new `<separator>` first, or left out when `doc` is null.
std::vector<dom::Element*> linesOf(dom::Document* doc, dom::Element* host, Place from, Place to,
                                   const std::string& separator);
/// The texts, breaks and pictures from one place to the other; with `cut`, texts are cut at the ends.
std::vector<dom::Node*> leavesOf(dom::Element* host, Place& from, Place& to, bool cut);

}  // namespace bro::engine::edit
