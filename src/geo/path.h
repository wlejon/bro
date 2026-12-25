#pragma once

// Features drawn through a projection. Edges are great circles: they are cut at
// the edge of the map (the meridian opposite its centre, or the horizon), with
// polygons closed along it, and bent as the projection bends them.

#include "geo/projection.h"

namespace bro::geo {

/// What comes out, in pixels.
struct Paths {
    enum Kind : uint8_t { Line, Ring, Point };
    std::vector<Pt> pts;
    std::vector<uint32_t> at{0};
    std::vector<uint8_t> kind;

    size_t size() const { return kind.size(); }
    std::span<const Pt> run(size_t i) const { return std::span<const Pt>(pts).subspan(at[i], at[i + 1] - at[i]); }
    void close(Kind k) {
        if (pts.size() == at.back()) return;
        at.push_back(static_cast<uint32_t>(pts.size()));
        kind.push_back(k);
    }
    Box box() const;
    /// The middle of the largest ring's area, else of the longest line, else of
    /// the points; NaN when there is nothing.
    Pt middle() const;
};

struct DrawOptions {
    Box view;             // what is well outside it is cut away; empty: nothing is
    double detail = 0.2;  // pixels: vertices nearer to the last one are left out
};

void draw(const Projection& p, const Layer& l, size_t feature, const DrawOptions& o, Paths& out);
/// The edge of the whole map, as a ring.
void drawSphere(const Projection& p, const DrawOptions& o, Paths& out);
/// Sets the scale and place at which the layers (the sphere when none) fill the
/// box.
void fit(Projection& p, std::span<const Layer* const> layers, const Box& box);

/// Meridians and parallels every so many degrees within a box of longitudes and
/// latitudes, a line each with `axis` ("lon" or "lat") and `value`.
Layer graticule(double lonStep, double latStep, const Box& box);

}  // namespace bro::geo
