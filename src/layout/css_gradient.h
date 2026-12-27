#pragma once

// CSS gradients (Images 4 §3): linear-, radial- and conic-gradient() and their
// repeating forms, with colour hints, double positions, and interpolation in
// any colour space (`in oklch longer hue`).

#include "render/renderer.h"

#include <string>
#include <vector>

namespace bro::layout {

class CssGradient {
public:
    /// False when `value` is not a gradient, or not a valid one.
    static bool parse(const std::string& value, CssGradient& out);

    /// Fill the box (x, y, w, h) with it, the box being the gradient's own.
    /// Lengths resolve against the PaintFont in scope.
    void fill(render::Renderer& renderer, float x, float y, float w, float h) const;

    /// Every colour of it is opaque, so what is under the box is not seen.
    bool opaque() const;

private:
    enum class Kind { Linear, Radial, Conic };
    struct Item {
        std::string color;                  // empty: a hint
        std::vector<std::string> positions;  // up to two; a hint has one
    };

    Kind kind_ = Kind::Linear;
    bool repeating_ = false;
    float angle_ = 180;                  // linear's direction or conic's start, in degrees
    std::string corner_;                 // "top right": the angle depends on the box
    std::vector<std::string> at_;        // the centre's words; empty: the middle
    bool circle_ = false;
    std::string extent_ = "farthest-corner";
    std::vector<std::string> radii_;     // explicit ones; empty: `extent_`
    std::string space_;                  // "in oklch longer hue", or empty for sRGB
    std::vector<Item> items_;

    bool takePrefix(const std::vector<std::string>& words);
    void radialSize(float cx, float cy, float w, float h, float& rx, float& ry) const;
    std::vector<render::ColorStop> stops(float length) const;
};

/// The point the words of a CSS <position> name in a box: one to four of them,
/// `right 10px bottom 20%` included. `free` is what percentages are of: the box
/// itself, or the box less the size of what is placed.
render::PointF cssPosition(const std::vector<std::string>& words, float freeW, float freeH);

/// An angle in degrees; false when `word` is not one.
bool cssAngle(const std::string& word, float& degrees);

}  // namespace bro::layout
