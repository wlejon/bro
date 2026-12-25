#pragma once

// Where a caret is on the page and where it goes: by letters, words and
// lines, over the elements the text is in, and into lines with nothing on
// them. For the keys, the mouse and Selection.modify.

#include "engine/edit_tree.h"

#include <optional>

namespace htmlayout::layout { struct TextMetrics; }

namespace bro::engine::edit {

/// A caret, in the document's space before transforms.
struct CaretBox {
    float x = 0, y = 0, height = 0;
    dom::Element* in = nullptr;
    bool ofElement = false;   // placed by its element's frame (dom::computeAbsoluteFrame), there being no text
};

// `root` is the editing host, or the body for text that is only selected.

/// False where nothing is laid out.
bool caretBox(dom::Document* doc, htmlayout::layout::TextMetrics& metrics, dom::Element* root, Place at, CaretBox& out);

/// The place nearest a point of the document, an empty line's among them.
Place placeAt(dom::Document* doc, htmlayout::layout::TextMetrics& metrics, dom::Element* root, float x, float y);

enum class Step { Character, Word, Line, LineEnd, Paragraph, Document };
/// The place one step on, or `at` when there is none. Going line by line,
/// `x` keeps the column the first of the moves started from.
Place moved(dom::Document* doc, htmlayout::layout::TextMetrics& metrics, dom::Element* root, Place at, Step step, bool forward,
            std::optional<float>& x);

/// The word round a place, and the line of the document (paragraph, heading, item) it is in.
struct Stretch {
    Place from, to;
};
Stretch wordAround(dom::Element* root, Place at);
Stretch lineAround(dom::Element* root, Place at);

}  // namespace bro::engine::edit
