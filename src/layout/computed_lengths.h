#pragma once

// The lengths of a resolved value: absolute ones, the four insets, and the
// automatic minimum sizes (CSSOM 1, "resolved values").

#include "dom/element.h"

#include <string>
#include <string_view>

namespace bro::layout {

// `value` with every length in px ("calc(100% - 1rem)" -> "calc(100% - 16px)");
// a math function with no percentage in it becomes the length it comes to.
std::string absoluteLengths(const std::string& value, float fontSize);

// Whether the element, or its pseudo-element, generates a box.
bool generatesBox(const dom::Element* el, const char* pseudo);

// top, right, bottom or left: the used one of a positioned box, else the
// computed value.
std::string computedInset(const dom::Element* el, std::string_view side, const std::string& value,
                          const htmlayout::css::ComputedStyle& style, const htmlayout::layout::LayoutBox& box,
                          const char* pseudo, float fontSize);

// min-width or min-height at auto: 0px but for a flex or grid item and a box
// with an aspect-ratio.
std::string computedAutoMinimum(const dom::Element* el, const htmlayout::css::ComputedStyle& style,
                                const char* pseudo);

// The physical longhand a flow-relative one is on this element, empty for a
// property that is not flow-relative.
std::string physicalLonghand(std::string_view prop, const htmlayout::css::ComputedStyle& style);

// One of SVG's properties (computed_svg.cpp), or `transform` where an SVG
// element's attribute gives it. False when `value` stands as it is.
bool computedSvgValue(const dom::Element* el, const std::string& prop, const std::string& value,
                      const htmlayout::css::ComputedStyle& style, const char* pseudo, std::string& out);

}  // namespace bro::layout
