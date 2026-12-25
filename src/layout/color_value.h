#pragma once

#include <string>

namespace bro::dom {
class Element;
}

namespace bro::layout {

/// The value an <input type=color> holds for `value`, which is any CSS colour
/// (black when it is none): "#rrggbb", or "color(srgb r g b / a)" with the
/// `alpha` attribute, or "color(display-p3 r g b / a)" with
/// `colorspace=display-p3`, which keeps colours outside sRGB.
std::string sanitizedColorValue(const dom::Element* el, const std::string& value);

}  // namespace bro::layout
