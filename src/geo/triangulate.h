#pragma once

// Triangles between given edges: every edge stays an edge (or a line of them), and
// otherwise no triangle's circle holds a point that is in sight of it. With an
// angle, a size or an area asked for, points are added until every triangle meets
// it (Ruppert's refinement). Decided by the exact tests of predicates.h, so that
// points on one line, on one circle or on top of each other do no harm.

#include "geo/features.h"

#include <functional>

namespace bro::geo {

struct MeshEdge {
    uint32_t a = 0, b = 0;
    int32_t marker = 0;
};
/// What the edges enclose about a place.
struct MeshRegion {
    Pt at;
    int32_t marker = 0;
    double area = 0;  // the largest a triangle here may have; 0: any
};

struct MeshInput {
    std::vector<Pt> points;
    std::vector<MeshEdge> edges;
    std::vector<Pt> holes;  // a place in each
    std::vector<MeshRegion> regions;
    /// Triangles as far as the points' convex hull. Without it only what the edges
    /// close in is kept.
    bool hull = false;
    double angle = 0;  // degrees, the smallest allowed; at most 33
    double area = 0;
    std::function<double(Pt)> size;  // the length of side wanted at a place, or none
    uint32_t most = 1'000'000;       // points
};

struct TriangleMesh {
    std::vector<Pt> points;         // the given ones first, in their order, then those added
    std::vector<uint32_t> corner;   // three for each triangle, counterclockwise with y up
    std::vector<int32_t> twin;      // the other half of the edge from corner e to the next; -1 at the border
    std::vector<int32_t> region;    // each triangle's marker; 0 when in none that was named
    std::vector<MeshEdge> edges;    // the given ones as they came to be divided
    double smallestAngle = 0;       // degrees
    uint32_t thin = 0;              // triangles under the angle, beside corners that are sharper themselves
    bool complete = true;           // false: stopped at `most` points
};

/// std::runtime_error when edges cross (saying which), or nothing is enclosed.
TriangleMesh triangulate(const MeshInput& input);

}  // namespace bro::geo
