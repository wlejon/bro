#pragma once

// Polygons combined. Coordinates are put on a grid of 2^30 steps across the
// input, where every test is exact, and edges are cut wherever they meet (snap
// rounding), so touching, overlapping and self-crossing input is as good as any
// other. Vertices of the input come out as they went in; new ones are where
// edges cross, to a grid step. Edges are straight in the layer's coordinates.

#include "geo/features.h"

namespace bro::geo {

using Rings = std::vector<std::vector<Pt>>;

enum class Op : uint8_t { Union, Intersection, Difference };
enum class Fill : uint8_t { NonZero, Positive };
/// Simple rings: counterclockwise outlines and clockwise holes.
Rings combine(const Rings& a, const Rings& b, Op op, Fill fill = Fill::NonZero);

/// A feature's rings, outlines counterclockwise and holes clockwise.
Rings ringsOf(const Layer& l, size_t f);

/// What of the layer is within `mask`'s polygons, or without them. Features that
/// have nothing left go.
Layer clip(const Layer& l, const Layer& mask, bool outside);
/// A feature for each overlap of one of `a` with a polygon of `b`, with the
/// properties of both; `b`'s have `prefix` before their names.
Layer intersect(const Layer& a, const Layer& b, const std::string& prefix);
/// One feature for each value of the property, or for all with "". Has the
/// property and `count`.
Layer dissolve(const Layer& l, const std::string& column);
/// Polygons without crossings, overlaps or spikes.
Layer repair(const Layer& l);
/// Everything within `distance`: metres for a geographic layer, else the plane's
/// units. Negative: polygons shrunk. `quarter` is the steps in a quarter circle.
Layer buffer(const Layer& l, double distance, int quarter);

}  // namespace bro::geo
