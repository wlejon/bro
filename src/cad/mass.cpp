// Volume, area, centre and inertia by integrals over the exact faces, and the box.

#include "cad/check.h"
#include "util/parallel.h"

#include <exception>
#include <map>
#include <mutex>
#include <unordered_map>

namespace bro::cad {

namespace {

uint64_t pairKey(uint32_t a, uint32_t b) { return a < b ? static_cast<uint64_t>(a) << 32 | b : static_cast<uint64_t>(b) << 32 | a; }

struct Sum {
    double v = 0, a = 0;
    V3 first;
    double xx = 0, yy = 0, zz = 0, xy = 0, yz = 0, zx = 0;
    V3 middle;  // places times area
    void plus(const Sum& s) {
        v += s.v, a += s.a, first += s.first, middle += s.middle;
        xx += s.xx, yy += s.yy, zz += s.zz, xy += s.xy, yz += s.yz, zx += s.zx;
    }
    // A piece of surface at p with way out and area n.
    void add(V3 p, V3 n) {
        v += dot(p, n) / 3;
        a += len(n);
        first += V3{p.x * p.x * n.x, p.y * p.y * n.y, p.z * p.z * n.z} * 0.5;
        xx += p.x * p.x * p.x * n.x / 3;
        yy += p.y * p.y * p.y * n.y / 3;
        zz += p.z * p.z * p.z * n.z / 3;
        xy += p.x * p.x * p.y * n.x / 2;
        yz += p.y * p.y * p.z * n.y / 2;
        zx += p.z * p.z * p.x * n.z / 2;
    }
};

// Radon's points, exact to the fifth degree; the weights add up to one half.
struct Point {
    double u, v, w;
};
const std::array<Point, 7>& points() {
    static const std::array<Point, 7> p = [] {
        const double s = std::sqrt(15.0), a = (6 - s) / 21, b = (6 + s) / 21, wa = (155 - s) / 2400, wb = (155 + s) / 2400;
        return std::array<Point, 7>{Point{1.0 / 3, 1.0 / 3, 9.0 / 80}, Point{a, a, wa}, Point{1 - 2 * a, a, wa}, Point{a, 1 - 2 * a, wa},
                                    Point{b, b, wb},                   Point{1 - 2 * b, b, wb}, Point{b, 1 - 2 * b, wb}};
    }();
    return p;
}

struct Along {
    const Curve* c = nullptr;
    uint32_t from = 0;
    double t0 = 0, t1 = 0;
};

/// The centre within the outer rim of each flat face that has more than one rim.
void fillHoles(const Body& b, std::vector<V3>& middle) {
    struct Rim {
        double a = 0, x = 0, y = 0;
    };
    struct Part {
        uint32_t from, to;
        Rim r;
    };
    std::vector<std::vector<Part>> of(b.faces.size());
    // What the triangles from the frame's origin to a line of points add up to.
    const auto swept = [&](const Edge& e, const Frame& f, int n) {
        Rim r;
        const bool known = b.exact && e.exact && e.c.kind != CurveKind::Broken;
        if (!known) n = static_cast<int>(e.verts.size()) - 1;
        V3 p = f.local(known ? e.at(0) : b.x[e.verts[0]]);
        for (int i = 1; i <= n; ++i) {
            const V3 q = f.local(known ? e.at(static_cast<double>(i) / n) : b.x[e.verts[static_cast<size_t>(i)]]);
            const double a = (p.x * q.y - p.y * q.x) / 2;
            r.a += a, r.x += a * (p.x + q.x) / 3, r.y += a * (p.y + q.y) / 3;
            p = q;
        }
        return r;
    };
    for (const Edge& e : b.edges) {
        if (e.f0 == e.f1 || e.verts.size() < 2) continue;
        for (const int face : {e.f0, e.f1}) {
            if (face < 0 || !b.faces[static_cast<size_t>(face)].s->flat()) continue;
            const Frame& f = b.faces[static_cast<size_t>(face)].s->f;
            Rim r = swept(e, f, e.c.kind == CurveKind::Line ? 1 : 256);
            if (e.c.kind != CurveKind::Line) {
                // Chords are short of a curve by the square of their length, nearly: twice as many tell by how much.
                const Rim s = swept(e, f, 128);
                r.a += (r.a - s.a) / 3, r.x += (r.x - s.x) / 3, r.y += (r.y - s.y) / 3;
            }
            if (face == e.f1) r = {-r.a, -r.x, -r.y};
            of[static_cast<size_t>(face)].push_back({e.verts.front(), e.verts.back(), r});
        }
    }
    for (size_t face = 0; face < of.size(); ++face) {
        // Edges that meet are one rim.
        std::map<uint32_t, uint32_t> up;
        const auto root = [&](uint32_t v) {
            up.try_emplace(v, v);
            while (up[v] != v) v = up[v] = up[up[v]];
            return v;
        };
        for (const Part& p : of[face]) up[root(p.from)] = root(p.to);
        std::map<uint32_t, Rim> rims;
        for (const Part& p : of[face]) {
            Rim& r = rims[root(p.from)];
            r.a += p.r.a, r.x += p.r.x, r.y += p.r.y;
        }
        if (rims.size() < 2) continue;
        const Rim& r = std::max_element(rims.begin(), rims.end(), [](const auto& p, const auto& q) { return std::abs(p.second.a) < std::abs(q.second.a); })->second;
        if (std::abs(r.a) > 1e-12) middle[face] = b.faces[face].s->f.at(r.x / r.a, r.y / r.a);
    }
}

}  // namespace

Mass massOf(const Body& b) {
    Mass m;
    m.faceArea.assign(b.faces.size(), 0);
    m.faceCentre.assign(b.faces.size(), {});
    const Bounds box = b.box();
    const V3 o = (box.lo + box.hi) * 0.5;
    std::unordered_map<uint64_t, Along> along;
    if (b.exact)
        for (const Edge& e : b.edges) {
            if (e.c.kind == CurveKind::Line || e.c.kind == CurveKind::Broken) continue;
            for (size_t i = 0; i + 1 < e.verts.size(); ++i) along[pairKey(e.verts[i], e.verts[i + 1])] = {&e.c, e.verts[i], e.ts[i], e.ts[i + 1]};
        }
    const double scale = std::max(box.size(), 1e-6), little = 1e-13 * scale * scale * scale;
    // Each triangle by itself, on all cores; added up in their order, so that it is the same each time.
    const auto measured = [&](size_t t) -> Sum {
        const auto& v = b.tri[t];
        const uint32_t f = b.of[t];
        const Surface& s = *b.faces[f].s;
        const V3 q[3] = {b.x[v[0]], b.x[v[1]], b.x[v[2]]};
        const Along* side[3];
        bool curved = b.exact && !s.flat();
        for (size_t i = 0; i < 3; ++i) {
            const auto it = along.find(pairKey(v[i], v[(i + 1) % 3]));
            side[i] = it == along.end() ? nullptr : &it->second;
            curved = curved || side[i];
        }
        // On a spline the places of one triangle are looked for from its middle.
        const bool spline = curved && s.kind == SurfaceKind::Nurbs;
        const V2 mid = spline ? s.uv((q[0] + q[1] + q[2]) * (1.0 / 3)) : V2{};
        // On a spline the search begins at `near`, which is left where it ended.
        const auto place = [&](double u, double w, V2& near) {
            const double l[3] = {1 - u - w, u, w};
            V3 p = q[0] * l[0] + q[1] * l[1] + q[2] * l[2];
            if (!curved) return p;
            for (size_t i = 0; i < 3; ++i) {
                if (!side[i]) continue;
                // The bow of this side, less and less toward the others.
                const size_t j = (i + 1) % 3;
                const double at = (1 + l[j] - l[i]) / 2, k = l[i] * l[j] / std::max(at * (1 - at), 1e-12);
                const double r = side[i]->from == v[i] ? at : 1 - at;
                p += (side[i]->c->at(side[i]->t0 + (side[i]->t1 - side[i]->t0) * r) - lerp(q[i], q[j], at)) * k;
            }
            if (spline) {
                near = s.n->nearest(p, near);
                return s.n->at(near.x, near.y);
            }
            return s.flat() ? p : s.nearest(p);
        };
        const V3 flat = cross(q[1] - q[0], q[2] - q[0]);
        if (len(flat) < 1e-16) return {};
        // Over a part of the triangle, `a` one of its corners and `e` and `g` from there to the others.
        const auto over = [&](V2 a, V2 e, V2 g) {
            Sum part;
            const double share = std::abs(cross(e, g));
            for (const Point& k : points()) {
                const V2 at = a + e * k.u + g * k.v;
                V3 n = flat;
                V2 near = mid;
                const V3 p = place(at.x, at.y, near);
                if (curved) {
                    const double h = 1e-4;
                    const auto by = [&](double du, double dw) {
                        V2 here = near;
                        return place(at.x + du, at.y + dw, here);
                    };
                    n = cross((by(h, 0) - by(-h, 0)) * (0.5 / h), (by(0, h) - by(0, -h)) * (0.5 / h));
                    if (!finite(n)) n = flat;
                }
                part.add(p - o, n * (k.w * share));
                part.middle += p * (len(n) * k.w * share);
            }
            return part;
        };
        Sum one = over({0, 0}, {1, 0}, {0, 1});
        // A cone bends more and more toward its tip, where one look at a triangle is
        // not enough: in four, and those again, until they add up to the same.
        const auto finer = [&](auto&& self, V2 a, V2 e, V2 g, const Sum& whole, int deep) -> Sum {
            const V2 he = e * 0.5, hg = g * 0.5;
            const std::array<std::array<V2, 3>, 4> four{{{a, he, hg}, {a + he, he, hg}, {a + hg, he, hg}, {a + he + hg, he * -1, hg * -1}}};
            std::array<Sum, 4> part;
            Sum all4;
            for (size_t i = 0; i < 4; ++i) part[i] = over(four[i][0], four[i][1], four[i][2]), all4.plus(part[i]);
            if (deep >= 6 || std::abs(all4.v - whole.v) < little) return all4;
            Sum r;
            for (size_t i = 0; i < 4; ++i) r.plus(self(self, four[i][0], four[i][1], four[i][2], part[i], deep + 1));
            return r;
        };
        if (curved && s.kind == SurfaceKind::Cone) one = finer(finer, {0, 0}, {1, 0}, {0, 1}, one, 0);
        return one;
    };
    std::vector<Sum> each(b.tri.size());
    std::exception_ptr wrong;
    std::mutex told;
    util::parallelFor(each.size(), 32, [&](size_t t) {
        try {
            each[t] = measured(t);
        } catch (...) {
            std::lock_guard<std::mutex> lock(told);
            if (!wrong) wrong = std::current_exception();
        }
    });
    if (wrong) std::rethrow_exception(wrong);
    Sum all;
    for (size_t t = 0; t < each.size(); ++t) {
        all.plus(each[t]);
        m.faceCentre[b.of[t]] += each[t].middle;
        m.faceArea[b.of[t]] += each[t].a;
    }
    for (size_t f = 0; f < b.faces.size(); ++f)
        if (m.faceArea[f] > 0) m.faceCentre[f] = m.faceCentre[f] * (1 / m.faceArea[f]);
    m.faceMiddle = m.faceCentre;
    fillHoles(b, m.faceMiddle);
    m.volume = all.v;
    m.area = all.a;
    const V3 c = all.v > 0 ? all.first * (1 / all.v) : V3{};
    m.centre = o + c;
    const double xx = all.xx - all.v * c.x * c.x, yy = all.yy - all.v * c.y * c.y, zz = all.zz - all.v * c.z * c.z;
    m.inertia = {yy + zz, xx + zz, xx + yy, -(all.xy - all.v * c.x * c.y), -(all.yz - all.v * c.y * c.z), -(all.zx - all.v * c.z * c.x)};
    return m;
}

Mass movedMass(const Mass& of, const Motion& m) {
    Mass r = of;
    const double k = m.scale();
    r.volume *= k * k * k;
    r.area *= k * k;
    r.centre = m.point(of.centre);
    for (double& a : r.faceArea) a *= k * k;
    for (V3& p : r.faceCentre) p = m.point(p);
    for (V3& p : r.faceMiddle) p = m.point(p);
    // The tensor turned: its rows, then its columns.
    const auto& i = of.inertia;
    const V3 row[3] = {{i[0], i[3], i[5]}, {i[3], i[1], i[4]}, {i[5], i[4], i[2]}};
    const V3 rx = m.dir(row[0]), ry = m.dir(row[1]), rz = m.dir(row[2]);
    const V3 x = m.dir({rx.x, ry.x, rz.x}), y = m.dir({rx.y, ry.y, rz.y}), z = m.dir({rx.z, ry.z, rz.z});
    const double g = k * k * k;   // `dir` twice has two of its five scales
    r.inertia = {x.x * g, y.y * g, z.z * g, x.y * g, y.z * g, z.x * g};
    return r;
}

bool sameShape(const Body& a, const Body& b, double near) {
    if (a.p.size() != b.p.size() || a.faces.size() != b.faces.size() || a.tri != b.tri) return false;
    for (size_t i = 0; i < a.p.size(); ++i)
        if (!(len(a.p[i] - b.p[i]) <= near)) return false;
    return true;
}

Bounds boxOf(const Body& b) {
    Bounds r;
    if (!b.exact) return b.box();
    for (const auto& t : b.tri)
        for (const uint32_t v : t) r.add(b.x[v]);
    const V3 ways[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (const Edge& e : b.edges) {
        if (!e.c.turns()) {
            if (e.c.kind != CurveKind::Line)
                for (int i = 1; i < 64; ++i) r.add(e.at(i / 64.0));
            continue;
        }
        for (const V3& w : ways) {
            const double t = std::atan2(e.c.r2 * dot(e.c.f.y, w), e.c.r * dot(e.c.f.x, w));
            for (const double k : {t, t + kPi}) {
                const double u = turnFrom(k, e.t0);
                if (u <= e.t1) r.add(e.c.at(u));
            }
        }
    }
    // Where a ball, a tube or a spline is furthest out within a face.
    std::vector<std::vector<uint32_t>> of(b.faces.size());
    for (uint32_t t = 0; t < b.tri.size(); ++t) of[b.of[t]].push_back(t);
    // Asked only of a point that the box does not hold yet: most rounded edges have
    // theirs inside it, and to look through a face for a point is slow.
    const auto holds = [&](V3 p, V3 w) { return dot(p, w) >= dot(r.lo, w) && dot(p, w) <= dot(r.hi, w); };
    const auto held = [&](V3 p) { return holds(p, ways[0]) && holds(p, ways[1]) && holds(p, ways[2]); };
    const auto within = [&](uint32_t f, V3 p) {
        const V3 n = b.faces[f].s->normal(p);
        for (const uint32_t t : of[f]) {
            const V3 a = b.x[b.tri[t][0]], e = b.x[b.tri[t][1]] - a, g = b.x[b.tri[t][2]] - a, d = p - a, m = cross(e, g);
            if (std::abs(dot(m, n)) < 0.3 * len(m) || std::abs(dot(d, norm(m))) > 0.02 * b.faces[f].s->bend()) continue;
            const double k = dot(m, n), u = dot(cross(d, g), n) / k, v = dot(cross(e, d), n) / k;
            if (u > -1e-6 && v > -1e-6 && u + v < 1 + 1e-6) return true;
        }
        return false;
    };
    bool splined = false;
    for (uint32_t f = 0; f < b.faces.size(); ++f) {
        const Surface& s = *b.faces[f].s;
        splined = splined || s.kind == SurfaceKind::Nurbs;
        if (s.kind != SurfaceKind::Sphere && s.kind != SurfaceKind::Torus) continue;
        for (const V3& w : ways)
            for (const double sign : {1.0, -1.0}) {
                const V3 e = w * sign, side = e - s.f.z * dot(e, s.f.z);
                if (s.kind == SurfaceKind::Sphere) {
                    if (!held(s.f.o + e * s.r) && within(f, s.f.o + e * s.r)) r.add(s.f.o + e * s.r);
                } else if (len(side) > 1e-6) {
                    const V3 p = s.f.o + norm(side) * s.r + e * s.r2;
                    if (!held(p) && within(f, p)) r.add(p);
                } else if (!holds(s.f.o + e * s.r2, w)) {
                    for (const uint32_t t : of[f]) {
                        const V3 l = s.f.local(b.x[b.tri[t][0]]), p = s.f.o + norm(s.f.dir(l.x, l.y)) * s.r + e * s.r2;
                        if (!within(f, p)) continue;
                        r.add(p + w * 0);
                        // All round at this height, but only this height is new.
                        break;
                    }
                }
            }
    }
    if (splined) {
        const Skin s = skin(b, 1e-4 * b.scale());
        for (const V3& p : s.p) r.add(p);
    }
    return r;
}

}  // namespace bro::cad
