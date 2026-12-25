#include "geo/globe.h"

#include "geo/box_clip.h"
#include "geo/crs.h"
#include "geo/measure.h"

#include <algorithm>
#include <array>

namespace bro::geo {

namespace {

const std::vector<Pt> kWorld{{-180, -90}, {180, -90}, {180, 90}, {-180, 90}};

// Whether the south pole is inside: going up a meridian from it, the first edge
// that is met goes east when the inside begins there, and west when it ends.
bool holdsSouth(const Rings& rings) {
    double at = kNaN, wide = 0;  // a meridian well through some edge
    for (const auto& r : rings)
        for (size_t i = 0; i < r.size(); ++i) {
            const Pt a = r[i], b = r[(i + 1) % r.size()];
            const double dx = std::remainder(b.x - a.x, 360.0);
            if (std::fabs(a.y) >= 90 && std::fabs(b.y) >= 90) continue;
            if (std::fabs(dx) > wide) wide = std::fabs(dx), at = a.x + dx * 0.4871;
        }
    if (std::isnan(at)) return false;
    double low = kInf;
    bool west = false;
    for (const auto& r : rings)
        for (size_t i = 0; i < r.size(); ++i) {
            const Pt a = r[i], b = r[(i + 1) % r.size()];
            const double dx = std::remainder(b.x - a.x, 360.0), to = std::remainder(at - a.x, 360.0);
            if (dx == 0 || (dx > 0 ? !(to >= 0 && to < dx) : !(to <= 0 && to > dx))) continue;
            const double y = a.y + (b.y - a.y) * to / dx;
            if (y < low) low = y, west = dx < 0;
        }
    return west;
}

// Long edges at the poles and along meridians in steps, so that each is the
// shorter way between its ends.
void soften(std::vector<Pt>& r) {
    std::vector<Pt> out;
    for (size_t i = 0; i < r.size(); ++i) {
        const Pt a = r[i], b = r[(i + 1) % r.size()];
        out.push_back(a);
        const int n = static_cast<int>(std::ceil(std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y)) / 60 - 1e-9));
        for (int k = 1; k < n; ++k) out.push_back({a.x + (b.x - a.x) * k / n, a.y + (b.y - a.y) * k / n});
    }
    r = std::move(out);
}

}  // namespace

Rings foldRings(const Rings& rings) {
    if (rings.empty()) return {};
    Rings flat;
    if (holdsSouth(rings)) flat.push_back(kWorld);
    for (const auto& r : rings) {
        // Laid out without a jump, whichever way it goes around.
        std::vector<Pt> line;
        double x = std::remainder(r[0].x, 360.0);
        for (size_t i = 0; i < r.size(); ++i) {
            line.push_back({x, r[i].y});
            x += std::remainder(r[(i + 1) % r.size()].x - r[i].x, 360.0);
        }
        if (std::fabs(x - line[0].x) > 180) {  // about a pole: closed over the north one
            const double end = line[0].x + (x > line[0].x ? 360 : -360);
            line.push_back({end, r[0].y});
            line.push_back({end, 90});
            line.push_back({line[0].x, 90});
        }
        Box b;
        for (const Pt& p : line) b.add(p);
        for (const double by : {-720.0, -360.0, 0.0, 360.0, 720.0}) {
            if (b.x1 + by <= -180 || b.x0 + by >= 180) continue;
            auto& copy = flat.emplace_back(line);
            for (Pt& p : copy) p.x += by;
        }
    }
    const Rings inside = combine(flat, {}, Op::Union, Fill::Positive);
    Rings out = combine(inside, {kWorld}, Op::Intersection);
    Box b;
    for (const auto& r : out)
        for (const Pt& p : r) b.add(p);
    if (b.x1 - b.x0 > 359.99 && b.y1 - b.y0 > 179.99) {
        const Rings west = combine(out, {{{-180, -90}, {0, -90}, {0, 90}, {-180, 90}}}, Op::Intersection);
        const Rings east = combine(out, {{{0, -90}, {180, -90}, {180, 90}, {0, 90}}}, Op::Intersection);
        out = west;
        out.insert(out.end(), east.begin(), east.end());
    }
    for (auto& r : out) {
        // combine() works on a grid of up to 2e-6 degrees; what it cut at the edge of the world is on it.
        for (Pt& p : r) {
            if (std::fabs(std::fabs(p.x) - 180) < 2e-6) p.x = std::copysign(180.0, p.x);
            if (std::fabs(std::fabs(p.y) - 90) < 2e-6) p.y = std::copysign(90.0, p.y);
        }
        soften(r);
    }
    return out;
}

namespace {

// A line in pieces that do not cross the antimeridian.
void foldLine(Layer& out, std::span<const Pt> l) {
    std::vector<Pt> run;
    const auto flush = [&] {
        out.points(run);
        if (!run.empty()) out.closePart(Part::Line);
        run.clear();
    };
    for (size_t i = 0; i < l.size(); ++i) {
        const Pt p{std::remainder(l[i].x, 360.0), l[i].y};
        if (i && std::fabs(p.x - run.back().x) > 180) {
            const Pt a = run.back();
            const double edge = a.x < 0 ? -180 : 180, dx = std::remainder(p.x - a.x, 360.0);
            const double y = dx != 0 ? a.y + (p.y - a.y) * (edge - a.x) / dx : a.y;
            if (a.x != edge) run.push_back({edge, y});
            flush();
            run.push_back({-edge, y});
            if (p.x == -edge) continue;
        }
        run.push_back(p);
    }
    flush();
}

}  // namespace

Layer fold(const Layer& l) {
    if (!l.geographic()) fail("only longitudes and latitudes fold; transform the layer to 4326 first");
    Layer out = l.shell();
    for (size_t f = 0; f < l.size(); ++f) {
        for (size_t p = l.firstPart(f); p < l.endPart(f);) {
            if (l.kinds[p] == Part::Points) {
                out.copyPart(l, p++);
            } else if (l.kinds[p] == Part::Line) {
                foldLine(out, l.part(p++));
            } else {
                Rings rings;
                do {
                    const auto r = l.part(p);
                    rings.emplace_back(r.begin(), r.end());
                } while (++p < l.endPart(f) && l.kinds[p] == Part::Hole);
                nestRings(out, foldRings(rings));
            }
        }
        out.copyCells(l, f);
        out.closeFeature();
    }
    return out;
}

// ---- buffers ------------------------------------------------------------------------------

namespace {

// The globe laid flat about a place, with distances from it true.
class Around {
public:
    explicit Around(Pt c) : l0_(c.x * kRad), s0_(std::sin(c.y * kRad)), c0_(std::cos(c.y * kRad)) {}
    Pt flat(Pt p) const {
        const double l = p.x * kRad - l0_, s = std::sin(p.y * kRad), c = std::cos(p.y * kRad);
        const double x = c * std::sin(l), y = c0_ * s - s0_ * c * std::cos(l), z = s0_ * s + c0_ * c * std::cos(l);
        const double h = std::hypot(x, y), k = h > 1e-15 ? std::atan2(h, z) / h : 1;
        return {x * k * kEarth, y * k * kEarth};
    }
    Pt back(Pt q) const {
        const double x = q.x / kEarth, y = q.y / kEarth, d = std::hypot(x, y);
        if (d < 1e-15) return {l0_ * kDeg, std::asin(s0_) * kDeg};
        const double s = std::sin(d), c = std::cos(d);
        const double lat = std::asin(std::clamp(c * s0_ + y * s * c0_ / d, -1.0, 1.0));
        const double lon = l0_ + std::atan2(x * s, d * c0_ * c - y * s0_ * s);
        return {std::remainder(lon * kDeg, 360.0), lat * kDeg};
    }

private:
    double l0_, s0_, c0_;
};

// The curve on the right of rings, at a distance on the globe, laid flat.
class Beside {
public:
    Beside(const Around& a, double d, int quarter) : a_(a), d_(d), step_(kPi / 2 / std::clamp(quarter, 1, 90)) {}
    Rings curves;

    /// `r` in longitude and latitude, without edges longer than half a degree.
    void ring(const std::vector<Pt>& given) {
        std::vector<Pt> r;
        for (const Pt& p : given)
            if (r.empty() || distance(r.back(), p) > d_ * 0.005) r.push_back(p);
        while (r.size() > 1 && distance(r.back(), r.front()) <= d_ * 0.005) r.pop_back();
        if (r.size() == 1) circle(r[0]);
        if (r.size() < 2) return;
        std::vector<Pt> out;
        const size_t n = r.size();
        for (size_t i = 0; i < n; ++i) {
            const Pt v = r[i];
            const double in = towards(v, r[(i + n - 1) % n]) + kPi, go = towards(v, r[(i + 1) % n]);
            const double turn = std::remainder(go - in, 2 * kPi), from = in - kPi / 2;
            if (turn >= 0 || turn < -kPi + 1e-9) {
                const double sweep = turn >= 0 ? turn : kPi;
                const int steps = std::max(1, static_cast<int>(std::ceil(sweep / step_ - 1e-9)));
                if (sweep > 1e-9)
                    for (int k = 0; k < steps; ++k) out.push_back(at(v, from + sweep * k / steps));
                out.push_back(at(v, from + sweep));
            } else {
                out.push_back(at(v, from));
                if (turn < -1e-3) out.push_back(a_.flat(v));
                out.push_back(at(v, from + turn));
            }
        }
        curves.push_back(std::move(out));
    }
    void circle(Pt p) {
        std::vector<Pt> out;
        const int n = static_cast<int>(std::lround(2 * kPi / step_));
        for (int k = 0; k < n; ++k) out.push_back(at(p, 2 * kPi * k / n));
        curves.push_back(std::move(out));
    }

private:
    double towards(Pt a, Pt b) const { return (90 - bearing(a, b)) * kRad; }  // counterclockwise from east
    Pt at(Pt v, double angle) const { return a_.flat(destination(v, 90 - angle * kDeg, d_)); }

    const Around& a_;
    double d_, step_;
};

// Edges are straight in degrees; short ones may be taken as great circles.
std::vector<Pt> dense(std::span<const Pt> r, bool closed) {
    std::vector<Pt> out;
    for (size_t i = 0; i + (closed ? 0 : 1) < r.size(); ++i) {
        const Pt a = r[i], b = r[(i + 1) % r.size()];
        const double dx = closed && std::fabs(b.x - a.x) <= 180 ? b.x - a.x : std::remainder(b.x - a.x, 360.0);
        const int n = std::clamp(static_cast<int>(std::ceil(std::max(std::fabs(dx), std::fabs(b.y - a.y)) * 2)), 1, 1440);
        for (int k = 0; k < n; ++k) out.push_back({a.x + dx * k / n, a.y + (b.y - a.y) * k / n});
    }
    if (!closed && !r.empty()) out.push_back(r.back());
    return out;
}

Pt middleOf(const Layer& l, size_t f) {
    double x = 0, y = 0, z = 0;
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
        // By length, so that a coast in fine detail does not pull it over.
        const auto r = l.part(p);
        for (size_t i = 0; i < r.size(); ++i) {
            const double w = l.kinds[p] == Part::Points ? 1 : distance(r[i], r[(i + 1) % r.size()]) + 1e-9;
            const double c = std::cos(r[i].y * kRad);
            x += w * c * std::cos(r[i].x * kRad), y += w * c * std::sin(r[i].x * kRad), z += w * std::sin(r[i].y * kRad);
        }
    }
    if (std::hypot(x, y, z) < 1e-9) return l.box(f).middle();
    return {std::atan2(y, x) * kDeg, std::atan2(z, std::hypot(x, y)) * kDeg};
}

}  // namespace

Layer globeBuffer(const Layer& l, double metres, int quarter) {
    if (!l.geographic()) return buffer(l, metres, quarter);
    if (!std::isfinite(metres)) fail("the distance of a buffer must be a number");
    const double d = std::fabs(metres);
    Layer out = l.shell();
    for (size_t f = 0; f < l.size(); ++f) {
        if (l.firstPart(f) == l.endPart(f)) continue;
        const Around flat(middleOf(l, f));
        double far = 0;
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p)
            for (const Pt& q : l.part(p)) {
                const Pt s = flat.flat(q);
                far = std::max(far, std::hypot(s.x, s.y));
            }
        if (far + std::max(metres, 0.0) > 1.5e7) fail("a buffer reaches at most 15,000 km from the middle of its feature");
        // The polygons laid flat, where pieces cut at the antimeridian are one again.
        Rings own;
        for (const auto& r : ringsOf(l, f)) {
            auto& to = own.emplace_back(dense(r, true));
            for (Pt& p : to) p = flat.flat(p);
        }
        own = combine(own, {}, Op::Union);
        const auto globe = [&](const std::vector<Pt>& r) {
            std::vector<Pt> g;
            for (const Pt& p : r) g.push_back(flat.back(p));
            return g;
        };
        Rings result;
        if (metres == 0) result = own;
        else if (metres > 0) {
            Beside o(flat, d, quarter);
            for (const auto& r : own) o.ring(globe(r));
            for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
                if (l.kinds[p] == Part::Points) for (const Pt& q : l.part(p)) o.circle(q);
                else if (l.kinds[p] == Part::Line) {
                    std::vector<Pt> there = dense(l.part(p), false);
                    const size_t n = there.size();
                    for (size_t i = n - 1; i-- > 1;) there.push_back(Pt(there[i]));
                    o.ring(there);
                }
            }
            result = combine(o.curves, own, Op::Union, Fill::Positive);
        } else if (!own.empty()) {
            Beside o(flat, d, quarter);
            for (auto r : own) {
                std::reverse(r.begin(), r.end());
                o.ring(globe(r));
            }
            Box b;
            for (const Rings* rings : {&own, &o.curves})
                for (const auto& c : *rings)
                    for (const Pt& p : c) b.add(p);
            const double pad = std::max(b.x1 - b.x0, b.y1 - b.y0) * 0.01 + 1;
            o.curves.push_back({{b.x0 - pad, b.y0 - pad}, {b.x1 + pad, b.y0 - pad}, {b.x1 + pad, b.y1 + pad}, {b.x0 - pad, b.y1 + pad}});
            result = combine(own, combine(o.curves, {}, Op::Union, Fill::Positive), Op::Difference);
        }
        if (result.empty()) continue;
        for (auto& r : result) r = globe(r);
        nestRings(out, foldRings(result));
        if (out.kinds.size() == out.featAt.back()) continue;
        out.copyCells(l, f);
        out.closeFeature();
    }
    return out;
}

// ---- datums ----------------------------------------------------------------------------------

namespace {

enum class Datum : uint8_t { Itrf, Nad83, Etrs89, Gda94, Gda2020, Other };

Datum datumOf(int epsg) {
    const auto any = [&](std::initializer_list<int> list) { return std::find(list.begin(), list.end(), epsg) != list.end(); };
    if (any({4269, 3347, 3978, 5070, 3338, 3005, 3310}) || (epsg >= 26901 && epsg <= 26923)) return Datum::Nad83;
    if (any({4258, 2180, 3006, 2157, 3035, 3034, 2154}) || (epsg >= 25828 && epsg <= 25838)) return Datum::Etrs89;
    if (epsg == 3577 || (epsg >= 28348 && epsg <= 28358)) return Datum::Gda94;
    if (epsg >= 7846 && epsg <= 7859) return Datum::Gda2020;
    if (any({27700, 4277, 2193})) return Datum::Other;
    return Datum::Itrf;
}

// Seven parameters to ITRF2014 at a date, as Crs::shift has them: metres, seconds of
// arc (position vector) and parts per million. The published ones go the other way;
// so small, they are turned round by their signs.
std::array<double, 7> driftOf(Datum d, double year) {
    std::array<double, 7> s{};
    const auto add = [&](double sign, std::initializer_list<double> p) {
        size_t i = 0;
        for (const double v : p) s[i++] += sign * v;
    };
    switch (d) {
        case Datum::Nad83: {  // ITRF2008 to NAD83(2011), Pearson and Snay 2013, about 1997.0
            const double t = year - 1997;
            add(-1, {0.99343 + 0.00079 * t, -1.90331 - 0.00060 * t, -0.52655 - 0.00134 * t});
            s[3] = (25.91467 + 0.06667 * t) / 1000, s[4] = (9.42645 - 0.75744 * t) / 1000, s[5] = (11.59935 - 0.05133 * t) / 1000;
            s[6] = -(1.71504 - 0.10201 * t) / 1000;
            break;
        }
        case Datum::Etrs89: {  // ITRF2014 to ETRF2014, EUREF Technical Note 1
            const double t = year - 1989;
            s[3] = -0.085 * t / 1000, s[4] = -0.531 * t / 1000, s[5] = 0.770 * t / 1000;
            break;
        }
        case Datum::Gda94:  // GDA94 to GDA2020, and on with the plate
        case Datum::Gda2020: {
            if (d == Datum::Gda94) {
                add(1, {0.06155, -0.01087, -0.04019});
                s[3] = 0.0394924, s[4] = 0.0327221, s[5] = 0.0328979, s[6] = -0.009994;
            }
            const double t = year - 2020;
            s[3] += 1.50379 * t / 1000, s[4] += 1.18346 * t / 1000, s[5] += 1.20716 * t / 1000;
            break;
        }
        default: break;
    }
    return s;
}

Crs systemAt(int epsg, double year) {
    Crs c;
    if (!crsOf(epsg, c)) fail(epsg ? "EPSG:" + std::to_string(epsg) + " is not a known coordinate system" : std::string("the layer has no coordinate system: set its crs first"));
    if (!(year > 1980 && year < 2100)) fail("the date of a transformation is a year such as 2026.5");
    if (const Datum d = datumOf(epsg); d != Datum::Other && d != Datum::Itrf) c.shift = driftOf(d, year);
    return c;
}

}  // namespace

Layer reprojectAt(const Layer& l, int to, double year) {
    Layer out = l;
    reproject(out, systemAt(l.epsg, year), systemAt(to, year));
    return out;
}
Pt reprojectAt(Pt p, int from, int to, double year) { return CrsPath(systemAt(from, year), systemAt(to, year))(p); }

}  // namespace bro::geo
