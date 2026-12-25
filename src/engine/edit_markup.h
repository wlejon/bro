#pragma once

// Rich text as it leaves a page and comes into one: the markup of a selection,
// for the clipboard and for a drag, and markup from there made safe to put
// into an editing host.

#include <string>

namespace bro::dom {
class Range;
}

namespace bro::engine::edit {

/// The markup of what the range holds, with the elements it stands in that say
/// how it looks or what it is part of: bold, a link, a list, a table, the
/// heading it is all of. No scripts. With `absolute`, links and pictures have
/// full addresses, for a reader that is another page.
std::string markupOf(const dom::Range& range, bool absolute);

/// Markup from outside with only what a text is made of: its elements, the
/// attributes that say how they look, their class, id and data-*. What runs,
/// loads a page or takes input goes, with its content; an unknown element
/// leaves its content behind. Empty when nothing is left.
std::string safeMarkup(const std::string& html);

}  // namespace bro::engine::edit
