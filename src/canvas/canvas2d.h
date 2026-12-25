#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bro::render { struct CssFilterParams; }
namespace bro::gfx { struct Color; }

namespace bro::canvas {

// Parse a Canvas 2D `filter` value: "none" (an empty list) or a CSS
// <filter-value-list> of blur(), brightness(), contrast(), drop-shadow(),
// grayscale(), hue-rotate(), invert(), opacity(), saturate() and sepia().
// Returns false — and leaves `out` unspecified — for anything that does not
// parse, including negative amounts, so the caller can keep its previous filter
// as the spec asks. A url() is an SVG <filter>, put in `refs`; without `refs`
// it does not parse either.
//
// A drop-shadow() that names no colour, or names `currentcolor`, takes
// `currentColor`: the canvas element's `color` when the filter is set, black
// for a canvas with no element (OffscreenCanvas) or none rendered.
//
// Relative lengths in blur() / drop-shadow() resolve against `lengths`: em
// (and ch/ex as half an em) against the context's font size, rem against
// the root's, the viewport units against the viewport (0 = unknown, which
// makes them invalid).
struct FilterColor { uint8_t r = 0, g = 0, b = 0, a = 255; };
struct FilterLengthContext {
    float fontSize = 10.0f;
    float rootFontSize = 16.0f;
    float viewportW = 0.0f;
    float viewportH = 0.0f;
};
struct FilterReference {
    size_t at;        // the functions of the list that come before it
    std::string id;   // empty: not one of this document's
};
bool parseCanvasFilter(const std::string& str, std::vector<render::CssFilterParams>& out,
                       FilterColor currentColor = {}, const FilterLengthContext& lengths = {},
                       std::vector<FilterReference>* refs = nullptr);

// Parse CSS color: "#rgb", "#rrggbb", "#rrggbbaa", "rgb(r,g,b)", "rgba(r,g,b,a)",
// "hsl(h,s%,l%)", "hsla(h,s%,l%,a)", named colors
bool parseCSSColor(const std::string& str, uint8_t& r, uint8_t& g, uint8_t& b, uint8_t& a);
// The same, not rounded to bytes nor brought into sRGB: for a canvas whose
// format holds more than that.
bool parseCSSColorUnclipped(const std::string& str, gfx::Color& out);

// Parse CSS font: "16px Arial", "bold 20px monospace"
struct ParsedFont { std::string family; float size; int weight; bool italic; };
ParsedFont parseCSSFont(const std::string& font);

} // namespace bro::canvas
