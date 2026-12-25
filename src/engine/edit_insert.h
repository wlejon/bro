#pragma once

// Markup put at a caret. The tree only; see edit_tree.h.

#include "engine/edit_tree.h"

#include <string>

namespace bro::engine::edit {

/// `fragment`'s children as they are: blocks between what stands before the
/// place and what stands after it. Returns where the caret goes.
Place insertNodes(dom::Document* doc, dom::Element* host, Place at, dom::Node* fragment, const std::string& separator);

/// The same as a paste has it: the first line goes on the line of the place,
/// what followed the place on the last line, and in a list the lines are items.
Place pasteNodes(dom::Document* doc, dom::Element* host, Place at, dom::Node* fragment, const std::string& separator);

}  // namespace bro::engine::edit
