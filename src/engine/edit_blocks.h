#pragma once

// Paragraphs, headings, quotes and lists: what Enter, Backspace at the front
// of a line and the block commands do to them. The tree only; see edit_tree.h.

#include "engine/edit_tree.h"

#include <string>
#include <vector>

namespace bro::engine::edit {

/// A place kept by the text or element it is at, through changes round it.
class Mark {
public:
    explicit Mark(Place at);
    Place place() const;

private:
    dom::Node* leaf_ = nullptr;
    int offset_ = 0;
    enum { Text, Before, After, Inside } how_ = Inside;
};

/// A new line below the place, with what followed it. Returns where the caret goes.
Place newParagraph(dom::Document* doc, dom::Element* host, Place at, const std::string& separator);

/// Backspace at the front of a line, Delete at the end of one: the lines
/// become one, an item leaves its list, a rule goes. False when the place is
/// at no such edge; `at` is where the caret goes.
bool deleteAcross(dom::Document* doc, dom::Element* host, Place& at, bool backward, const std::string& separator);

/// After the content between two lines went: the second's rest joins the first.
Place closeGap(dom::Document* doc, dom::Element* host, dom::Element* first, dom::Element* second, Place at);

using Lines = std::vector<dom::Element*>;
/// "ul" or "ol": the lines become items of such a list, or plain ones when they all are.
void toggleList(dom::Document* doc, dom::Element* host, const Lines& lines, const std::string& kind,
                const std::string& separator);
void setBlock(dom::Document* doc, const Lines& lines, const std::string& tag);
void setAlign(const Lines& lines, const std::string& align);
void indent(dom::Document* doc, const Lines& lines);
void outdent(dom::Document* doc, dom::Element* host, const Lines& lines, const std::string& separator);

/// The kind of list the lines are all in: "ul", "ol" or none.
std::string listOf(const Lines& lines, dom::Element* host);

}  // namespace bro::engine::edit
