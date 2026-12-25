#pragma once

// Image maps: the <area> of an <img usemap>'s <map> that takes the pointer.

#include <string_view>
#include <vector>

namespace bro::dom { class Element; }

namespace bro::layout {

// An area's coords, by HTML's rules for a list of floating-point numbers.
std::vector<double> parseAreaCoords(std::string_view text);

// The <area> at a point of `img`'s content box (CSS px from its top left
// corner); null without a map, or where none of the areas reaches.
dom::Element* imageMapArea(const dom::Element* img, double x, double y, double width, double height);

}  // namespace bro::layout
