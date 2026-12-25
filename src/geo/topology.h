#pragma once

// The borders a layer's lines and rings share, each kept once as an arc: what
// simplifying without gaps, drawing a border one time and TopoJSON are made of.
// Borders are shared where their vertices are equal.

#include "geo/features.h"

namespace bro::geo {

struct Topology {
    /// An arc that is a whole ring ends with the vertex it begins with.
    std::vector<std::vector<Pt>> arcs;
    /// The arcs of each part in order: `a`, or `~a` for one passed backwards.
    /// None for points.
    std::vector<std::vector<int32_t>> parts;
};

Topology topologyOf(const Layer& layer);

struct SimplifyOptions {
    double tolerance = 0;  // the size of detail to lose: metres, or the plane's units
    double keep = -1;      // the share of vertices to keep, 0 to 1, instead
};
/// Fewer vertices, by the area each one makes (Visvalingam's order). A border two
/// features share stays shared. Rings that collapse go, except that a feature
/// keeps one.
Layer simplify(const Layer& layer, const SimplifyOptions& options);

enum class Borders : uint8_t { All, Inner, Outer };
/// A line for every arc, with the features beside it as `a` and `b` (none: null).
Layer borders(const Layer& layer, Borders which);

}  // namespace bro::geo
