// What a world's thin things are near: its bodies, and each other (thin_solve.h).
#include "thin_solve.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;
using namespace thin_detail;

namespace {

constexpr std::size_t kBoxes = 512;   // to a thread at a time
constexpr std::size_t kLeaf = 4;      // to a box of the tree they are looked for by
constexpr double kFar = 0.1;          // m: as far as what may touch is looked for
constexpr int kAhead = 12;            // substeps, at most, that what may touch is looked for ahead
constexpr double kAstray = 0.2;       // of how far a point goes by then: how far it may be from where it was going

// The nearest places of two edges: s along a-b, t along c-d.
void nearestOfEdges(D3 a, D3 b, D3 c, D3 d, double& s, double& t) {
    const D3 u = b - a, v = d - c, r = a - c;
    const double uu = dot(u, u), vv = dot(v, v), uv = dot(u, v), ur = dot(u, r), vr = dot(v, r), den = uu * vv - uv * uv;
    s = den > 1e-9 * uu * vv ? std::clamp((uv * vr - ur * vv) / den, 0.0, 1.0) : 0.5;
    t = vv > 0 ? (uv * s + vr) / vv : 0;
    if (t < 0) { t = 0; s = uu > 0 ? std::clamp(-ur / uu, 0.0, 1.0) : 0; }
    else if (t > 1) { t = 1; s = uu > 0 ? std::clamp((uv - ur) / uu, 0.0, 1.0) : 0; }
}

// The nearest place of a triangle to p, as shares of its corners.
void nearestOfFace(D3 p, D3 a, D3 b, D3 c, double out[3]) {
    const D3 ab = b - a, ac = c - a, ap = p - a, bp = p - b, cp = p - c;
    const double d1 = dot(ab, ap), d2 = dot(ac, ap), d3 = dot(ab, bp), d4 = dot(ac, bp), d5 = dot(ab, cp), d6 = dot(ac, cp);
    const auto set = [&](double x, double y, double z) { out[0] = x; out[1] = y; out[2] = z; };
    if (d1 <= 0 && d2 <= 0) return set(1, 0, 0);
    if (d3 >= 0 && d4 <= d3) return set(0, 1, 0);
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) { const double v = d1 / (d1 - d3); return set(1 - v, v, 0); }
    if (d6 >= 0 && d5 <= d6) return set(0, 0, 1);
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) { const double v = d2 / (d2 - d6); return set(1 - v, 0, v); }
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) { const double v = (d4 - d3) / (d4 - d3 + d5 - d6); return set(0, 1 - v, v); }
    const double den = 1 / (va + vb + vc);
    set(1 - vb * den - vc * den, vb * den, vc * den);
}

struct Near {
    ThinSolve* s;
    const Thin* k;
    std::int32_t o, a, b;
    std::uint64_t key;
    D3 origin, along;
    std::vector<Contact>* out;
};

// What a point or an edge met of a body's shape, as its contacts.
void met(Near& c, std::int32_t body, b3ShapeId shape, const b3PlaneResult* res, int count) {
    ThinSolve& s = *c.s;
    const Body& b = s.bodies[static_cast<std::size_t>(body)];
    const Point& a = s.pt[static_cast<std::size_t>(c.a)];
    // Held by it, it goes into it there: it does not touch it near by, nor from inside.
    bool holds = false;
    for (const Thin::Hold& g : c.k->holds) {
        if (g.body != b.slot) continue;
        holds = true;
        const double by = 4 * a.radius + 2 * c.k->edges.front().rest;
        for (std::int32_t i : {c.a, c.b}) if (i >= 0 && c.k->restDistance2(i - c.o, g.point) < by * by) return;
    }
    for (int i = 0; i < count; i++) {
        Contact p;
        p.p[0] = c.a;
        p.k[0] = 1;
        p.body = body;
        p.at = c.origin + of(res[i].point);
        p.arm = p.at - s.placeOf(b);
        p.n = of(res[i].plane.normal);
        if (holds && dot(p.n, c.origin - p.at) < 0) continue;
        p.met = true;
        p.friction = std::sqrt(static_cast<double>(b3Shape_GetFriction(shape)) * a.friction);
        p.apart = a.radius;
        if (c.b >= 0) {
            // (Its ends have looked for themselves.)
            const double u = dot(p.at - c.origin, c.along) / std::max(1e-18, dot(c.along, c.along));
            if (u < 0.02 || u > 0.98) continue;
            p.points = 2;
            p.p[1] = c.b;
            p.k[0] = 1 - u;
            p.k[1] = u;
        }
        p.key = c.key | static_cast<std::uint64_t>(b.slot) << 1 | 1;
        c.out->push_back(p);
    }
}

// (What moves is asked by itself, where it is by now: the world has it where its step took it.)
bool nearStill(b3ShapeId shape, const b3PlaneResult* res, int count, void* context) {
    auto& c = *static_cast<Near*>(context);
    if (void* u = b3Body_GetUserData(b3Shape_GetBody(shape))) {
        const std::int32_t body = c.s->bodyAt[slotOf(u)];  // (known by now: findMovers met all there are about)
        if (body >= 0 && !c.s->bodies[static_cast<std::size_t>(body)].moves) met(c, body, shape, res, count);
    }
    return true;
}

struct Movers {
    ThinSolve* s;
    std::vector<std::int32_t> list;
    bool still = false;   // and something that does not
};

bool findMovers(b3ShapeId shape, void* context) {
    auto& c = *static_cast<Movers*>(context);
    if (void* u = b3Body_GetUserData(b3Shape_GetBody(shape))) {
        const std::int32_t body = c.s->bodyOf(slotOf(u));
        if (body >= 0 && c.s->bodies[static_cast<std::size_t>(body)].moves) c.list.push_back(body);
        else c.still = true;
    }
    return true;
}

}  // namespace

b3WorldTransform ThinSolve::poseNow(const Body& b) const {
    const D3 by = turnOf(b), arm = D3{b.end.p.x, b.end.p.y, b.end.p.z} - b.center, to = placeOf(b) + arm + turnedBy(by, arm);
    b3Matrix3 axes = b3MakeMatrixFromQuat(b.end.q);
    for (b3Vec3* c : {&axes.cx, &axes.cy, &axes.cz}) *c = toB3(of(*c) + turnedBy(by, of(*c)));
    return {b3Pos{to.x, to.y, to.z}, b3NormalizeQuat(b3MakeQuatFromMatrix(&axes))};
}

void ThinSolve::nearBodies() {
    std::int32_t edge = 0;   // over all things: several of a sheet's begin at one point, and each has what presses it
    for (std::size_t q = 0; q < t.things.size(); q++) {
        const Thin* k = t.things[q].get();
        if (!k) continue;
        const std::int32_t o = base[q], edges = edge;
        edge += static_cast<std::int32_t>(k->edges.size());
        if (!k->desc.mask) continue;
        b3QueryFilter f = b3DefaultQueryFilter();
        f.categoryBits = k->desc.layers;
        f.maskBits = k->desc.mask;
        const double r = k->desc.radius;
        double mn[3] = {1e30, 1e30, 1e30}, mx[3] = {-1e30, -1e30, -1e30};
        for (std::size_t i = 0; i < k->count(); i++) {
            const D3 x = pt[static_cast<std::size_t>(o) + i].x;
            const double c[3] = {x.x, x.y, x.z};
            for (int e = 0; e < 3; e++) { mn[e] = std::min(mn[e], c[e] - 1.6 * r - 0.31); mx[e] = std::max(mx[e], c[e] + 1.6 * r + 0.31); }
        }
        if (!w.fields.empty() || !w.instanceTables.empty() || !w.structures.empty()) {
            w.ensureBridgesForAABB(mn, mx, k->desc.mask);
            if (!w.structures.empty()) w.holdStructuresForAABB(mn, mx, k->desc.mask);
        }
        // (As far as anything goes in a step, so that what its step took past it is found.)
        Movers movers{this, {}, false};
        double far = 0;
        for (const Body& b : bodies) far = std::max(far, length(b.vel) * left);
        for (const Moved& m : w.moved) if (w.bodies[m.body].alive) far = std::max(far, length(of(b3Vec3{w.bodies[m.body].linVel[0], w.bodies[m.body].linVel[1], w.bodies[m.body].linVel[2]})) * left);
        const auto lo = [&](int e) { return static_cast<float>(mn[e] - far); };
        const auto hi = [&](int e) { return static_cast<float>(mx[e] + far); };
        b3World_OverlapAABB(w.world, b3AABB{{lo(0), lo(1), lo(2)}, {hi(0), hi(1), hi(2)}}, f, findMovers, &movers);
        std::sort(movers.list.begin(), movers.list.end(), [&](std::int32_t a, std::int32_t b) { return bodies[static_cast<std::size_t>(a)].slot < bodies[static_cast<std::size_t>(b)].slot; });
        movers.list.erase(std::unique(movers.list.begin(), movers.list.end()), movers.list.end());
        // (What is led where it goes feels nothing: only what it can move is asked for.)
        const bool led = lists[q].led;
        if (led) {
            movers.still = false;
            std::erase_if(movers.list, [&](std::int32_t m) { return !(bodies[static_cast<std::size_t>(m)].mass > 0); });
        }
        if (!movers.still && movers.list.empty()) continue;
        std::vector<b3WorldTransform> pose;
        for (std::int32_t m : movers.list) pose.push_back(poseNow(bodies[static_cast<std::size_t>(m)]));
        const auto ask = [&](std::int32_t a, std::int32_t b, std::int32_t which, std::vector<Contact>& out) {
            const Point& p = pt[static_cast<std::size_t>(a)];
            const D3 along = b >= 0 ? pt[static_cast<std::size_t>(b)].x - p.x : D3{0, 1e-4 * r, 0};
            const double goes = b >= 0 ? std::max(length(p.v), length(pt[static_cast<std::size_t>(b)].v)) : length(p.v);
            Near c{this, k, o, a, b, (static_cast<std::uint64_t>(which) * 2 + (b >= 0 ? 1 : 0)) << 32, p.x, along, &out};
            const b3Pos origin{p.x.x, p.x.y, p.x.z};
            b3Capsule cap{{0, 0, 0}, toB3(along), static_cast<float>(1.5 * r + std::min(0.3, 1.5 * goes * h))};
            if (movers.still) b3World_CollideMover(w.world, origin, &cap, f, nearStill, &c);
            for (std::size_t m = 0; m < movers.list.size(); m++) {
                const Body& u = bodies[static_cast<std::size_t>(movers.list[m])];
                const D3 its = u.vel + u.dvel;
                const double nears = std::max(length(p.v - its), b >= 0 ? length(pt[static_cast<std::size_t>(b)].v - its) : 0.0);
                const double reach = 1.5 * r + std::min(0.3, 1.5 * (nears + length(u.spin + u.dspin) * u.size) * h);
                const D3 off = p.x + along * 0.5 - placeOf(u);
                if (length(off) > u.size + reach + 0.5 * length(along)) continue;
                cap.radius = static_cast<float>(reach);
                b3BodyPlaneResult res[8];
                const int n = b3Body_CollideMover(u.id, res, 8, origin, &cap, f, pose[m]);
                for (int i = 0; i < n; i++) met(c, movers.list[m], res[i].shapeId, &res[i].result, 1);
            }
        };
        gatherAll(k->count(), 32, contacts, [&](std::size_t from, std::size_t to, std::vector<Contact>& out) {
            for (std::size_t i = from; i < to; i++) if (led || !pt[static_cast<std::size_t>(o) + i].held) ask(o + static_cast<std::int32_t>(i), kNone, o + static_cast<std::int32_t>(i), out);
        });
        if (!led && left > T - 0.5 * h)
            for (const Thin::Hold& g : k->holds) ask(o + g.point, kNone, o + g.point, heldIn);
        // (What is longer between two points than it is thick can have something between them.)
        gatherAll(k->edges.size(), 64, contacts, [&](std::size_t from, std::size_t to, std::vector<Contact>& out) {
            for (std::size_t i = from; i < to; i++) {
                const Thin::Edge& e = k->edges[i];
                if (!e.cut && e.rest > 2 * r) ask(o + e.a, o + e.b, edges + static_cast<std::int32_t>(i), out);
            }
        });
    }
}

// A point that was pushed into a body is not told of its surface any more: it goes back out the way it came.
void ThinSolve::inside(const std::vector<ThinSolver::Kept>& old, const std::vector<bool>& taken) {
    for (std::size_t i = 0; i < old.size(); i++) {
        const ThinSolver::Kept& k = old[i];
        if (taken[i] || !(k.key & 1) || (k.key >> 32 & 1)) continue;
        const auto point = static_cast<std::size_t>(k.key >> 33);
        const std::int32_t body = bodyOf(static_cast<std::uint32_t>((k.key & 0xffffffffu) >> 1));
        if (point >= pt.size() || pt[point].held || body < 0) continue;
        const Body& b = bodies[static_cast<std::size_t>(body)];
        if (!b3Body_IsValid(b.id)) continue;
        const Point& p = pt[point];
        const b3Vec3 zero{0, 0, 0};
        const b3ShapeProxy proxy{&zero, 1, 0};
        const b3WorldTransform pose = poseNow(b);
        if (!b3Body_OverlapShape(b.id, b3Pos{p.x.x, p.x.y, p.x.z}, &proxy, b3DefaultQueryFilter(), pose)) continue;
        Contact c;
        c.p[0] = static_cast<std::int32_t>(point);
        c.k[0] = 1;
        c.body = body;
        c.n = of(b3RotateVector(pose.q, toB3(of(k.n))));
        const D3 at = placeOf(b) + of(b3RotateVector(pose.q, toB3(of(k.at))));
        c.at = p.x - c.n * dot(p.x - at, c.n);
        c.arm = c.at - placeOf(b);
        c.met = true;
        c.friction = p.friction;
        c.apart = p.radius;
        c.key = k.key;
        c.force = c.n * dot(of(k.force), c.n);
        contacts.push_back(c);
    }
}

// Whether each point is still near enough to where it was going when pairs were looked for.
bool ThinSolve::pairsHold() const {
    if (roam.size() != pt.size() || since >= until) return false;
    const double by = since * h, then = (since + 1) * h;
    for (std::size_t i = 0; i < pt.size(); i++) {
        const D3 off = pt[i].x - listed[i];
        const double most = roam[i] * roam[i];
        const D3 is = off - going[i] * by, will = off + pt[i].v * h - going[i] * then;
        if (dot(is, is) > most || dot(will, will) > most) return false;
    }
    return true;
}

// The parts of the thin things that can touch.
void ThinSolve::parts() {
    std::uint32_t id = 0;
    const auto add = [&](std::size_t thing, std::int32_t edge, std::int32_t a, std::int32_t b, std::int32_t c) {
        const std::int32_t o = base[thing];
        elements.push_back({o + a, o + b, o + c, static_cast<std::int32_t>(thing), edge, id, t.things[thing]->desc.radius * 1.25f, {}});
    };
    bool sheets = false;
    // Each thing's of one kind, the led ones' last; their numbers go by the things alone, so that what
    // is known of two stays theirs when a thing begins or ends to be led.
    const auto all = [&](int kind, auto many, auto each) {
        std::vector<std::uint32_t> from;
        for (const auto& k : t.things) { from.push_back(id); if (k) id += static_cast<std::uint32_t>(many(*k)); }
        const std::uint32_t next = id;
        for (const bool those : {false, true}) {
            if (those) led[kind] = elements.size();
            for (std::size_t q = 0; q < t.things.size(); q++) {
                const Thin* k = t.things[q].get();
                if (!k || lists[q].led != those) continue;
                id = from[q];
                each(q, *k);
            }
        }
        id = next;
    };
    all(0, [](const Thin& k) { return k.edges.size(); }, [&](std::size_t q, const Thin& k) {
        sheets = sheets || k.sheet();
        for (std::size_t i = 0; i < k.edges.size(); i++, id++)
            if (const Thin::Edge& e = k.edges[i]; !e.cut) add(q, static_cast<std::int32_t>(i), e.a, e.b, e.b);
    });
    // (A point meets triangles alone.)
    points = elements.size();
    all(1, [&](const Thin& k) { return sheets ? k.count() : 0; }, [&](std::size_t q, const Thin& k) {
        for (std::int32_t i = 0; i < static_cast<std::int32_t>(sheets ? k.count() : 0); i++, id++) add(q, kNone, i, i, i);
    });
    faces = elements.size();
    all(2, [](const Thin& k) { return k.desc.triangles.size() / 3; }, [&](std::size_t q, const Thin& k) {
        for (std::size_t i = 0; i < k.desc.triangles.size(); i += 3, id++) {
            const std::int32_t* c = &k.desc.triangles[i];
            add(q, static_cast<std::int32_t>(i), c[0], c[1], c[2]);
        }
    });
}

// What of the thin things may come to touch before long, as contacts still to be worked out.
void ThinSolve::pairs() {
    // (What all of them do together brings none of them nearer.)
    D3 goes;
    for (const Point& p : pt) goes += p.v;
    goes = goes * (1.0 / static_cast<double>(std::max<std::size_t>(1, pt.size())));
    double fastest = 0;
    for (const Point& p : pt) fastest = std::max(fastest, length(p.v - goes));
    until = static_cast<int>(std::clamp(kFar / std::max(1e-9, fastest * h), 2.0, static_cast<double>(kAhead)));
    since = 0;
    listed.resize(pt.size());
    going.resize(pt.size());
    roam.resize(pt.size());
    for (std::size_t i = 0; i < pt.size(); i++) {
        listed[i] = pt[i].x;
        going[i] = pt[i].v;
        roam[i] = 0.5 * static_cast<double>(pt[i].radius) + kAstray * length(pt[i].v - goes) * until * h;
    }
    couples.clear();
    if (elements.empty()) parts();
    std::vector<Element>& el = elements;
    if (el.size() < 2) return;
    const std::size_t edges = points;
    team.run((el.size() + kBoxes - 1) / kBoxes, [&](std::size_t lot) {
        for (std::size_t i = lot * kBoxes; i < std::min(el.size(), (lot + 1) * kBoxes); i++) {
            Element& e = el[i];
            e.in = {};
            for (int w = 0; w < 2; w++)
                for (std::int32_t q : {e.a, e.b, e.c}) {
                    const auto at = static_cast<std::size_t>(q);
                    e.in.take(w, pt[at].x + (going[at] - goes) * (w * until * h), e.reach + roam[at]);
                }
        }
    });
    const auto meet = [&](std::int32_t i, std::int32_t j, std::vector<Couple>& out) {
        if (i > j) std::swap(i, j);
        const Element &a = el[static_cast<std::size_t>(i)], &b = el[static_cast<std::size_t>(j)];
        const auto ui = static_cast<std::size_t>(i), uj = static_cast<std::size_t>(j);
        const bool edgeEdge = uj < edges, face = ui >= edges && ui < faces && uj >= faces;
        if (!edgeEdge && !face) return;
        if (a.in.apart(b.in)) return;
        const Thin &ka = *t.things[static_cast<std::size_t>(a.thing)], &kb = *t.things[static_cast<std::size_t>(b.thing)];
        Couple p;
        p.kind = face ? Contact::Face : Contact::Edges;
        p.own = a.thing == b.thing && !ka.sheet();
        p.apart = static_cast<double>(ka.desc.radius) + kb.desc.radius;
        if (face) {
            const std::int32_t* c = &kb.desc.triangles[static_cast<std::size_t>(b.edge)];
            const std::int32_t o = base[static_cast<std::size_t>(b.thing)];
            p.p[0] = a.a; p.p[1] = o + c[0]; p.p[2] = o + c[1]; p.p[3] = o + c[2];
        } else {
            p.p[0] = a.a; p.p[1] = a.b; p.p[2] = b.a; p.p[3] = b.b;
        }
        if (a.thing == b.thing) {
            if (!ka.desc.touchSelf) return;
            if (ka.sheet()) {
                // Neighbours, and what was made nearer than it is thick, may be as near as they were made.
                const std::int32_t o = base[static_cast<std::size_t>(a.thing)];
                double near2 = 1e30;
                for (int m = 0; m < (face ? 1 : 2); m++) {
                    for (int n = face ? 1 : 2; n < 4; n++) {
                        if (p.p[m] == p.p[n]) return;
                        near2 = std::min(near2, ka.restDistance2(p.p[m] - o, p.p[n] - o));
                    }
                }
                p.apart = std::min(p.apart, 0.7 * std::sqrt(near2));
            } else {
                // A cord cannot meet itself sooner than it can turn back (half round, as thick as it is).
                const double sa = ka.along(ka.edges[static_cast<std::size_t>(a.edge)].a), ea = sa + ka.edges[static_cast<std::size_t>(a.edge)].rest;
                const double sb = ka.along(ka.edges[static_cast<std::size_t>(b.edge)].a), eb = sb + ka.edges[static_cast<std::size_t>(b.edge)].rest;
                double gap = std::max(sb - ea, sa - eb);
                if (ka.desc.closed) gap = std::min(gap, ka.length() - (std::max(ea, eb) - std::min(sa, sb)));
                if (gap < 1.6 * p.apart) return;
            }
        } else if (!(ka.desc.layers & kb.desc.mask) || !(kb.desc.layers & ka.desc.mask)) {
            return;
        }
        p.friction = std::sqrt(ka.desc.friction * kb.desc.friction);
        p.key = static_cast<std::uint64_t>(a.id) << 32 | static_cast<std::uint64_t>(b.id) << 1;
        out.push_back(p);
    };
    // Each lot of them that lie near each other in a box, those boxes by twos in others, up to one about
    // them all: what misses a box misses all that is in it.
    struct Tree {
        std::vector<std::int32_t> order;
        std::vector<Span> box;   // box[i] about box[2 i] and box[2 i + 1]; the lots' own from `lots` on
        std::size_t lots = 1;
    };
    // (Of those from `led` on, which only the others can meet, the ones where any of the others are.)
    Span others;
    const auto grow = [&](std::size_t from, std::size_t to, bool led = false) {
        Tree tree;
        Span about;
        std::vector<std::int32_t> those;
        for (std::size_t i = from; i < to; i++) {
            if (led && others.apart(el[i].in)) continue;
            those.push_back(static_cast<std::int32_t>(i));
            about.take(el[i].in);
        }
        const D3 lo = about.lo[0];
        const double wide = std::max({1e-9, about.hi[0].x - lo.x, about.hi[0].y - lo.y, about.hi[0].z - lo.z});
        // By place: the bits of the three in turn, so that what is near in one number is near in all.
        const auto spread = [](double u) {
            auto v = static_cast<std::uint32_t>(std::clamp(u, 0.0, 1.0) * 1023);
            v = (v | v << 16) & 0x030000ff;
            v = (v | v << 8) & 0x0300f00f;
            v = (v | v << 4) & 0x030c30c3;
            return (v | v << 2) & 0x09249249;
        };
        struct Cell { std::uint32_t at; std::int32_t i; };
        std::vector<Cell> cells, sorted(those.size());
        for (const std::int32_t i : those) {
            const Span& in = el[static_cast<std::size_t>(i)].in;
            const D3 c = ((in.lo[0] + in.hi[0]) * 0.5 - lo) * (1 / wide);
            cells.push_back({spread(c.x) << 2 | spread(c.y) << 1 | spread(c.z), i});
        }
        for (int by = 0; by < 30; by += 10) {   // ten bits at a time, each keeping the order of the last
            std::size_t many[1025] = {};
            for (const Cell& c : cells) many[(c.at >> by & 1023) + 1]++;
            for (int i = 0; i < 1024; i++) many[i + 1] += many[i];
            for (const Cell& c : cells) sorted[many[c.at >> by & 1023]++] = c;
            cells.swap(sorted);
        }
        for (const Cell& c : cells) tree.order.push_back(c.i);
        while (tree.lots * kLeaf < those.size()) tree.lots *= 2;
        tree.box.resize(2 * tree.lots);
        for (std::size_t i = 0; i < cells.size(); i++) tree.box[tree.lots + i / kLeaf].take(el[static_cast<std::size_t>(cells[i].i)].in);
        for (std::size_t i = tree.lots - 1; i > 0; i--) tree.box[i].take(tree.box[2 * i]), tree.box[i].take(tree.box[2 * i + 1]);
        return tree;
    };
    // Each lot of the one with those of the other that it may touch; of one with itself, each two once.
    const auto among = [&](const Tree& one, const Tree& other) {
        const bool itself = &one == &other;
        const auto of = [](const Tree& t, std::size_t lot) { return std::pair{std::min(t.order.size(), lot * kLeaf), std::min(t.order.size(), (lot + 1) * kLeaf)}; };
        gatherAll((one.order.size() + kLeaf - 1) / kLeaf, 32, couples, [&](std::size_t first, std::size_t last, std::vector<Couple>& out) {
            for (std::size_t s = first; s < last; s++) {
                const Span& mine = one.box[one.lots + s];
                const auto [a0, a1] = of(one, s);
                struct Part { std::size_t box, to; };   // and the first lot after those in it
                Part todo[64];
                int n = 0;
                todo[n++] = {1, other.lots};
                for (std::size_t wide = 0; n > 0;) {
                    const Part p = todo[--n];
                    if ((itself && p.to <= s) || mine.apart(other.box[p.box])) continue;
                    if (p.box < other.lots) {
                        wide = other.lots >> std::bit_width(p.box);   // how many lots each half has
                        todo[n++] = {2 * p.box + 1, p.to};
                        todo[n++] = {2 * p.box, p.to - wide};
                        continue;
                    }
                    const auto [b0, b1] = of(other, p.box - other.lots);
                    const bool same = itself && p.box - other.lots == s;
                    for (std::size_t i = a0; i < a1; i++) for (std::size_t j = same ? i + 1 : b0; j < b1; j++) meet(one.order[i], other.order[j], out);
                }
            }
        });
    };
    const Tree lines = grow(0, led[0]);
    among(lines, lines);
    for (std::size_t i = 0; i < led[0]; i++) others.take(el[i].in);
    if (led[0] < edges) among(lines, grow(led[0], edges, true));
    if (faces == el.size()) return;
    const Tree dots = grow(edges, led[1]), sides = grow(faces, led[2]);
    among(dots, sides);
    if (led[2] < el.size()) among(dots, grow(led[2], el.size(), true));
    if (led[1] < faces) among(grow(led[1], faces, true), sides);
}

// Of those of the thin things with each other, the ones that can come to touch in the substep to come.
void ThinSolve::nearSelf() {
    if (!pairsHold()) pairs();
    since++;
    gatherAll(couples.size(), 1024, contacts, [&](std::size_t from, std::size_t to, std::vector<Contact>& out) { for (std::size_t q = from; q < to; q++) {
        const Couple& u = couples[q];
        Contact c;
        c.kind = u.kind;
        c.own = u.own;
        c.points = 4;
        c.apart = u.apart;
        c.friction = u.friction;
        c.key = u.key;
        std::copy(std::begin(u.p), std::end(u.p), c.p);
        const Point* p[4];
        for (int i = 0; i < 4; i++) p[i] = &pt[static_cast<std::size_t>(c.p[i])];
        // (How fast the one goes to the other: what flies along together comes no nearer.)
        const int ones = c.kind == Contact::Face ? 1 : 2;
        double goes = 0;
        for (int i = 0; i < ones; i++) for (int j = ones; j < 4; j++) goes = std::max(goes, dot(p[i]->v - p[j]->v, p[i]->v - p[j]->v));
        if (c.kind == Contact::Face) {
            double o[3];
            nearestOfFace(p[0]->x, p[1]->x, p[2]->x, p[3]->x, o);
            c.k[0] = 1; c.k[1] = -o[0]; c.k[2] = -o[1]; c.k[3] = -o[2];
        } else {
            double s, u;
            nearestOfEdges(p[0]->x, p[1]->x, p[2]->x, p[3]->x, s, u);
            c.k[0] = 1 - s; c.k[1] = s; c.k[2] = u - 1; c.k[3] = -u;
        }
        const D3 d = p[0]->x * c.k[0] + p[1]->x * c.k[1] + p[2]->x * c.k[2] + p[3]->x * c.k[3];
        const double most = 1.25 * c.apart + 3 * std::sqrt(goes) * h;
        if (dot(d, d) <= most * most) out.push_back(c);
    } });
}

// All that may touch in the substep to come, with the forces that were between those that touched before.
void ThinSolve::near() {
    using Kept = ThinSolver::Kept;
    if (!contacts.empty()) keep();
    contacts.clear();
    nearBodies();
    nearSelf();
    for (Body& b : bodies) b.seen = turnOf(b);  // (those found just now too)
    const std::vector<Kept>& old = t.kept;
    std::vector<bool> taken(old.size(), false);
    for (Contact& c : contacts) {
        // (One key may be of several places of one body: each takes the next of them.)
        auto it = std::lower_bound(old.begin(), old.end(), c.key, [](const Kept& o, std::uint64_t key) { return o.key < key; });
        while (it != old.end() && it->key == c.key && taken[static_cast<std::size_t>(it - old.begin())]) ++it;
        if (it == old.end() || it->key != c.key) continue;
        taken[static_cast<std::size_t>(it - old.begin())] = true;
        c.force = of(it->force);
        if (c.kind != Contact::Surface) {
            c.n = of(it->n);
            c.met = true;
            c.gone = it->gone;
        }
    }
    inside(old, taken);
    for (Body& b : bodies) b.touches = 0;
    first.assign(pt.size() + 1, 0);
    for (const Contact& c : contacts) {
        if (c.body >= 0) bodies[static_cast<std::size_t>(c.body)].touches++;
        for (int i = 0; i < c.points; i++) first[static_cast<std::size_t>(c.p[i]) + 1]++;
    }
    for (std::size_t i = 1; i < first.size(); i++) first[i] += first[i - 1];
    ofPoint.resize(static_cast<std::size_t>(first.back()));
    std::vector<std::int32_t> at(first.begin(), first.end() - 1);
    for (std::size_t q = 0; q < contacts.size(); q++)
        for (int i = 0; i < contacts[q].points; i++) ofPoint[static_cast<std::size_t>(at[static_cast<std::size_t>(contacts[q].p[i])]++)] = static_cast<std::int32_t>(q);
}

void ThinSolve::keep() {
    t.kept.clear();
    for (const Contact& c : contacts) {
        if (!c.gone && !(dot(c.force, c.force) > 0)) continue;
        ThinSolver::Kept k{c.key, {c.force.x, c.force.y, c.force.z}, {c.n.x, c.n.y, c.n.z}, {0, 0, 0}, c.gone};
        if (c.body >= 0) {
            const Body& b = bodies[static_cast<std::size_t>(c.body)];
            const auto in = [&](D3 v, double* to) {
                const D3 i = of(b3InvRotateVector(b.end.q, toB3(v + turnedBy(b.seen * -1.0, v))));
                to[0] = i.x; to[1] = i.y; to[2] = i.z;
            };
            in(c.n, k.n);
            in(c.arm, k.at);
        }
        t.kept.push_back(k);
    }
    std::stable_sort(t.kept.begin(), t.kept.end(), [](const auto& a, const auto& b) { return a.key < b.key; });
}

}  // namespace bro::dynamics
