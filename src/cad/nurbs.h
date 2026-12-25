#pragma once

// Rational B-spline curves and surfaces.

#include "cad/math.h"

namespace bro::cad {

struct NurbsCurve {
    int degree = 1;
    std::vector<double> knots;  // full: one for each repeat, points + degree + 1
    std::vector<V3> points;
    std::vector<double> weights;  // one for each point

    double from() const { return knots[static_cast<size_t>(degree)]; }
    double to() const { return knots[points.size()]; }
    V3 at(double t, V3* d1 = nullptr) const;
    /// The parameter of the nearest point.
    double nearest(V3 p) const;
    bool closed() const { return len(at(from()) - at(to())) < kTol; }

    static NurbsCurve line(V3 a, V3 b);
    /// An arc of `sweep` (up to a turn either way) from x of the frame.
    static NurbsCurve arc(const Frame& f, double r, double from, double sweep);
    /// A cubic through the points (less with fewer than four), at the parameters
    /// where they are given, else by the distances between them.
    static NurbsCurve through(const std::vector<V3>& pts, const std::vector<double>* at = nullptr);
};

struct NurbsSurface {
    int du = 1, dv = 1;
    size_t nu = 0, nv = 0;
    std::vector<double> ku, kv;
    std::vector<V3> points;  // nu rows of nv
    std::vector<double> weights;

    double u0() const { return ku[static_cast<size_t>(du)]; }
    double u1() const { return ku[nu]; }
    double v0() const { return kv[static_cast<size_t>(dv)]; }
    double v1() const { return kv[nv]; }
    V3 at(double u, double v, V3* su = nullptr, V3* sv = nullptr) const;
    /// The parameters of the nearest point.
    V2 nearest(V3 p) const;
    /// The same where the surface may pass by several times (the coils of a spring):
    /// of the places nearest by, one whose normal goes `way` where there is one.
    V2 nearest(V3 p, const V3* way) const;
    /// The same, begun at a place that is known to be close by.
    V2 nearest(V3 p, V2 from) const;
    /// Whether it comes round to where it began, to within `gap`.
    bool closedU(double gap = kTol) const;
    bool closedV(double gap = kTol) const;
    /// Works out what `nearest` starts from. Call once when made.
    void prepare();
    /// Known once prepared: it goes all the way round, though its ends may be a hair
    /// apart, as they are where it was laid beside another.
    bool roundU() const { return roundU_; }
    bool roundV() const { return roundV_; }
    /// The same surface elsewhere, prepared.
    NurbsSurface moved(const Motion& m) const;
    void reverseU();
    /// How far it may be from the surface that it was laid along.
    double off = 0;
    /// The surface at a distance along its normal, laid through places of it that
    /// are taken closer together until it is no more than `good` off. It goes on a
    /// little past its open borders where it can. Throws where the distance is as
    /// much as the surface is bent.
    NurbsSurface offset(double by, double good) const;

    /// A curve moved along a line, u along the curve.
    static NurbsSurface extruded(const NurbsCurve& c, V3 by);
    /// A curve turned about an axis, u along the curve and v about the axis.
    static NurbsSurface revolved(const NurbsCurve& c, V3 o, V3 axis, double sweep);
    /// Through a grid of points: `rows` of `cols`, u along the rows' index.
    static NurbsSurface through(const std::vector<V3>& grid, size_t rows, size_t cols, const std::vector<double>& us, const std::vector<double>& vs);

private:
    // As `at`, past the borders as the pieces there go on.
    V3 beyond(double u, double v, V3* su, V3* sv) const;
    NurbsSurface laid(double by, double good, bool longer) const;
    struct Ball {
        V3 o;
        double r = 0;
    };
    std::vector<V3> seeds_;    // places on it, sv_ + 1 rows across u
    std::vector<Ball> balls_;  // about each row
    std::vector<double> reach_;  // no place by a row is further from a seed than this
    size_t su_ = 0, sv_ = 0;
    bool roundU_ = false, roundV_ = false;
};

}  // namespace bro::cad
