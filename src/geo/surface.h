#pragma once

// Points and grids of numbers made into shapes: triangles and Voronoi cells,
// bins, and contours.

#include "geo/features.h"

namespace bro::geo {

/// Delaunay's triangles: three point numbers each, counterclockwise, and the
/// other half of each edge (~0 at the hull). Equal points are left out.
struct Triangles {
    std::vector<uint32_t> corner, twin;
};
Triangles delaunay(std::span<const Pt> pts);

/// A polygon for each point: what of the box is nearer to it than to any other.
/// Geographic points are compared on a plane true at their middle latitude. The
/// polygons have the points' properties; equal points have one, the first's.
Layer voronoi(const Layer& points, Box box);

struct BinOptions {
    double size = 1;   // across a bin's sides: metres, or the plane's units
    bool hex = true;
    std::string value;  // the property to add up, if any
};
/// A polygon for each bin with points in it: `count`, and `sum` and `mean` of the
/// value. Geographic points are binned in equal areas (Equal Earth).
Layer bins(const Layer& points, const BinOptions& options);

/// A grid of numbers, a row after another, whose first and last columns and rows
/// lie on the box's edges, the first row at its top. NaN where there is none.
struct Grid {
    std::span<const double> v;
    uint32_t w = 0, h = 0;
    Box box;
};
/// With `bands`, polygons of what is at or above each level and under the next
/// (`from`, `to`); otherwise the lines of each level (`value`).
Layer contours(const Grid& grid, std::span<const double> levels, bool bands);

}  // namespace bro::geo
