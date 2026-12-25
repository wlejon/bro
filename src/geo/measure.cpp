#include "geo/measure.h"

#include <algorithm>
#include <queue>

namespace bro::geo {

namespace {

struct Vec {
    double x, y, z;
};
Vec vec(Pt p) {
    const double c = std::cos(p.y * kRad);
    return {c * std::cos(p.x * kRad), c * std::sin(p.x * kRad), std::sin(p.y * kRad)};
}
Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double norm(Vec a) { return std::sqrt(dot(a, a)); }
Pt place(Vec v) { return {std::atan2(v.y, v.x) * kDeg, std::atan2(v.z, std::hypot(v.x, v.y)) * kDeg}; }

double wrap180(double d) { return d - 360 * std::floor((d + 180) / 360); }
double wrap360(double d) {
    const double r = d - 360 * std::floor(d / 360);
    return r >= 360 ? 0 : r;
}

}  // namespace

double distance(Pt a, Pt b) {
    const double sy = std::sin((b.y - a.y) * kRad / 2), sx = std::sin((b.x - a.x) * kRad / 2);
    const double h = sy * sy + std::cos(a.y * kRad) * std::cos(b.y * kRad) * sx * sx;
    return 2 * kEarth * std::asin(std::min(1.0, std::sqrt(h)));
}

double geodesic(Pt p, Pt q, double* bearingA, double* bearingB) {
    constexpr double a = 6378137.0, f = 1 / 298.257223563, b = a * (1 - f);
    const double L = wrap180(q.x - p.x) * kRad;
    const double u1 = std::atan((1 - f) * std::tan(p.y * kRad)), u2 = std::atan((1 - f) * std::tan(q.y * kRad));
    const double s1 = std::sin(u1), c1 = std::cos(u1), s2 = std::sin(u2), c2 = std::cos(u2);
    double lambda = L;
    for (int turn = 0; turn < 200; ++turn) {
        const double sl = std::sin(lambda), cl = std::cos(lambda);
        const double ss = std::hypot(c2 * sl, c1 * s2 - s1 * c2 * cl);
        if (ss == 0) break;
        const double cs = s1 * s2 + c1 * c2 * cl, sigma = std::atan2(ss, cs);
        const double sa = c1 * c2 * sl / ss, cc = 1 - sa * sa;
        const double cm = cc > 1e-15 ? cs - 2 * s1 * s2 / cc : 0;
        const double C = f / 16 * cc * (4 + f * (4 - 3 * cc));
        const double was = lambda;
        lambda = L + (1 - C) * f * sa * (sigma + C * ss * (cm + C * cs * (2 * cm * cm - 1)));
        if (std::fabs(lambda) > kPi) break;
        if (std::fabs(lambda - was) > 1e-12) continue;
        const double uu = cc * (a * a - b * b) / (b * b);
        const double A = 1 + uu / 16384 * (4096 + uu * (-768 + uu * (320 - 175 * uu)));
        const double B = uu / 1024 * (256 + uu * (-128 + uu * (74 - 47 * uu)));
        const double ds = B * ss * (cm + B / 4 * (cs * (2 * cm * cm - 1) -
                                                  B / 6 * cm * (4 * ss * ss - 3) * (4 * cm * cm - 3)));
        if (bearingA) *bearingA = wrap360(std::atan2(c2 * std::sin(lambda), c1 * s2 - s1 * c2 * std::cos(lambda)) * kDeg);
        if (bearingB) *bearingB = wrap360(std::atan2(c1 * std::sin(lambda), c1 * s2 * std::cos(lambda) - s1 * c2) * kDeg);
        return b * A * (sigma - ds);
    }
    if (bearingA) *bearingA = bearing(p, q);
    if (bearingB) *bearingB = wrap360(bearing(q, p) + 180);
    return distance(p, q);
}

double bearing(Pt a, Pt b) {
    const double d = (b.x - a.x) * kRad, ya = a.y * kRad, yb = b.y * kRad;
    return wrap360(std::atan2(std::sin(d) * std::cos(yb),
                              std::cos(ya) * std::sin(yb) - std::sin(ya) * std::cos(yb) * std::cos(d)) * kDeg);
}

Pt destination(Pt p, double bearingDeg, double metres) {
    const double d = metres / kEarth, t = bearingDeg * kRad, y = p.y * kRad;
    // By sums that keep their figures at a pole, where the bearing is that along p's meridian.
    const double up = std::sin(y) * std::cos(d) + std::cos(y) * std::sin(d) * std::cos(t);
    const double east = std::sin(t) * std::sin(d), on = std::cos(y) * std::cos(d) - std::sin(y) * std::sin(d) * std::cos(t);
    return {p.x + std::atan2(east, on) * kDeg, std::atan2(up, std::hypot(east, on)) * kDeg};
}

Pt between(Pt a, Pt b, double t) {
    const double d = distance(a, b) / kEarth;
    if (d < 1e-12) return a;
    const double s = std::sin(d), ka = std::sin((1 - t) * d) / s, kb = std::sin(t * d) / s;
    const Vec u = vec(a), v = vec(b);
    return place({ka * u.x + kb * v.x, ka * u.y + kb * v.y, ka * u.z + kb * v.z});
}

double toSegment(Pt p, Pt a, Pt b, bool geographic, Pt* at) {
    if (!geographic) {
        const double dx = b.x - a.x, dy = b.y - a.y, n = dx * dx + dy * dy;
        const double t = n > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / n, 0.0, 1.0) : 0;
        const Pt q{a.x + t * dx, a.y + t * dy};
        if (at) *at = q;
        return std::hypot(p.x - q.x, p.y - q.y);
    }
    const Vec u = vec(a), v = vec(b), w = vec(p), n = cross(u, v);
    const double nn = norm(n);
    if (nn > 1e-15) {
        // The foot of the point on the circle, if it lies between the ends.
        const Vec foot = cross(cross(n, w), n);
        if (dot(cross(u, foot), n) >= 0 && dot(cross(foot, v), n) >= 0 && norm(foot) > 1e-18) {
            const Pt q = place(foot);
            if (at) *at = q;
            return kEarth * std::fabs(std::atan2(dot(w, n) / nn, norm(cross(w, n)) / nn));
        }
    }
    const double da = distance(p, a), db = distance(p, b);
    if (at) *at = da <= db ? a : b;
    return std::min(da, db);
}

double toBox(Pt p, const Box& b, bool geographic) {
    if (!geographic) return std::hypot(std::max({b.x0 - p.x, 0.0, p.x - b.x1}), std::max({b.y0 - p.y, 0.0, p.y - b.y1}));
    const double x = b.x0 + wrap360(p.x - b.x0);
    if (x <= b.x1) return kEarth * kRad * std::max({b.y0 - p.y, 0.0, p.y - b.y1});
    double least = kInf;
    for (const double edge : {b.x0, b.x1}) {
        const double c = std::cos((p.x - edge) * kRad);
        const double foot = std::atan2(std::sin(p.y * kRad), c * std::cos(p.y * kRad)) * kDeg;
        for (const double y : {b.y0, b.y1, std::clamp(foot, b.y0, b.y1)}) least = std::min(least, distance(p, {edge, y}));
    }
    return least;
}

namespace {

double sphereArea(std::span<const Pt> r) {
    double excess = 0, turn = 0;
    for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
        const double d = wrap180(r[i].x - r[j].x) * kRad;
        const double k = std::tan(r[j].y * kRad / 2) * std::tan(r[i].y * kRad / 2);
        const double u = std::tan(r[j].y * kRad / 2) + std::tan(r[i].y * kRad / 2);
        excess += 2 * std::atan2(std::tan(d / 2) * u, 1 + k);
        turn += d;
    }
    const double a = std::fabs(excess);
    return (std::fabs(turn) > kPi ? 2 * kPi - a : a) * kEarth * kEarth;  // about a pole: what is beyond the ring
}

}  // namespace

double featureArea(const Layer& l, size_t f) {
    double sum = 0;
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
        if (l.kinds[p] < Part::Outer) continue;
        const double a = l.geographic() ? sphereArea(l.part(p)) : std::fabs(ringArea(l.part(p)));
        sum += l.kinds[p] == Part::Hole ? -a : a;
    }
    return std::max(sum, 0.0);
}

double featureLength(const Layer& l, size_t f) {
    double sum = 0;
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
        if (l.kinds[p] == Part::Points) continue;
        const auto r = l.part(p);
        for (size_t i = l.kinds[p] == Part::Line ? 1 : 0; i < r.size(); ++i) {
            const Pt a = r[i ? i - 1 : r.size() - 1], b = r[i];
            sum += l.geographic() ? distance(a, b) : std::hypot(b.x - a.x, b.y - a.y);
        }
    }
    return sum;
}

Pt featureCentroid(const Layer& l, size_t f) {
    double ax = 0, ay = 0, aw = 0, lx = 0, ly = 0, lw = 0, px = 0, py = 0, pw = 0;
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
        const auto r = l.part(p);
        for (const Pt& q : r) {
            px += q.x;
            py += q.y;
            ++pw;
        }
        if (l.kinds[p] == Part::Points) continue;
        const bool ring = l.kinds[p] >= Part::Outer;
        double x = 0, y = 0, w = 0;
        for (size_t i = ring ? 0 : 1; i < r.size(); ++i) {
            const Pt a = r[i ? i - 1 : r.size() - 1], b = r[i];
            const double k = std::hypot(b.x - a.x, b.y - a.y);
            lx += (a.x + b.x) / 2 * k;
            ly += (a.y + b.y) / 2 * k;
            lw += k;
            const double c = (a.x - r[0].x) * (b.y - r[0].y) - (b.x - r[0].x) * (a.y - r[0].y);
            x += (a.x + b.x + r[0].x) / 3 * c;
            y += (a.y + b.y + r[0].y) / 3 * c;
            w += c;
        }
        if (!ring) continue;
        const double sign = (w < 0 ? -1.0 : 1.0) * (l.kinds[p] == Part::Hole ? -1.0 : 1.0);
        ax += x * sign;
        ay += y * sign;
        aw += w * sign;
    }
    if (aw > 0) return {ax / aw, ay / aw};
    if (lw > 0) return {lx / lw, ly / lw};
    return pw > 0 ? Pt{px / pw, py / pw} : Pt{kNaN, kNaN};
}

double featureDistance(const Layer& l, size_t f, Pt p, Pt* at) {
    if (featureHolds(l, f, p)) {
        if (at) *at = p;
        return 0;
    }
    double least = kInf;
    const bool geo = l.geographic();
    for (size_t k = l.firstPart(f); k < l.endPart(f); ++k) {
        const auto r = l.part(k);
        const bool points = l.kinds[k] == Part::Points;
        for (size_t i = l.kinds[k] == Part::Line ? 1 : 0; i < r.size(); ++i) {
            Pt q;
            const double d = toSegment(p, points ? r[i] : r[i ? i - 1 : r.size() - 1], r[i], geo, &q);
            if (d >= least) continue;
            least = d;
            if (at) *at = q;
        }
    }
    return least;
}

// (The search of mapbox's polylabel: squares by what they could hold at best.)
Pt labelPoint(const Layer& l, size_t f, double* radius) {
    size_t outer = l.endPart(f);
    double most = 0;
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p)
        if (l.kinds[p] == Part::Outer)
            if (const double a = std::fabs(ringArea(l.part(p))); a > most) {
                most = a;
                outer = p;
            }
    if (radius) *radius = 0;
    if (outer == l.endPart(f)) return featureCentroid(l, f);
    Box b;
    for (const Pt& p : l.part(outer)) b.add(p);
    const double k = l.geographic() ? std::max(0.05, std::cos(b.middle().y * kRad)) : 1.0;
    std::vector<std::vector<Pt>> rings;
    for (size_t p = outer; p < l.endPart(f) && (p == outer || l.kinds[p] == Part::Hole); ++p) {
        rings.emplace_back();
        for (const Pt& q : l.part(p)) rings.back().push_back({q.x * k, q.y});
    }
    const auto room = [&](Pt p) {
        bool in = false;
        double d = kInf;
        for (const auto& r : rings) {
            in = in != ringHolds(r, p);
            for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) d = std::min(d, toSegment(p, r[j], r[i], false));
        }
        return in ? d : -d;
    };
    struct Square {
        Pt c;
        double half, d;
        double best() const { return d + half * 1.4142135623730951; }
        bool operator<(const Square& o) const { return best() < o.best(); }
    };
    const double w = (b.x1 - b.x0) * k, h = b.y1 - b.y0, side = std::min(w, h);
    Pt best = featureCentroid(l, f);
    best.x *= k;
    double far = room(best);
    std::priority_queue<Square> open;
    if (side > 0) {
        const double cell = std::max(side, std::max(w, h) / 64);
        for (double x = b.x0 * k; x < b.x1 * k; x += cell)
            for (double y = b.y0; y < b.y1; y += cell) {
                const Pt c{x + cell / 2, y + cell / 2};
                open.push({c, cell / 2, room(c)});
            }
    }
    const double enough = std::max(w, h) / 200;
    for (int turn = 0; turn < 4000 && !open.empty(); ++turn) {
        const Square s = open.top();
        open.pop();
        if (s.d > far) {
            far = s.d;
            best = s.c;
        }
        if (s.best() - far <= enough) break;
        const double q = s.half / 2;
        for (const Pt c : {Pt{s.c.x - q, s.c.y - q}, Pt{s.c.x + q, s.c.y - q}, Pt{s.c.x - q, s.c.y + q}, Pt{s.c.x + q, s.c.y + q}})
            open.push({c, q, room(c)});
    }
    if (radius) *radius = std::max(far, 0.0);
    return {best.x / k, best.y};
}

}  // namespace bro::geo
