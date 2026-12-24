#pragma once
// What Tab and the arrow keys move focus through.

#include <vector>

namespace bro::dom { class Document; class Element; }

namespace bro::engine {

/// The document's tab stops in order: positive tabindex first, then document
/// order. Only what is shown, enabled and not inert; one radio of each group.
std::vector<dom::Element*> tabStops(dom::Document& document);

/// The stop Tab (or Shift+Tab) goes to from `from`, which need not be one itself.
dom::Element* nextTabStop(dom::Document& document, dom::Element* from, bool reverse);

/// The radio an arrow key picks from `radio`: the next (or last) enabled one of its group, round the ends. Null for none.
dom::Element* neighbourRadio(dom::Element* radio, bool forward);

}  // namespace bro::engine
