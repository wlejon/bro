#pragma once
// The four sides of a box's border, each of a width, a style and a colour of
// its own, meeting along the lines from the outer corners to the inner ones.

#include "render/renderer.h"

#include <css/cascade.h>

#include <string>

namespace bro::layout {

struct BorderSide {
    float width = 0;          // 0: not there
    std::string style;        // solid, double, groove, ridge, inset or outset
    bromath::Color color{};
};

/// `side[i]` in the shades its style draws it in: light and dark as browsers
/// make them of its colour.
struct BorderShades { bromath::Color light, dark; };
BorderShades borderShades(const bromath::Color& color);

/// Paint the sides (top, right, bottom, left) of the border box (x, y, w, h),
/// its corners rounded by `radii` in the shapes `css` gives them.
void paintBorderSides(render::Renderer& renderer, const htmlayout::css::ComputedStyle& css,
                      float x, float y, float w, float h, const render::Radii& radii, const BorderSide (&side)[4]);

}  // namespace bro::layout
