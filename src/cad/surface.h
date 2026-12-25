#pragma once

// The surfaces faces lie on and the curves edges lie on, exact by formula, and
// how two surfaces meet.
//
// A surface has a natural normal: out of a cylinder's, cone's, sphere's or
// torus's inside, z of a plane. A face says whether its own points the same way.

#include "cad/nurbs.h"

#include <functional>
#include <memory>

namespace bro::cad {

enum class SurfaceKind : uint8_t { Plane, Cylinder, Cone, Sphere, Torus, Helix, Nurbs };

struct Surface {
    SurfaceKind kind = SurfaceKind::Plane;
    Frame f;
    double r = 0;   // cylinder, sphere; a cone's or a helix's at the origin; a torus's to the tube's middle
    double r2 = 0;  // a torus's tube
    double a = 0;   // a cone's half angle, wider along z when positive; a helix's line, from outward toward z
    double pitch = 0;  // a helix's rise in a turn
    std::shared_ptr<const NurbsSurface> n;

    static Surface plane(V3 o, V3 normal);
    static Surface cylinder(V3 o, V3 axis, double r);
    static Surface cone(V3 o, V3 axis, double r, double halfAngle);
    static Surface sphere(V3 o, double r, V3 axis = {0, 0, 1});
    static Surface torus(V3 o, V3 axis, double major, double minor);
    static Surface helix(const Frame& f, double r, double lineAngle, double pitch);
    static Surface nurbs(NurbsSurface s);

    /// u about the axis (or along x), v along it (or y; or round the tube, or
    /// the latitude).
    V3 at(double u, double v) const;
    V2 uv(V3 p) const;
    V3 nearest(V3 p) const;
    /// The natural normal at (or nearest to) a point.
    V3 normal(V3 p) const;
    /// From the surface along its natural normal, and that normal.
    double distance(V3 p, V3* normal = nullptr) const;
    /// The radius of the tightest bend, infinite for a plane.
    double bend() const;
    bool flat() const { return kind == SurfaceKind::Plane; }
    bool turns() const { return kind == SurfaceKind::Cylinder || kind == SurfaceKind::Cone || kind == SurfaceKind::Sphere || kind == SurfaceKind::Torus; }
    /// A cone's tip.
    V3 tip() const { return f.o - f.z * (r / std::tan(a)); }

    /// The surface at a distance along its natural normal. Throws where there is
    /// none, or for a kind that has none of its own kind.
    Surface offset(double d) const;
    Surface moved(const Motion& m) const;
    const char* name() const;
};

using SurfacePtr = std::shared_ptr<const Surface>;

/// 1 when they are one surface to within kTol, -1 when they are but for the
/// normal, else 0.
int same(const Surface& a, const Surface& b);

/// Moves a point the least way onto all of the surfaces; the furthest it is from
/// one of them when done.
double settle(const std::vector<const Surface*>& on, V3& p);
/// The same, not moving along surfaces that touch there: a direction that the
/// normals speak of less than `cut` of what they speak of most is left alone.
double settle(const std::vector<const Surface*>& on, V3& p, double cut);
/// The cut for surfaces that are taken to touch where their normals are less than
/// kTouch radians apart.
inline constexpr double kTouch = 0.0142, kTouchCut = 5e-5;

enum class CurveKind : uint8_t { Line, Circle, Ellipse, Nurbs, Meeting, Broken };

struct Curve {
    CurveKind kind = CurveKind::Line;
    Frame f;            // a line along x from the origin; a circle or ellipse from x toward y
    double r = 0, r2 = 0;
    std::shared_ptr<const NurbsCurve> n;
    // Where two surfaces meet in no curve with a name: through these points, and
    // stepped onto the surfaces between them. Broken: straight between them.
    std::vector<V3> pts;
    std::vector<double> at_;
    SurfacePtr a, b;

    static Curve line(V3 o, V3 dir);
    static Curve circle(V3 o, V3 axis, double r);
    static Curve meeting(std::vector<V3> pts, SurfacePtr a, SurfacePtr b);
    static Curve broken(std::vector<V3> pts);

    V3 at(double t) const;
    V3 tangent(double t) const;  // of length one
    /// The parameter of the nearest point; for a circle in [0, a turn).
    double nearest(V3 p) const;
    bool turns() const { return kind == CurveKind::Circle || kind == CurveKind::Ellipse; }
    bool named() const { return kind != CurveKind::Meeting && kind != CurveKind::Broken; }
    /// `carried` gives a surface it is on as it is after the motion.
    Curve moved(const Motion& m, const std::function<SurfacePtr(const SurfacePtr&)>& carried) const;
    const char* name() const;
};

/// The curve through `p` where the two surfaces meet, if it is one with a name.
/// `some` are other points it must be near.
bool meet(const Surface& a, const Surface& b, V3 p, const std::vector<V3>& some, double near, Curve& out);

}  // namespace bro::cad
