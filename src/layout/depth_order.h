#pragma once
// The order the planes of a 3D rendering context are painted in (CSS
// Transforms 2 §4): the farthest first, by where each plane is of the others,
// not by one depth a plane. Planes that pass through one another are cut where
// they meet.

#include "css/transform.h"
#include "render/renderer.h"

#include <cstddef>
#include <vector>

namespace bro::layout {

// A rectangle of the z = 0 plane of `at`, which takes it to where it is seen
// (larger z nearer).
struct DepthPlane {
    htmlayout::css::Matrix3D at;
    float x = 0, y = 0, w = 0, h = 0;
};

// All of a plane, or what is left of it inside `clip`, a convex polygon in the
// plane's own coordinates reaching past its rectangle.
struct DepthPiece {
    size_t plane = 0;
    std::vector<render::PointF> clip;
};

// `planes` in paint order, which those in one plane keep. One that shows
// nothing (scaled to a line, wholly behind the eye) has no piece.
std::vector<DepthPiece> orderByDepth(const std::vector<DepthPlane>& planes);

}  // namespace bro::layout
