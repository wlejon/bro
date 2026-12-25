#include "cad/surface.h"

namespace bro::cad {

Surface Surface::plane(V3 o, V3 normal) {
    Surface s;
    s.f = Frame::axis(o, normal);
    return s;
}
Surface Surface::cylinder(V3 o, V3 axis, double r) {
    Surface s;
    s.kind = SurfaceKind::Cylinder;
    s.f = Frame::axis(o, axis);
    s.r = r;
    return s;
}
Surface Surface::cone(V3 o, V3 axis, double r, double halfAngle) {
    Surface s;
    s.kind = SurfaceKind::Cone;
    s.f = Frame::axis(o, axis);
    s.r = r;
    s.a = halfAngle;
    return s;
}
Surface Surface::sphere(V3 o, double r, V3 axis) {
    Surface s;
    s.kind = SurfaceKind::Sphere;
    s.f = Frame::axis(o, axis);
    s.r = r;
    return s;
}
Surface Surface::torus(V3 o, V3 axis, double major, double minor) {
    Surface s;
    s.kind = SurfaceKind::Torus;
    s.f = Frame::axis(o, axis);
    s.r = major;
    s.r2 = minor;
    return s;
}
Surface Surface::helix(const Frame& f, double r, double lineAngle, double pitch) {
    Surface s;
    s.kind = SurfaceKind::Helix;
    s.f = f;
    s.r = r;
    s.a = lineAngle;
    s.pitch = pitch;
    return s;
}
Surface Surface::nurbs(NurbsSurface n) {
    Surface s;
    s.kind = SurfaceKind::Nurbs;
    s.n = std::make_shared<const NurbsSurface>(std::move(n));
    return s;
}

const char* Surface::name() const {
    switch (kind) {
        case SurfaceKind::Plane: return "plane";
        case SurfaceKind::Cylinder: return "cylinder";
        case SurfaceKind::Cone: return "cone";
        case SurfaceKind::Sphere: return "sphere";
        case SurfaceKind::Torus: return "torus";
        case SurfaceKind::Helix: return "helix";
        case SurfaceKind::Nurbs: break;
    }
    return "spline";
}

V3 Surface::at(double u, double v) const {
    const double c = std::cos(u), s = std::sin(u);
    switch (kind) {
        case SurfaceKind::Plane: return f.at(u, v);
        case SurfaceKind::Cylinder: return f.at(r * c, r * s, v);
        case SurfaceKind::Cone: {
            const double q = r + v * std::tan(a);
            return f.at(q * c, q * s, v);
        }
        case SurfaceKind::Sphere: return f.at(r * std::cos(v) * c, r * std::cos(v) * s, r * std::sin(v));
        case SurfaceKind::Torus: {
            const double q = r + r2 * std::cos(v);
            return f.at(q * c, q * s, r2 * std::sin(v));
        }
        case SurfaceKind::Helix: {
            const double q = r + v * std::cos(a);
            return f.at(q * c, q * s, v * std::sin(a) + pitch * u / kTau);
        }
        case SurfaceKind::Nurbs: break;
    }
    return n->at(u, v);
}

V2 Surface::uv(V3 p) const {
    if (kind == SurfaceKind::Nurbs) return n->nearest(p);
    const V3 l = f.local(p);
    if (kind == SurfaceKind::Plane) return {l.x, l.y};
    const double q = std::hypot(l.x, l.y), t = q > 1e-14 ? std::atan2(l.y, l.x) : 0;
    switch (kind) {
        case SurfaceKind::Cylinder: return {t, l.z};
        case SurfaceKind::Cone: {
            // Nearest along the line of the half plane the point is in.
            const double k = std::tan(a), cc = std::cos(a) * std::cos(a);
            return {t, (l.z + (q - r) * k) * cc};
        }
        case SurfaceKind::Sphere: return {t, std::atan2(l.z, q)};
        case SurfaceKind::Torus: return {t, std::atan2(l.z, q - r)};
        case SurfaceKind::Helix: {
            const double ca = std::cos(a), sa = std::sin(a), rise = pitch / kTau;
            // Which turn: the one whose line in this half plane is nearest.
            const double off = (l.z * ca - (q - r) * sa) / ca;
            double u = t + kTau * std::round((off / rise - t) / kTau), v = 0;
            v = (q - r) * ca + (l.z - rise * u) * sa;
            for (int i = 0; i < 20; ++i) {
                const V3 e = at(u, v) - p;
                const double rho = r + v * ca, cu = std::cos(u), su = std::sin(u);
                const V3 du = f.dir(-rho * su, rho * cu, rise), dv = f.dir(ca * cu, ca * su, sa);
                const double aa = dot(du, du), ab = dot(du, dv), ea = dot(e, du), eb = dot(e, dv), det = aa - ab * ab;
                if (det < 1e-18) break;
                const double x = -(ea - eb * ab) / det, y = -(eb * aa - ea * ab) / det;
                u += x;
                v += y;
                if (std::abs(x) * std::abs(rho) + std::abs(y) < 1e-13 * (1 + std::abs(r))) break;
            }
            return {u, v};
        }
        default: break;
    }
    return {};
}

V3 Surface::nearest(V3 p) const {
    V3 m;
    switch (kind) {
        case SurfaceKind::Helix:
        case SurfaceKind::Nurbs: {
            const V2 q = uv(p);
            return at(q.x, q.y);
        }
        default: {
            const double d = distance(p, &m);
            return p - m * d;
        }
    }
}

double Surface::distance(V3 p, V3* out) const {
    const auto give = [&](V3 m) {
        if (out) *out = m;
    };
    if (kind == SurfaceKind::Plane) {
        give(f.z);
        return dot(p - f.o, f.z);
    }
    if (kind == SurfaceKind::Nurbs || kind == SurfaceKind::Helix) {
        const V2 q = uv(p);
        V3 du, dv, s;
        if (kind == SurfaceKind::Nurbs) s = n->at(q.x, q.y, &du, &dv);
        else {
            const double c = std::cos(q.x), w = std::sin(q.x), rho = r + q.y * std::cos(a);
            s = at(q.x, q.y);
            du = f.dir(-rho * w, rho * c, pitch / kTau);
            dv = f.dir(std::cos(a) * c, std::cos(a) * w, std::sin(a));
        }
        V3 m = norm(cross(du, dv));
        const V3 e = p - s;
        // Past the surface's border the way there is not along its normal.
        const double along = dot(e, m), all = len(e);
        if (all > 1e-9 && std::abs(along) < 0.99 * all) {
            const double sign = along < 0 ? -1.0 : 1.0;
            give(e * (sign / all));
            return sign * all;
        }
        give(m);
        return along;
    }
    const V3 l = f.local(p);
    if (kind == SurfaceKind::Sphere) {
        const double q = len(l);
        give(q > 1e-14 ? (p - f.o) * (1 / q) : f.z);
        return q - r;
    }
    const double q = std::hypot(l.x, l.y);
    const V3 radial = q > 1e-14 ? f.dir(l.x / q, l.y / q) : f.x;
    if (kind == SurfaceKind::Cylinder) {
        give(radial);
        return q - r;
    }
    if (kind == SurfaceKind::Cone) {
        const double c = std::cos(a), s = std::sin(a);
        give(radial * c - f.z * s);
        return (q - r) * c - l.z * s;
    }
    // Torus: round the tube's middle in this half plane.
    const double dq = q - r, d = std::hypot(dq, l.z);
    give(d > 1e-14 ? radial * (dq / d) + f.z * (l.z / d) : radial);
    return d - r2;
}

V3 Surface::normal(V3 p) const {
    if (kind == SurfaceKind::Nurbs) {
        const V2 q = uv(p);
        V3 a1, b1;
        n->at(q.x, q.y, &a1, &b1);
        const V3 c = cross(a1, b1);
        if (len(c) > 1e-14) return norm(c);
        // At a point where the surface is drawn together: a little way inside.
        const double u = q.x + (0.5 * (n->u0() + n->u1()) - q.x) * 1e-4, v = q.y + (0.5 * (n->v0() + n->v1()) - q.y) * 1e-4;
        n->at(u, v, &a1, &b1);
        return norm(cross(a1, b1));
    }
    V3 m;
    distance(p, &m);
    return m;
}

double Surface::bend() const {
    switch (kind) {
        case SurfaceKind::Plane: return kInf;
        case SurfaceKind::Cylinder:
        case SurfaceKind::Sphere:
        case SurfaceKind::Cone:
        case SurfaceKind::Helix: return std::max(std::abs(r), 1e-9);
        case SurfaceKind::Torus: return std::abs(r) + std::abs(r2);
        case SurfaceKind::Nurbs: break;
    }
    Bounds b;
    for (const V3& p : n->points) b.add(p);
    return b.size();
}

Surface Surface::offset(double d) const {
    Surface s = *this;
    switch (kind) {
        case SurfaceKind::Plane: s.f.o = f.o + f.z * d; return s;
        case SurfaceKind::Cylinder:
        case SurfaceKind::Sphere:
            s.r += d;
            if (s.r <= kTol) fail(std::string("the offset is as much as the radius of a ") + name() + " (" + std::to_string(r) + ")");
            return s;
        case SurfaceKind::Cone: s.r += d / std::cos(a); return s;
        case SurfaceKind::Torus:
            s.r2 += d;
            if (s.r2 <= kTol) fail("the offset is as much as the radius of a fillet or tube (" + std::to_string(r2) + ")");
            return s;
        case SurfaceKind::Nurbs: return nurbs(n->offset(d, std::max(1e-5, 2e-7 * bend())));
        default: break;
    }
    fail(std::string("a ") + name() + " face has no exact offset; shell or offset the part before that face is made");
}

Surface Surface::moved(const Motion& m) const {
    Surface s = *this;
    const double k = m.scale();
    const V3 o = m.point(f.o), z = norm(m.dir(f.z));
    if (kind == SurfaceKind::Nurbs) {
        NurbsSurface t = *n;
        for (V3& p : t.points) p = m.point(p);
        if (m.mirrored()) t.reverseU();
        t.prepare();
        return nurbs(std::move(t));
    }
    if (kind == SurfaceKind::Helix) {
        s.f = Frame::make(o, m.dir(f.x), z);
        s.pitch = m.mirrored() ? -pitch * k : pitch * k;
        s.r = r * k;
        return s;
    }
    s.f = Frame::axis(o, z);
    s.r = r * k;
    s.r2 = r2 * k;
    return s;
}

int same(const Surface& a, const Surface& b) {
    if (a.kind != b.kind) return 0;
    const double d = dot(a.f.z, b.f.z);
    const bool along = std::abs(d) > 1 - 1e-12;
    const V3 o = b.f.o - a.f.o;
    const double up = dot(o, a.f.z), off = len(o - a.f.z * up);
    const auto near = [](double x, double y) { return std::abs(x - y) < kTol; };
    switch (a.kind) {
        case SurfaceKind::Plane: return along && std::abs(up) < kTol ? (d > 0 ? 1 : -1) : 0;
        case SurfaceKind::Cylinder: return along && off < kTol && near(a.r, b.r) ? 1 : 0;
        case SurfaceKind::Cone: return along && off < kTol && std::abs(a.a - (d > 0 ? b.a : -b.a)) < 1e-9 && near(a.r + up * std::tan(a.a), b.r) ? 1 : 0;
        case SurfaceKind::Sphere: return len(o) < kTol && near(a.r, b.r) ? 1 : 0;
        case SurfaceKind::Torus: return along && len(o) < kTol && near(a.r, b.r) && near(a.r2, b.r2) ? 1 : 0;
        case SurfaceKind::Helix: {
            if (!along || d < 0 || off > kTol || !near(a.r, b.r) || std::abs(a.a - b.a) > 1e-9 || !near(a.pitch, b.pitch)) return 0;
            // Turned about the axis it is the same when it has risen as much.
            const double turn = std::atan2(dot(b.f.x, a.f.y), dot(b.f.x, a.f.x)), rise = up - a.pitch * turn / kTau;
            return std::abs(rise - a.pitch * std::round(rise / a.pitch)) < kTol ? 1 : 0;
        }
        case SurfaceKind::Nurbs: break;
    }
    if (a.n == b.n) return 1;
    if (a.n->nu != b.n->nu || a.n->nv != b.n->nv || a.n->du != b.n->du || a.n->dv != b.n->dv) return 0;
    for (size_t i = 0; i < a.n->points.size(); ++i)
        if (len(a.n->points[i] - b.n->points[i]) > kTol) return 0;
    return 1;
}

double settle(const std::vector<const Surface*>& on, V3& p) { return settle(on, p, 1e-10); }

double settle(const std::vector<const Surface*>& on, V3& p, double cut) {
    if (on.size() == 1) {
        p = on[0]->nearest(p);
        return std::abs(on[0]->distance(p));
    }
    // Surfaces that ought to touch may miss each other by as much as a spline is off,
    // and the steps then leap about: the best place on the way is the one kept.
    V3 kept = p;
    double least = kInf;
    int since = 0;
    for (int i = 0; i < 60 && since < 12; ++i, ++since) {
        LeastStep s;
        double worst = 0;
        for (const Surface* f : on) {
            V3 n;
            const double d = f->distance(p, &n);
            worst = std::max(worst, std::abs(d));
            s.row(n, d);
        }
        if (worst < least) least = worst, kept = p, since = 0;
        if (worst < 1e-13 * (1 + len(p))) break;
        const V3 step = s.solve(cut);
        if (!finite(step)) break;
        p += step;
        if (len(step) < 1e-15 * (1 + len(p))) break;
    }
    p = kept;
    return least;
}

// ---- curves --------------------------------------------------------------------------

Curve Curve::line(V3 o, V3 dir) {
    Curve c;
    c.f.o = o;
    c.f.x = norm(dir);
    c.f.z = square(c.f.x);
    c.f.y = cross(c.f.z, c.f.x);
    return c;
}
Curve Curve::circle(V3 o, V3 axis, double r) {
    Curve c;
    c.kind = CurveKind::Circle;
    c.f = Frame::axis(o, axis);
    c.r = c.r2 = r;
    return c;
}
Curve Curve::meeting(std::vector<V3> pts, SurfacePtr a, SurfacePtr b) {
    Curve c = broken(std::move(pts));
    c.kind = CurveKind::Meeting;
    c.a = std::move(a);
    c.b = std::move(b);
    return c;
}
Curve Curve::broken(std::vector<V3> pts) {
    Curve c;
    c.kind = CurveKind::Broken;
    c.pts = std::move(pts);
    c.at_ = {0};
    for (size_t i = 1; i < c.pts.size(); ++i) c.at_.push_back(c.at_.back() + std::max(len(c.pts[i] - c.pts[i - 1]), 1e-12));
    return c;
}

const char* Curve::name() const {
    switch (kind) {
        case CurveKind::Line: return "line";
        case CurveKind::Circle: return "circle";
        case CurveKind::Ellipse: return "ellipse";
        case CurveKind::Nurbs: return "spline";
        case CurveKind::Meeting: return "curve";
        case CurveKind::Broken: break;
    }
    return "polyline";
}

V3 Curve::at(double t) const {
    switch (kind) {
        case CurveKind::Line: return f.o + f.x * t;
        case CurveKind::Circle:
        case CurveKind::Ellipse: return f.at(r * std::cos(t), r2 * std::sin(t));
        case CurveKind::Nurbs: return n->at(t);
        default: break;
    }
    const auto it = std::upper_bound(at_.begin(), at_.end(), t);
    const size_t i = std::clamp<size_t>(static_cast<size_t>(it - at_.begin()), 1, at_.size() - 1) - 1;
    const double h = at_[i + 1] - at_[i], s = std::clamp((t - at_[i]) / h, 0.0, 1.0);
    if (s == 0) return pts[i];
    if (s == 1) return pts[i + 1];
    V3 p = lerp(pts[i], pts[i + 1], s);
    if (kind == CurveKind::Meeting) settle({a.get(), b.get()}, p, kTouchCut);
    return p;
}

V3 Curve::tangent(double t) const {
    switch (kind) {
        case CurveKind::Line: return f.x;
        case CurveKind::Circle:
        case CurveKind::Ellipse: return norm(f.dir(-r * std::sin(t), r2 * std::cos(t)));
        case CurveKind::Nurbs: {
            V3 d;
            n->at(t, &d);
            return norm(d);
        }
        default: break;
    }
    const auto it = std::upper_bound(at_.begin(), at_.end(), t);
    const size_t i = std::clamp<size_t>(static_cast<size_t>(it - at_.begin()), 1, at_.size() - 1) - 1;
    // Two points may be all but one, where facets of both surfaces end: which way it
    // goes is seen from further apart.
    size_t lo = i, hi = i + 1;
    while (at_[hi] - at_[lo] < 1e-4 * (at_.back() - at_.front()) && (lo > 0 || hi + 1 < pts.size())) {
        if (lo > 0) --lo;
        if (hi + 1 < pts.size()) ++hi;
    }
    const V3 chord = norm(pts[hi] - pts[lo]);
    if (kind == CurveKind::Broken) return chord;
    const V3 p = at(t), c = cross(a->normal(p), b->normal(p));
    if (len(c) < 1e-3) return chord;
    const V3 u = norm(c);
    return dot(u, chord) < 0 ? -u : u;
}

double Curve::nearest(V3 p) const {
    switch (kind) {
        case CurveKind::Line: return dot(p - f.o, f.x);
        case CurveKind::Circle: {
            const V3 l = f.local(p);
            return turnFrom(std::atan2(l.y, l.x), 0);
        }
        case CurveKind::Ellipse: {
            const V3 l = f.local(p);
            double t = std::atan2(l.y / r2, l.x / r);
            for (int i = 0; i < 30; ++i) {
                const double c = std::cos(t), s = std::sin(t);
                const double g = (r * c - l.x) * (-r * s) + (r2 * s - l.y) * (r2 * c);
                double h = r * r * s * s + r2 * r2 * c * c - (r * c - l.x) * r * c - (r2 * s - l.y) * r2 * s;
                if (h <= 0) h = r * r * s * s + r2 * r2 * c * c;
                if (h < 1e-300) break;
                t -= g / h;
                if (std::abs(g / h) < 1e-15) break;
            }
            return turnFrom(t, 0);
        }
        case CurveKind::Nurbs: return n->nearest(p);
        default: break;
    }
    double best = kInf, t = 0;
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        const V3 d = pts[i + 1] - pts[i];
        const double dd = dot(d, d), s = dd > 0 ? std::clamp(dot(p - pts[i], d) / dd, 0.0, 1.0) : 0, e = len(p - pts[i] - d * s);
        if (e < best) best = e, t = at_[i] + (at_[i + 1] - at_[i]) * s;
    }
    return t;
}

Curve Curve::moved(const Motion& m) const {
    Curve c = *this;
    const double k = m.scale();
    c.f.o = m.point(f.o);
    c.f.x = norm(m.dir(f.x));
    c.f.y = norm(m.dir(f.y));
    c.f.z = cross(c.f.x, c.f.y);
    c.r = r * k;
    c.r2 = r2 * k;
    if (n) {
        NurbsCurve t = *n;
        for (V3& p : t.points) p = m.point(p);
        c.n = std::make_shared<const NurbsCurve>(std::move(t));
    }
    for (V3& p : c.pts) p = m.point(p);
    for (double& t : c.at_) t *= k;
    if (a) c.a = std::make_shared<const Surface>(a->moved(m));
    if (b) c.b = std::make_shared<const Surface>(b->moved(m));
    return c;
}

// ---- where surfaces meet -------------------------------------------------------------

namespace {

// Is the curve on both surfaces, and near the points it must be near?
bool fits(const Curve& c, const Surface& a, const Surface& b, const std::vector<V3>& some, double near) {
    double lo = kInf, hi = -kInf;
    const double from = some.empty() ? 0 : c.nearest(some.front());
    for (const V3& p : some) {
        double t = c.nearest(p);
        if (len(c.at(t) - p) > near) return false;
        if (c.turns()) t = turnFrom(t, from - kPi);
        lo = std::min(lo, t);
        hi = std::max(hi, t);
    }
    if (some.empty()) return false;
    for (int i = 0; i <= 8; ++i) {
        const V3 p = c.at(lo + (hi - lo) * i / 8);
        if (std::abs(a.distance(p)) > kTol || std::abs(b.distance(p)) > kTol) return false;
    }
    return true;
}

bool ellipseIn(const Surface& plane, const Surface& round, Curve& c) {
    const V3 n = plane.f.z, z = round.f.z;
    const double k = dot(n, z);
    if (std::abs(k) < 1e-9 || std::abs(k) > 1 - 1e-14) return false;
    const V3 m = norm(z - n * k);    // up the slope, in the plane
    const V3 out = norm(n - z * k);  // from the axis toward the slope
    const auto down = [&](V3 dir, V3 from) { return from + dir * (dot(plane.f.o - from, n) / dot(dir, n)); };
    if (round.kind == SurfaceKind::Cylinder) {
        c.kind = CurveKind::Ellipse;
        c.f = Frame::make(down(z, round.f.o), m, n);
        c.r = round.r / std::abs(k);
        c.r2 = round.r;
        return true;
    }
    const double ta = std::tan(round.a);
    const V3 tip = round.tip(), g1 = z + out * ta, g2 = z - out * ta;
    const double d1 = dot(g1, n), d2 = dot(g2, n);
    if (d1 * d2 <= 1e-12) return false;  // a parabola or a hyperbola
    const V3 p1 = down(g1, tip), p2 = down(g2, tip), mid = (p1 + p2) * 0.5;
    const V3 l = round.f.local(mid);
    const double rho = round.r + l.z * ta, bb = rho * rho - l.x * l.x - l.y * l.y;
    if (!(bb > 0)) return false;
    c.kind = CurveKind::Ellipse;
    c.r = len(p1 - p2) / 2;
    c.r2 = std::sqrt(bb);
    c.f = Frame::make(mid, p1 - p2, n);
    return true;
}

}  // namespace

bool meet(const Surface& a, const Surface& b, V3 p, const std::vector<V3>& some, double near, Curve& out) {
    const auto tryIt = [&](const Curve& c) {
        if (!fits(c, a, b, some, near)) return false;
        out = c;
        return true;
    };
    if (a.flat() && b.flat()) {
        const V3 d = cross(a.f.z, b.f.z);
        return len(d) > 1e-9 && tryIt(Curve::line(p, d));
    }
    // Along an axis, round an axis, or round a tube, through the point; the curve
    // is taken when it lies on both.
    for (const Surface* s : {&a, &b}) {
        const Surface& o = s == &a ? b : a;
        if (!s->turns()) continue;
        const V3 z = s->f.z;
        if (s->kind == SurfaceKind::Cylinder && tryIt(Curve::line(p, z))) return true;
        if (s->kind == SurfaceKind::Cone && std::abs(s->a) > 1e-9) {
            const V3 g = p - s->tip();
            if (len(g) > kTol && tryIt(Curve::line(p, g))) return true;
        }
        if (s->kind == SurfaceKind::Sphere) {
            // Two spheres, or a sphere and what turns about a line through its middle.
            V3 axis = o.f.z;
            if (o.kind == SurfaceKind::Sphere) axis = norm(o.f.o - s->f.o);
            if (len(axis) > 0.5) {
                const V3 mid = s->f.o + axis * dot(p - s->f.o, axis);
                if (len(p - mid) > kTol && tryIt(Curve::circle(mid, axis, len(p - mid)))) return true;
            }
        } else {
            const V3 mid = s->f.o + z * dot(p - s->f.o, z);
            if (len(p - mid) > kTol && tryIt(Curve::circle(mid, z, len(p - mid)))) return true;
        }
        if (s->kind == SurfaceKind::Torus) {
            const V3 l = s->f.local(p), dir = norm(s->f.dir(l.x, l.y));
            if (len(dir) > 0.5 && tryIt(Curve::circle(s->f.o + dir * s->r, norm(cross(z, dir)), s->r2))) return true;
        }
    }
    Curve c;
    for (const Surface* s : {&a, &b}) {
        const Surface& o = s == &a ? b : a;
        if (s->flat() && (o.kind == SurfaceKind::Cylinder || o.kind == SurfaceKind::Cone) && ellipseIn(*s, o, c) && tryIt(c)) return true;
    }
    if (a.kind == SurfaceKind::Cylinder && b.kind == SurfaceKind::Cylinder && std::abs(a.r - b.r) < kTol) {
        // Pipes of one size whose axes cross meet in two ellipses.
        for (const double s : {1.0, -1.0}) {
            const V3 n = a.f.z + b.f.z * s;
            if (len(n) > 1e-9 && ellipseIn(Surface::plane(p, n), a, c) && tryIt(c)) return true;
        }
    }
    return false;
}

}  // namespace bro::cad
