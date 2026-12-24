// What the air (or what else they are in) does to the thin things: it drags on them, and what of it lies
// against a sheet has to go where the sheet goes, and round every bend of it that it runs along.
#include "thin_solve.h"

#include <algorithm>
#include <cmath>
#include <queue>
#include <vector>

namespace bro::dynamics {

using namespace thin_detail;

namespace {
constexpr double kAir = 1.2;          // kg/m^3
constexpr double kFilm = 0.005;       // m: over how much of its depth about the surface a point comes to be under water
constexpr double kLight = 50;
constexpr int kEven = 4;               // times over
constexpr double kCarry = 2;          // times its distance from the edge: how thick the air is that goes with a patch
}  // namespace

// How far each of a sheet's points is from its nearest edge, along the sheet as made: so much of what it is
// in goes with it there.
void Thin::margins() {
    const std::size_t n = count();
    inward.assign(n, 1e30);
    std::vector<std::vector<std::pair<std::int32_t, double>>> to(n);
    std::vector<int> faces(edges.size(), 0);
    std::vector<std::pair<std::pair<std::int32_t, std::int32_t>, std::size_t>> by;
    for (std::size_t i = 0; i < edges.size(); i++) {
        by.push_back({std::minmax(edges[i].a, edges[i].b), i});
        const double l = std::sqrt(restDistance2(edges[i].a, edges[i].b));
        to[static_cast<std::size_t>(edges[i].a)].push_back({edges[i].b, l});
        to[static_cast<std::size_t>(edges[i].b)].push_back({edges[i].a, l});
    }
    std::sort(by.begin(), by.end());
    for (std::size_t t = 0; t < desc.triangles.size(); t += 3)
        for (std::size_t k = 0; k < 3; k++) {
            const std::pair<std::int32_t, std::int32_t> e = std::minmax(desc.triangles[t + k], desc.triangles[t + (k + 1) % 3]);
            const auto it = std::lower_bound(by.begin(), by.end(), std::pair{e, std::size_t{0}});
            if (it != by.end() && it->first == e) faces[it->second]++;
        }
    std::priority_queue<std::pair<double, std::int32_t>, std::vector<std::pair<double, std::int32_t>>, std::greater<>> next;
    for (std::size_t i = 0; i < edges.size(); i++)
        if (faces[i] < 2) for (const std::int32_t p : {edges[i].a, edges[i].b}) inward[static_cast<std::size_t>(p)] = 0, next.push({0, p});
    while (!next.empty()) {
        const auto [d, p] = next.top();
        next.pop();
        if (d > inward[static_cast<std::size_t>(p)]) continue;
        for (const auto& [q, l] : to[static_cast<std::size_t>(p)])
            if (d + l < inward[static_cast<std::size_t>(q)]) inward[static_cast<std::size_t>(q)] = d + l, next.push({d + l, q});
    }
    for (double& d : inward) if (d > 1e29) d = length_;
}

// The air a sheet is in. It drags on each face, by how fast that goes through it. And it goes with the sheet:
// a patch of it carries what lies within about its distance from the edge; that has the patch's speed across
// it, and as it runs along it is given that of each place it comes to. So it weighs on the sheet across it
// alone, bent the more the faster it runs (a flag flaps, a sail draws).
// Each face by itself, and each point from its faces and neighbours, so all of either are done at once.
void ThinSolve::sheetAir(const Thin& k, std::size_t thing, std::size_t o) {
    const Lists& l = lists[thing];
    const auto& f = k.desc.triangles;
    const std::size_t n = k.count(), faces = f.size() / 3;
    const double half = 0.5 * k.desc.drag * h;
    about.resize(n);
    flows.resize(faces);
    each(faces, [&](std::size_t i) {
        const D3 &a = pt[o + static_cast<std::size_t>(f[3 * i])].x, &b = pt[o + static_cast<std::size_t>(f[3 * i + 1])].x, &c = pt[o + static_cast<std::size_t>(f[3 * i + 2])].x;
        flows[i].twice = cross(b - a, c - a);
        flows[i].area2 = length(flows[i].twice);
    });
    each(n, [&](std::size_t i) {
        About& p = about[i];
        p = {};
        for (std::int32_t q = l.faceAt[i]; q < l.faceAt[i + 1]; q++) {
            const Flow& by = flows[static_cast<std::size_t>(l.face[static_cast<std::size_t>(q)] / 3)];
            p.n += by.twice;
            p.area += by.area2 / 6;
        }
        p.n = p.n * (1 / std::max(1e-30, length(p.n)));
        p.w = p.runs = dot(pt[o + i].v - rounds[i].v, p.n);
    });
    // (A ripple as short as the points are apart hardly turns the air that runs over it, which would else
    // whip up all of those at once: how it runs goes by the speeds of what is about each place.)
    for (int again = 0; again < kEven; again++) {
        each(n, [&](std::size_t i) {
            About& p = about[i];
            double beside = 0;
            for (std::int32_t q = l.edgeAt[i]; q < l.edgeAt[i + 1]; q++) {
                const Lists::To& e = l.tie[static_cast<std::size_t>(q)];
                const About& other = about[static_cast<std::size_t>(e.to) - o];
                beside += again % 2 ? other.evened : other.runs;
                if (again == 0) p.bent += length(p.n - other.n) / e.tie.rest;
            }
            const int many = l.edgeAt[i + 1] - l.edgeAt[i];
            const double is = again % 2 ? p.evened : p.runs, then = many ? 0.5 * (is + beside / many) : is;
            (again % 2 ? p.runs : p.evened) = then;
        });
    }
    static_assert(kEven % 2 == 0);
    each(faces, [&](std::size_t i) {
        Flow& by = flows[i];
        by.across = by.along = by.dw = by.dl = 0;
        by.share[0] = by.share[1] = by.share[2] = 0;
        if (by.area2 < 1e-14) return;
        const std::size_t p[3] = {static_cast<std::size_t>(f[3 * i]), static_cast<std::size_t>(f[3 * i + 1]), static_cast<std::size_t>(f[3 * i + 2])};
        by.n = by.twice * (1 / by.area2);
        D3 u;
        double rho = 0;
        for (const std::size_t q : p) u += (rounds[q].v - pt[o + q].v) * (1.0 / 3), rho += rounds[q].density / 3;
        const double vn = dot(u, by.n), c = half * rho * by.area2 / 2;
        // Square on it: all of it. Along it: a little, by its skin.
        by.v = u;
        by.across = c * std::abs(vn);
        by.along = 0.02 * c * length(u);
        u = u - by.n * vn;
        // Each corner's share of what comes to it: by how far downstream of the others it lies.
        double to[3], down = 0, dw = 0, dl = 0;
        for (int e = 0; e < 3; e++) {
            const D3 side = pt[o + p[(e + 2) % 3]].x - pt[o + p[(e + 1) % 3]].x;
            to[e] = 0.5 * dot(u, cross(by.n, side));
            down += std::max(0.0, to[e]);
            dw += to[e] * about[p[e]].runs;
            dl += to[e] * k.inward[p[e]];
        }
        if (down < 1e-14) return;
        for (int e = 0; e < 3; e++) by.share[e] = std::max(0.0, to[e]) / down;
        by.dw = dw;
        by.dl = std::max(0.0, dl);
    });
    each(n, [&](std::size_t i) {
        About& a = about[i];
        Point& p = pt[o + i];
        double comes = 0, grows = 0;
        S3 drags;
        D3 by;
        for (std::int32_t q = l.faceAt[i]; q < l.faceAt[i + 1]; q++) {
            const std::int32_t at = l.face[static_cast<std::size_t>(q)];
            const Flow& face = flows[static_cast<std::size_t>(at / 3)];
            comes += face.share[at % 3] * face.dw;
            grows += face.share[at % 3] * face.dl;
            const S3 its = S3::about(face.n, face.across / 3, face.along / 3);
            by += its * face.v;
            drags += its;
        }
        p.n = a.n;
        // (In a fold there is room for no more than the fold is wide.)
        const double d = k.inward[i];
        p.dragged = kCarry * rounds[i].density * a.area * d / (1 + d * a.bent / std::max(1, l.edgeAt[i + 1] - l.edgeAt[i]));
        if (!p.held && p.dragged > 0 && a.area > 0) {
            // (Where it has not been before it had no speed across: it comes in from beyond the edge.)
            double w = a.w - h * comes / a.area - std::min(1.0, h * grows / a.area / d) * a.w;
            // (And what of it is water only now was water at rest.)
            Point before = p;
            before.x = p.x - p.v * h;
            const double was = wet(before), is = wet(p);
            if (is > was) w *= (was * this->w.sea.water.density + (1 - was) * kAir) / (is * this->w.sea.water.density + (1 - is) * kAir);
            p.flown = p.x + a.n * (h * (w + dot(rounds[i].v, a.n)));
        }
        // As much as leaves it with the speed at which it drags so.
        drags += S3{p.m, 0, 0, p.m, 0, p.m};
        a.gives = F3(drags).solve(by);
        if (!p.held) p.v += a.gives;
    });
    for (const std::int32_t i : groups[thing].hung) {
        const Point& p = pt[o + static_cast<std::size_t>(i)];
        pushBody(bodies[static_cast<std::size_t>(p.body)], p.arm, about[static_cast<std::size_t>(i)].gives * (p.m / h));
    }
}

double ThinSolve::wet(const Point& p) const {
    if (!w.sea.any()) return 0;
    return std::clamp(0.5 + (p.level - p.x.y) / (2 * std::max(kFilm, static_cast<double>(p.radius))), 0.0, 1.0);
}

ThinSolve::Round ThinSolve::round(const Thin& k, std::size_t o, std::size_t i) const {
    D3 v;
    if (!k.wind.empty()) {
        const float* a = &k.wind[k.wind.size() == 3 ? 0 : 3 * i];
        v = {a[0], a[1], a[2]};
    }
    const double in = wet(pt[o + i]), water = in * w.sea.water.density, air = (1 - in) * kAir;
    if (!(water > 0)) return {v, kAir};
    return {(v * air + pt[o + i].runs * water) * (1 / (air + water)), air + water};
}

void ThinSolve::sinks(std::vector<D3>& g) {
    if (!w.sea.any()) return;
    for (Point& p : pt) {
        const Sea::Place at = w.sea.at(p.x);
        p.level = at.height;
        p.runs = at.flow;
    }
    for (std::size_t q = 0; q < t.things.size(); q++) {
        const Thin* k = t.things[q].get();
        if (!k) continue;
        // (No more than this many times its weight: what is light shoots up no faster than the water lets it.)
        const double less = std::min(kLight, w.sea.water.density / k->desc.density);
        for (std::size_t i = 0; i < k->count(); i++) {
            const auto at = static_cast<std::size_t>(base[q]) + i;
            g[at] = g[at] * (1 - less * wet(pt[at]));
        }
    }
}

void ThinSolve::air() {
    // (What a body holds hands on to it what the air gives it.)
    const auto blown = [&](Point& p, D3 by) {
        if (!p.held) p.v += by * (1 / p.m);
        else if (p.body >= 0 && bodies[static_cast<std::size_t>(p.body)].mass > 0) pushBody(bodies[static_cast<std::size_t>(p.body)], p.arm, by * (1 / h));
    };
    for (std::size_t q = 0; q < t.things.size(); q++) {
        Thin* k = t.things[q].get();
        if (!k || lists[q].led || !(k->desc.drag > 0)) continue;
        const std::size_t o = static_cast<std::size_t>(base[q]);
        rounds.resize(k->count());
        each(k->count(), [&](std::size_t i) { rounds[i] = round(*k, o, i); });
        if (k->sheet()) { sheetAir(*k, q, o); continue; }
        const double half = 0.5 * k->desc.drag * h;
        for (const Thin::Edge& e : k->edges) {
            if (e.cut) continue;
            Point &a = pt[o + static_cast<std::size_t>(e.a)], &b = pt[o + static_cast<std::size_t>(e.b)];
            const D3 d = b.x - a.x, u = d * (1 / std::max(1e-12, length(d)));
            D3 v = (rounds[static_cast<std::size_t>(e.a)].v + rounds[static_cast<std::size_t>(e.b)].v - a.v - b.v) * 0.5;
            v = v - u * dot(v, u);
            const double rho = (rounds[static_cast<std::size_t>(e.a)].density + rounds[static_cast<std::size_t>(e.b)].density) / 2;
            const double c = half * rho * 2 * k->desc.radius * e.rest * length(v), give = (1 / a.m + 1 / b.m) / 4;
            const D3 by = v * (c / (1 + c * give) / 2);
            blown(a, by);
            blown(b, by);
        }
    }
}

}  // namespace bro::dynamics
