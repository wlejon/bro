#pragma once

// A solid: faces on exact surfaces, bounded by edges on exact curves that end in
// exact vertices, carried by a watertight triangle mesh that says how they hang
// together.
//
// Each vertex of the mesh has two places. `p` is on the facets the solid was made
// of, which a boolean works on, so that surfaces that coincide have facets that
// coincide; `x` is on the exact surfaces and curves, which everything measured,
// shown and written comes from. What a boolean makes is found on the mesh, where
// it cannot come apart, and then settled onto the surfaces. Where that is not
// possible (`exact` false, `why` says where) `x` is the mesh's own.

#include "cad/surface.h"

namespace bro::cad {

struct Face {
    SurfacePtr s;
    int sense = 1;  // 1 where the way out of the solid is the surface's normal
    std::vector<std::string> tags;  // "feature:part of it", from what made it

    V3 out(V3 p) const { return s->normal(p) * sense; }
};

struct Edge {
    int f0 = -1, f1 = -1;  // the faces to the left and right of it, seen from outside
    Curve c;
    double t0 = 0, t1 = 0;
    std::vector<uint32_t> verts;  // of the mesh, along it; a ring repeats its first
    std::vector<double> ts;       // where on the curve each is
    bool ring = false;            // it closes on itself, with no corner on it
    bool smooth = false;          // the faces go on into each other
    bool convex = false;
    double angle = 0;  // between the ways out of its faces
    bool exact = true;

    V3 at(double s) const { return c.at(t0 + (t1 - t0) * s); }
    V3 along(double s) const { return c.tangent(t0 + (t1 - t0) * s) * (t1 < t0 ? -1.0 : 1.0); }
    double length() const;
};

/// A thread that is said and not made: for drawings and for the workshop.
struct Thread {
    std::string name;
    V3 o, axis;  // where it starts, and the way it goes
    double major = 0, minor = 0, pitch = 0, length = 0;
    bool inside = false, left = false;
};

struct Body {
    std::vector<V3> p, x;
    std::vector<std::array<uint32_t, 3>> tri;
    std::vector<uint32_t> of;  // the face of each triangle
    std::vector<Face> faces;
    std::vector<Edge> edges;
    std::vector<Thread> threads;
    bool exact = true;
    std::string why;
    double tol = kTol;  // how near its surfaces must come to a vertex

    Bounds box() const;  // of the facets
    double scale() const { return std::max(box().size(), 1e-6); }
    /// Rings of edges round a face, the face on their left: the edge, and whether
    /// it is gone along forward.
    std::vector<std::vector<std::pair<int, bool>>> loops(int face) const;
    std::vector<std::vector<uint32_t>> facesOfVertex() const;
    void tag(const std::string& feature);
};

/// From `p`, `tri`, `of` and `faces` as a maker or a boolean leaves them, works out
/// all the rest: joins faces that are one, drops slivers, finds the edges, puts
/// the vertices on the surfaces and checks the outcome.
void finish(Body& b);

/// Throws, naming `what`, unless the triangles bound a solid.
void requireSolid(const Body& b, const std::string& what);

/// A mesh being put together by a maker.
struct Maker {
    Body b;
    uint32_t vert(V3 p) {
        b.p.push_back(p);
        return static_cast<uint32_t>(b.p.size() - 1);
    }
    uint32_t face(Surface s, int sense, std::string tag);
    void tri(uint32_t i, uint32_t j, uint32_t k, uint32_t f) {
        if (i == j || j == k || k == i) return;
        b.tri.push_back({i, j, k});
        b.of.push_back(f);
    }
    void quad(uint32_t i, uint32_t j, uint32_t k, uint32_t l, uint32_t f);
    /// A flat face within rings of vertices, `out` its way out. Rings may go
    /// either way round: the outermost one is found.
    void flat(const std::vector<std::vector<uint32_t>>& rings, V3 out, uint32_t f);
    Body done(const std::string& what);
};

/// Flat faces, booleans and slicing are manifold's work. In a build whose bromesh
/// has none (no BRO_CAD_MANIFOLD) they throw this.
inline constexpr const char* kNoManifold = "bro.cad makes no solids in this build: it was built without manifold, which they are made with";

/// Triangles between rings in the plane, all counterclockwise; the numbers are
/// places in the rings laid end to end. Outlines counterclockwise, holes clockwise.
std::vector<std::array<uint32_t, 3>> triangulate(const std::vector<std::vector<V2>>& rings);

/// Triangles over a face from its bounding rings of points (`pts`, by number, the
/// face to their left seen from outside), to which points within it are added.
void meshFace(const Surface& s, int sense, const std::vector<std::vector<uint32_t>>& rings, std::vector<V3>& pts, std::vector<std::array<uint32_t, 3>>& out);

enum class Op : uint8_t { Add, Subtract, Intersect };
Body combine(const Body& a, const Body& b, Op op);
Body unite(const std::vector<Body>& all);
Body moved(const Body& b, const Motion& m);
/// The separate lumps of a body, each with its hollows.
std::vector<Body> lumps(const Body& b);

/// The mesh on the exact surfaces, its triangles split until none is further than
/// `chord` from its surface (0: as it is).
struct Skin {
    std::vector<V3> p;
    std::vector<std::array<uint32_t, 3>> tri;
    std::vector<uint32_t> of;
};
Skin skin(const Body& b, double chord);

}  // namespace bro::cad
