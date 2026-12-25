#pragma once

// What build.cpp, build_sweep.cpp and build_fold.cpp share.

#include "cad/build.h"

namespace bro::cad {

/// A corner of an outline's facets, and the piece it begins a facet of.
struct Dot {
    V2 p;
    size_t seg = 0;
};
/// `phase`: the angle of the outline's x from where facets are counted; null for
/// arcs divided evenly.
std::vector<Dot> dotsOf(const Ring& ring, const double* phase);
/// The angle of a direction about an axis, from where facets are counted.
double phaseOf(V3 x, V3 axis);

struct Side {
    Surface s;
    int sense = 1;
};
/// What a piece of an outline makes, moved along z from `from`.
Side straightSide(const Seg& g, const Frame& at, double from, double length);
/// What a piece of an outline given as (distance from the axis, place along it),
/// solid to its left, makes turned about z of the frame.
Side turnedSide(const Seg& g, const Frame& axis, double from, double sweep);
std::string sideTag(const Seg& g);

}  // namespace bro::cad
