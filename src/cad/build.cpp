// Outlines, and solids extruded and turned from them.

#include "cad/build.h"

#include "cad/build_parts.h"

namespace bro::cad {

// ---- outlines ------------------------------------------------------------------------

Seg Seg::line(V2 a, V2 b, std::string name) {
    Seg s;
    s.a = a;
    s.b = b;
    s.name = std::move(name);
    return s;
}
Seg Seg::arc(V2 a, V2 b, V2 c, bool ccw, std::string name) {
    Seg s = line(a, b, std::move(name));
    s.kind = Arc;
    s.c = c;
    const double from = std::atan2(a.y - c.y, a.x - c.x), to = std::atan2(b.y - c.y, b.x - c.x);
    s.sweep = ccw ? turnFrom(to - from, 0) : turnFrom(to - from, 0) - kTau;
    if (std::abs(s.sweep) < 1e-9 || std::abs(s.sweep) > kTau - 1e-9) s.sweep = ccw ? kTau : -kTau;
    return s;
}
Seg Seg::circle(V2 c, double r, std::string name) {
    Seg s = line({c.x + r, c.y}, {c.x + r, c.y}, std::move(name));
    s.kind = Arc;
    s.c = c;
    s.sweep = kTau;
    return s;
}
Seg Seg::spline(const std::vector<V2>& through, std::string name) {
    std::vector<V3> pts;
    for (const V2& p : through) pts.push_back({p.x, p.y, 0});
    Seg s = line(through.front(), through.back(), std::move(name));
    s.kind = Spline;
    s.n = std::make_shared<const NurbsCurve>(NurbsCurve::through(pts));
    return s;
}

V2 Seg::at(double t) const {
    if (kind == Line) return a * (1 - t) + b * t;
    if (kind == Spline) {
        const V3 p = n->at(n->from() + (n->to() - n->from()) * t);
        return {p.x, p.y};
    }
    if (t == 0) return a;
    if (t == 1) return b;
    const double from = std::atan2(a.y - c.y, a.x - c.x) + sweep * t, r = radius();
    return {c.x + r * std::cos(from), c.y + r * std::sin(from)};
}

V2 Seg::direction(double t) const {
    if (kind == Line) return norm(b - a);
    if (kind == Spline) {
        V3 d;
        n->at(n->from() + (n->to() - n->from()) * t, &d);
        return norm(V2{d.x, d.y});
    }
    const V2 r = at(t) - c;
    return norm(sweep > 0 ? V2{-r.y, r.x} : V2{r.y, -r.x});
}

Seg Seg::reversed() const {
    Seg s = *this;
    std::swap(s.a, s.b);
    s.sweep = -sweep;
    if (n) {
        NurbsCurve k = *n;
        std::reverse(k.points.begin(), k.points.end());
        std::reverse(k.weights.begin(), k.weights.end());
        const double sum = k.knots.front() + k.knots.back();
        std::reverse(k.knots.begin(), k.knots.end());
        for (double& v : k.knots) v = sum - v;
        s.n = std::make_shared<const NurbsCurve>(std::move(k));
    }
    return s;
}

Seg Seg::moved(V2 o, V2 x, V2 y) const {
    const auto to = [&](V2 p) { return o + x * p.x + y * p.y; };
    Seg s = *this;
    s.a = to(a);
    s.b = to(b);
    s.c = to(c);
    if (cross(x, y) < 0) s.sweep = -sweep;
    if (n) {
        NurbsCurve k = *n;
        for (V3& p : k.points) {
            const V2 q = to({p.x, p.y});
            p = {q.x, q.y, 0};
        }
        s.n = std::make_shared<const NurbsCurve>(std::move(k));
    }
    return s;
}

namespace {

double ringArea(const Ring& r) {
    double s = 0;
    for (const Seg& g : r) {
        if (g.kind == Seg::Spline) {
            V2 last = g.a;
            for (int i = 1; i <= 64; ++i) {
                const V2 p = i == 64 ? g.b : g.at(i / 64.0);
                s += cross(last, p) / 2;
                last = p;
            }
            continue;
        }
        s += cross(g.a, g.b) / 2;
        if (g.kind == Seg::Arc) {
            // About the arc's own middle, so that a circle far off is no worse.
            const double rr = g.radius() * g.radius();
            s += rr * (g.sweep - std::sin(g.sweep)) / 2;
        }
    }
    return s;
}

std::vector<V2> sampled(const Ring& r) {
    std::vector<V2> q;
    for (const Seg& g : r) {
        const int n = g.kind == Seg::Line ? 1 : 24;
        for (int i = 0; i < n; ++i) q.push_back(g.at(static_cast<double>(i) / n));
    }
    return q;
}

}  // namespace

void Profile::tidy() {
    if (rings.empty()) fail("the outline is empty");
    std::vector<std::vector<V2>> poly;
    for (Ring& r : rings) {
        if (r.empty()) fail("the outline has an empty ring");
        for (size_t i = 0; i < r.size(); ++i) {
            Seg &g = r[i], &next = r[(i + 1) % r.size()];
            if (len(g.b - next.a) > 1e-5) {
                fail("the outline does not close: a piece ends at " + std::to_string(g.b.x) + ", " + std::to_string(g.b.y) + " and the next begins at " +
                     std::to_string(next.a.x) + ", " + std::to_string(next.a.y));
            }
            if (g.kind == Seg::Arc && g.radius() < kTol) fail("the outline has an arc of no radius");
            if (g.kind == Seg::Line && len(g.b - g.a) < kTol) fail("the outline has a line of no length");
        }
        poly.push_back(sampled(r));
    }
    for (size_t i = 0; i < rings.size(); ++i) {
        int deep = 0;
        const V2 p = poly[i][0];
        for (size_t j = 0; j < rings.size(); ++j) {
            if (j == i) continue;
            bool in = false;
            const auto& q = poly[j];
            for (size_t k = 0, l = q.size() - 1; k < q.size(); l = k++)
                if ((q[k].y > p.y) != (q[l].y > p.y) && p.x < (q[l].x - q[k].x) * (p.y - q[k].y) / (q[l].y - q[k].y) + q[k].x) in = !in;
            deep += in;
        }
        const double a = ringArea(rings[i]);
        if (std::abs(a) < 1e-12) fail("the outline has a ring that holds nothing");
        if ((a > 0) == (deep % 2 == 0)) continue;
        std::reverse(rings[i].begin(), rings[i].end());
        for (Seg& g : rings[i]) g = g.reversed();
    }
}

double Profile::area() const {
    double s = 0;
    for (const Ring& r : rings) s += ringArea(r);
    return s;
}

// ---- what the makers share -----------------------------------------------------------

std::vector<double> stations(double a, double b, double phase) {
    std::vector<double> r{a};
    const double dir = b >= a ? 1 : -1;
    if (dir > 0) {
        for (double k = std::floor((a + phase) / kStep) + 1; k * kStep - phase < b - 1e-6; ++k)
            if (k * kStep - phase > a + 1e-6) r.push_back(k * kStep - phase);
    } else {
        for (double k = std::ceil((a + phase) / kStep) - 1; k * kStep - phase > b + 1e-6; --k)
            if (k * kStep - phase < a - 1e-6) r.push_back(k * kStep - phase);
    }
    r.push_back(b);
    return r;
}

double phaseOf(V3 x, V3 axis) {
    const Frame f = Frame::axis({}, axis);
    return std::atan2(dot(x, f.y), dot(x, f.x));
}

std::vector<Dot> dotsOf(const Ring& ring, const double* phase) {
    std::vector<Dot> r;
    for (size_t s = 0; s < ring.size(); ++s) {
        const Seg& g = ring[s];
        if (g.kind == Seg::Line) {
            r.push_back({g.a, s});
        } else if (g.kind == Seg::Spline) {
            const int n = 8 * std::max(1, static_cast<int>(g.n->points.size()) - g.n->degree);
            for (int i = 0; i < n; ++i) r.push_back({i ? g.at(static_cast<double>(i) / n) : g.a, s});
        } else {
            const double rad = g.radius();
            const auto at = [&](double t) { return V2{g.c.x + rad * std::cos(t), g.c.y + rad * std::sin(t)}; };
            const double from = std::atan2(g.a.y - g.c.y, g.a.x - g.c.x);
            if (ring.size() == 1) {
                // A circle begins where facets are counted from, so that one like it
                // has the same facets.
                const double b = phase ? -*phase : 0;
                for (int i = 0; i < kTurn; ++i) r.push_back({at(b + (g.sweep > 0 ? 1 : -1) * i * kStep), s});
            } else if (phase) {
                const auto t = stations(from, from + g.sweep, *phase);
                for (size_t i = 0; i + 1 < t.size(); ++i) r.push_back({i ? at(t[i]) : g.a, s});
            } else {
                const int n = std::max(1, static_cast<int>(std::ceil(std::abs(g.sweep) / kStep - 1e-6)));
                for (int i = 0; i < n; ++i) r.push_back({i ? at(from + g.sweep * i / n) : g.a, s});
            }
        }
    }
    return r;
}

Side straightSide(const Seg& g, const Frame& at, double from, double length) {
    const V3 o = at.o + at.z * from;
    const auto up = [&](V2 p) { return o + at.dir(p.x, p.y); };
    if (g.kind == Seg::Line) {
        const V2 d = norm(g.b - g.a);
        return {Surface::plane(up(g.a), at.dir(d.y, -d.x)), 1};
    }
    if (g.kind == Seg::Arc) return {Surface::cylinder(up(g.c), at.z, g.radius()), g.sweep > 0 ? 1 : -1};
    NurbsCurve c = *g.n;
    for (V3& p : c.points) p = up({p.x, p.y});
    return {Surface::nurbs(NurbsSurface::extruded(c, at.z * length)), 1};
}

Side turnedSide(const Seg& g, const Frame& axis, double from, double sweep) {
    const auto mid = [&](double z) { return axis.o + axis.z * z; };
    if (g.kind == Seg::Line) {
        const V2 d = g.b - g.a;
        const double l = len(d);
        if (std::abs(d.x) < 1e-9 * l) return {Surface::cylinder(mid(0), axis.z, (g.a.x + g.b.x) / 2), d.y > 0 ? 1 : -1};
        if (std::abs(d.y) < 1e-9 * l) return {Surface::plane(mid(g.a.y), d.x > 0 ? -axis.z : axis.z), 1};
        return {Surface::cone(mid(g.a.y), axis.z, g.a.x, std::atan(d.x / d.y)), d.y > 0 ? 1 : -1};
    }
    if (g.kind == Seg::Arc) {
        const int sense = g.sweep > 0 ? 1 : -1;
        if (std::abs(g.c.x) < kTol) return {Surface::sphere(mid(g.c.y), g.radius(), axis.z), sense};
        return {Surface::torus(mid(g.c.y), axis.z, g.c.x, g.radius()), sense};
    }
    NurbsCurve c = *g.n;
    const V3 x = turned(axis.x, axis.z, from);
    for (V3& p : c.points) p = axis.o + x * p.x + axis.z * p.y;
    return {Surface::nurbs(NurbsSurface::revolved(c, axis.o, axis.z, sweep)), -1};
}

std::string sideTag(const Seg& g) { return g.name.empty() ? ":side" : ":side:" + g.name; }

// ---- extruded ------------------------------------------------------------------------

Body extrude(Profile p, const Frame& at, double from, double to) {
    if (from > to) std::swap(from, to);
    if (!(to - from > kTol)) fail("extrude: the depth is nothing");
    p.tidy();
    Maker m;
    const double phase = phaseOf(at.x, at.z);
    std::vector<std::vector<uint32_t>> low, high;
    for (const Ring& ring : p.rings) {
        std::vector<uint32_t> side;
        for (const Seg& g : ring) {
            Side s = straightSide(g, at, from, to - from);
            side.push_back(m.face(std::move(s.s), s.sense, sideTag(g)));
        }
        const auto dots = dotsOf(ring, &phase);
        std::vector<uint32_t> a, b;
        for (const Dot& d : dots) {
            a.push_back(m.vert(at.at(d.p.x, d.p.y, from)));
            b.push_back(m.vert(at.at(d.p.x, d.p.y, to)));
        }
        for (size_t i = 0; i < dots.size(); ++i) {
            const size_t j = (i + 1) % dots.size();
            m.quad(a[i], a[j], b[j], b[i], side[dots[i].seg]);
        }
        low.push_back(std::move(a));
        high.push_back(std::move(b));
    }
    m.flat(low, -at.z, m.face(Surface::plane(at.at(0, 0, from), -at.z), 1, ":bottom"));
    m.flat(high, at.z, m.face(Surface::plane(at.at(0, 0, to), at.z), 1, ":top"));
    return m.done("extrude");
}

// ---- turned --------------------------------------------------------------------------

Body revolve(Profile p, const Frame& at, V2 axisAt, V2 axisDir, double from, double to) {
    if (len(axisDir) < 1e-12) fail("revolve: the axis has no direction");
    p.tidy();
    V2 d = norm(axisDir), e{d.y, -d.x};
    double lo = kInf, hi = -kInf;
    for (const Ring& r : p.rings)
        for (const Dot& q : dotsOf(r, nullptr)) {
            const double x = dot(q.p - axisAt, e);
            lo = std::min(lo, x);
            hi = std::max(hi, x);
        }
    if (lo < -1e-5 && hi > 1e-5) fail("revolve: the outline crosses the axis");
    if (hi <= 1e-5) {
        d = d * -1;
        e = e * -1;
        const double f = from;
        from = -to;
        to = -f;
    }
    // The outline as distance from the axis and place along it.
    for (Ring& r : p.rings)
        for (Seg& g : r) {
            g = g.moved({-dot(axisAt, e), -dot(axisAt, d)}, {e.x, d.x}, {e.y, d.y});
            for (V2* q : {&g.a, &g.b})
                if (std::abs(q->x) < 1e-5) q->x = 0;
        }
    Frame ax;
    ax.o = at.at(axisAt.x, axisAt.y);
    ax.z = at.dir(d.x, d.y);
    ax.x = at.dir(e.x, e.y);
    ax.y = cross(ax.z, ax.x);
    const double turn = std::abs(to - from);
    if (turn < 1e-9) fail("revolve: the angle is nothing");
    const bool whole = turn > kTau - 1e-9;
    const double phase = phaseOf(ax.x, ax.z);
    if (from > to) std::swap(from, to);
    std::vector<double> angle;
    if (whole)
        for (int i = 0; i < kTurn; ++i) angle.push_back(i * kStep - phase);
    else
        angle = stations(from, to, phase);

    Maker m;
    std::vector<std::vector<uint32_t>> first, last;
    for (const Ring& ring : p.rings) {
        std::vector<uint32_t> side;
        for (const Seg& g : ring) {
            Side s = turnedSide(g, ax, angle.front(), whole ? kTau : to - from);
            side.push_back(m.face(std::move(s.s), s.sense, sideTag(g)));
        }
        const double flat = 0;
        const auto dots = dotsOf(ring, &flat);
        std::vector<std::vector<uint32_t>> at_(dots.size());
        for (size_t j = 0; j < dots.size(); ++j) {
            const V2 q = dots[j].p;
            if (q.x < 1e-7) {
                at_[j].assign(angle.size(), m.vert(ax.o + ax.z * q.y));
                continue;
            }
            for (const double t : angle) at_[j].push_back(m.vert(ax.at(q.x * std::cos(t), q.x * std::sin(t), q.y)));
        }
        const size_t n = angle.size(), spans = whole ? n : n - 1;
        for (size_t j = 0; j < dots.size(); ++j) {
            const auto &a = at_[j], &b = at_[(j + 1) % dots.size()];
            for (size_t i = 0; i < spans; ++i) {
                const size_t k = (i + 1) % n;
                m.quad(a[i], a[k], b[k], b[i], side[dots[j].seg]);
            }
        }
        std::vector<uint32_t> f, l;
        for (const auto& a : at_) f.push_back(a.front()), l.push_back(a.back());
        first.push_back(std::move(f));
        last.push_back(std::move(l));
    }
    if (!whole) {
        const V3 n0 = turned(-ax.y, ax.z, from), n1 = turned(ax.y, ax.z, to);
        m.flat(first, n0, m.face(Surface::plane(ax.o, n0), 1, ":start"));
        m.flat(last, n1, m.face(Surface::plane(ax.o, n1), 1, ":end"));
    }
    return m.done("revolve");
}

Body box(V3 lo, V3 hi) {
    Profile p;
    p.rings.push_back({Seg::line({lo.x, lo.y}, {hi.x, lo.y}, "front"), Seg::line({hi.x, lo.y}, {hi.x, hi.y}, "right"), Seg::line({hi.x, hi.y}, {lo.x, hi.y}, "back"),
                       Seg::line({lo.x, hi.y}, {lo.x, lo.y}, "left")});
    return extrude(std::move(p), Frame{}, lo.z, hi.z);
}

Body ball(V3 o, double r) {
    Profile p;
    p.rings.push_back({Seg::arc({0, -r}, {0, r}, {0, 0}, true), Seg::line({0, r}, {0, -r})});
    Frame f;
    f.o = o;
    f.y = {0, 0, 1};
    f.z = {0, -1, 0};
    return revolve(std::move(p), f, {0, 0}, {0, 1}, 0, kTau);
}

}  // namespace bro::cad
