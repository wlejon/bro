#pragma once

// The `class` an SVG animation gives an element, which the cascade matches by
// in place of the attribute's (dom/svg_animation.h). Script's own queries go by
// the attribute.

#include <atomic>
#include <string>

namespace bro::dom {

class Element;

/// How many elements, of all documents, have an animated class now: none, for
/// nearly every page, and then there is nothing to look up.
inline std::atomic<int> animatedClassCount{0};

/// Its animated class, or null.
const std::string* animatedClassOf(const Element* el);

}  // namespace bro::dom
