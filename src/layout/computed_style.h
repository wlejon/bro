#pragma once

// The RESOLVED value of a CSS property on an element — what getComputedStyle()
// answers, as distinct from what the cascade stored.
//
// The two are not the same thing, and the difference is most of this file's
// reason to exist. The cascade stores `width: auto`, `margin: 1em`,
// `color: red`, `line-height: 1.4`; a computed-style read has to answer
// `831px`, `16px`, `rgb(255, 0, 0)`, `22.4px` — used values off the layout box,
// absolutised lengths, serialised colours, line-height resolved through the
// real font metrics. Every one of those needs something the style map alone
// does not have.
//
// The resolution lives beside the layout it reads from so all consumers have
// a single consistent computed style representation.

#include "dom/element.h"

#include <functional>
#include <string>
#include <vector>

namespace bro::layout {

class ShapedTextMetrics;

// `prop` is the CSS spelling ("background-color", not "backgroundColor").
// `metrics` may be null: only line-height resolution consults it, and it falls
// back to the metric-free approximation when there is none — which is what a
// caller with no engine (a test, a layout-thread read) gets.
//
// The caller owes a layout flush first for anything geometric: this reads
// el->layoutBox() as it finds it and does not itself force a pass, because the
// binding layers already have the document handy and the engine's flush is
// theirs to schedule (Engine::flushLayoutForRead).
std::string computedProperty(dom::Element* el, const std::string& prop,
                             ShapedTextMetrics* metrics,
                             const char* pseudo = nullptr);

// Every longhand a computed style has, in the order it lists them.
const std::vector<std::string>& computedLonghands();

// A shorthand's resolved value, serialized from its longhands as Chromium does
// (computed_shorthand.cpp); false when `prop` is not one it serializes.
bool computedShorthand(dom::Element* el, const std::string& prop, ShapedTextMetrics* metrics, std::string& out,
                       const char* pseudo = nullptr);

// computed_transforms.cpp. The resolved value of transform, translate, rotate,
// scale, perspective and the two origins, from the one in the style; false for
// any other property, and where the style's value stands as it is.
bool computedTransform(const dom::Element* el, const std::string& prop, const std::string& value,
                       const htmlayout::css::ComputedStyle& style, const htmlayout::layout::LayoutBox& box,
                       const char* pseudo, std::string& out);

// computed_grid.cpp. A grid-* longhand's resolved value from its declared one
// and the box; and grid, grid-template, grid-area, grid-row and grid-column
// from their longhands, false for any other property.
std::string computedGridValue(const std::string& prop, const std::string& value, float fontSize,
                              const htmlayout::layout::LayoutBox& box);
bool computedGridShorthand(const std::string& prop, const std::function<std::string(const std::string&)>& get,
                           std::string& out);

}  // namespace bro::layout
