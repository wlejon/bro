#pragma once

// Solids made from outlines: extruded, turned, swept, lofted; and threads.

#include "cad/body.h"

namespace bro::cad {

/// A piece of an outline: a line, an arc about `c`, or a spline.
struct Seg {
    enum Kind : uint8_t { Line, Arc, Spline } kind = Line;
    V2 a, b;
    V2 c;             // an arc's middle
    double sweep = 0;  // an arc's turn, counterclockwise when positive; a whole one is a circle
    std::shared_ptr<const NurbsCurve> n;  // a spline's, in the plane z = 0
    std::string name;

    static Seg line(V2 a, V2 b, std::string name = {});
    static Seg arc(V2 a, V2 b, V2 c, bool ccw, std::string name = {});
    static Seg circle(V2 c, double r, std::string name = {});
    static Seg spline(const std::vector<V2>& through, std::string name = {});

    double radius() const { return len(a - c); }
    V2 at(double t) const;       // t from 0 to 1
    V2 direction(double t) const;
    Seg reversed() const;
    /// Turned, moved and perhaps mirrored: x and y are where (1, 0) and (0, 1) go.
    Seg moved(V2 o, V2 x, V2 y) const;
};

using Ring = std::vector<Seg>;

struct Profile {
    std::vector<Ring> rings;
    /// Checks that rings close, and turns outlines counterclockwise and holes
    /// clockwise.
    void tidy();
    double area() const;
};

/// The outline moved from `from` to `to` along z of its frame.
Body extrude(Profile p, const Frame& at, double from, double to);
/// The outline turned about an axis in its plane, from angle `from` to `to`
/// (a whole turn when they are one apart). It may touch the axis, not cross it.
Body revolve(Profile p, const Frame& at, V2 axisAt, V2 axisDir, double from, double to);

/// A piece of a path: straight to `b`, or round an axis by an angle.
struct Leg {
    bool arc = false;
    V3 a, b;
    V3 o, axis;
    double angle = 0;

    V3 startDir() const;
    V3 endDir() const;
    static Leg line(V3 a, V3 b);
    static Leg turn(V3 a, V3 o, V3 axis, double angle);
};
/// The outline carried along a path from its place at the path's start. Straight
/// legs may meet at a corner, which is mitred. An open sweep is closed with flat
/// ends, square to the path or in the planes given.
Body sweep(Profile p, const Frame& at, const std::vector<Leg>& path, const V3* startPlane = nullptr, const V3* endPlane = nullptr);
/// Along a spline through points, without twist; the sides are splines through
/// sections close together.
Body sweepSpline(Profile p, const Frame& at, const std::vector<V3>& through);

struct Section {
    Ring ring;
    Frame at;
};
/// Through outlines with as many pieces each, piece to piece; straight between
/// them, or smooth through three or more.
Body loft(std::vector<Section> sections, bool ruled);

/// A flat part of a sheet, on the lower side of which its frame lies, and a bend of it
/// laid flat: its outline has x along the bend and y from 0 to `length` into it, from
/// where the frame is; it bends toward z of the frame, or with an angle below nothing
/// away from it. A line named "|name" is where a flat part and a bend go on into each
/// other: both have it, with the same ends.
struct FoldFlat {
    Profile p;
    Frame at;
    std::string name;
};
struct FoldBend {
    Profile p;
    Frame at;
    std::string name;
    double r = 0, angle = 0, length = 0;  // the inner radius
};
/// A sheet `t` thick, folded.
Body fold(double t, std::vector<FoldFlat> flats, std::vector<FoldBend> bends);

Body box(V3 lo, V3 hi);
Body ball(V3 o, double r);

/// The helix that is cut for a thread: about z of the frame from z = 0 for
/// `length`, its groove reaching from the crest's radius to the root's. `open`:
/// the ends that run out beyond the part, by a turn.
struct Cut {
    double crest = 0, root = 0, pitch = 0, length = 0;
    double crestFlat = 0, rootFlat = 0;  // widths along the axis
    bool left = false, openStart = true, openEnd = true;
};
Body threadCut(const Frame& at, const Cut& c);

/// Angles from a to b, both given, with those that facets are counted by between.
std::vector<double> stations(double a, double b, double phase = 0);

}  // namespace bro::cad
