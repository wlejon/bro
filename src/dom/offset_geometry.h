#pragma once
#include "dom/element_geometry.h"

namespace bro::dom {

class Element;

/// Where `el`'s border box is from the padding edge of `ancestor` (one of its
/// layoutParent() chain), as offsetLeft and offsetTop tell it: where layout and
/// a sticky clamp put it, with no transform and no scroll offset in it.
/// `start`, when given, stands for el's border-box corner: an inline box's
/// first fragment, in computeAbsoluteFrame's coordinates.
AbsolutePoint offsetWithin(const Element* el, const Element* ancestor, const AbsolutePoint* start = nullptr);

}  // namespace bro::dom
