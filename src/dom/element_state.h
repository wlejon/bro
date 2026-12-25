#pragma once

// What selectors and container queries ask of an element that is neither in its
// attributes nor in its style: :default, :dir(), :has-slotted, and the
// scroll-state() of a query container.

#include <string>
#include <string_view>

namespace bro::dom {

class Element;

/// :default: a form's first submit button, a checkbox or radio with the
/// checked attribute, an option with the selected one.
bool isDefaultControl(const Element* el);

/// :dir(rtl): by the nearest `dir` attribute, `auto` (and a <bdi> without one)
/// by the first strong character of the text.
bool isRightToLeft(const Element* el);

/// :has-slotted: a <slot> something is assigned to.
bool slotIsFilled(const Element* el);

/// Every value of a scroll-state() feature that holds for `el`, physical and
/// logical, apart by spaces: "stuck" (a sticky box held at an edge),
/// "snapped" (its scroller rests on it), "scrollable" (the ways it can still
/// go) and "scrolled" (the way it last went).
std::string scrollStateOf(const Element* el, std::string_view feature);

}  // namespace bro::dom
