#pragma once

// What a solid measures, and whether it can be made.

#include "cad/tree.h"

namespace bro::cad {

struct Mass {
    double volume = 0, area = 0;
    V3 centre;
    /// About the centre, for a density of one: xx, yy, zz, xy, yz, zx, the last
    /// three as they stand in the tensor (with their minus).
    std::array<double, 6> inertia{};
    std::vector<double> faceArea;
    std::vector<V3> faceCentre;
    /// Of a flat face with holes, the centre it has without them; of others the same as faceCentre.
    std::vector<V3> faceMiddle;
};
/// By integrals over the exact faces (over the mesh, where the solid has none).
Mass massOf(const Body& b);
/// What massOf says of a body it said `of`, once that is moved (and not mirrored).
Mass movedMass(const Mass& of, const Motion& m);
/// Whether two bodies are one shape in one place, whatever their faces are called:
/// the same mesh, its vertices within `near` of each other.
bool sameShape(const Body& a, const Body& b, double near);
/// The box of the exact solid.
Bounds boxOf(const Body& b);

/// The two sides of a thin place.
struct Thin {
    double thick = kInf;
    V3 at, to;
    int face = -1, other = -1;
};
/// The thinnest wall between each two faces that is under `least` (and the thinnest
/// of all in any case), measured straight in from about `samples` points.
std::vector<Thin> walls(const Body& b, double least, int samples);

struct Clash {
    double volume = 0;
    V3 centre;
    Bounds box;
};
/// Where two parts are in one place.
Clash interference(const Body& a, const Body& b);

struct Pull {
    double least = 0, most = 0;  // angles of the face to the pull, 0 along it
    double undercut = 0;         // the share of the face that neither half of a mould lets go
};
std::vector<Pull> pulled(const Body& b, V3 pull);

struct Hang {
    int face = -1;
    double area = 0, angle = 0;  // of the part that hangs; its steepest from upright
    V3 at;
    double bridge = 0;      // the widest gap spanned between two supports
    double cantilever = 0;  // the furthest reach held at one side alone
};
/// Faces that hang further over than `limit` from upright, printed along `up`.
std::vector<Hang> overhangs(const Body& b, V3 up, double limit);

struct Cutter {
    double r = 3, length = 1e9, holder = 0, corner = 0;  // corner: r for a ball end
};
/// The share of each face that a cutter coming along -dir touches, no nearer than
/// `cell` to tell.
std::vector<double> reached(const Body& b, V3 dir, const Cutter& c, double cell);

}  // namespace bro::cad
