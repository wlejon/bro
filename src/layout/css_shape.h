#pragma once

// Outlines CSS gives a box: the basic shapes of clip-path (Shapes 1 and 2:
// circle, ellipse, inset, rect, xywh, polygon, path, shape) and the corners
// corner-shape makes of its radii (Borders 4). Both come as SVG path data.

#include "render/renderer.h"

#include <css/cascade.h>

#include <string>

namespace bro::layout {

struct CssShape {
    std::string path;  // SVG path data, the reference box's corner at 0, 0
    render::PathFillRule rule = render::PathFillRule::NonZero;
};

/// The basic shape a `clip-path` value names in a box of w x h. False for
/// `none`, a url(), and a value that is not a shape. A box keyword beside the
/// shape is passed over; one alone is the box itself.
bool parseCssShape(const std::string& value, float w, float h, float fontSize, CssShape& out);

/// Intersect the clip with `shape`, its box at (x, y). Between the caller's
/// save() and restore().
void clipToShape(render::Renderer& renderer, const CssShape& shape, float x, float y);

/// Whether some corner has a corner-shape other than `round` and a radius for
/// it to show on.
bool hasCornerShape(const htmlayout::css::ComputedStyle& style, const render::Radii& radii);

/// The outline of the box (x, y, w, h) with its corners so shaped.
std::string cornerShapePath(const htmlayout::css::ComputedStyle& style, float x, float y, float w, float h,
                            const render::Radii& radii);

}  // namespace bro::layout
