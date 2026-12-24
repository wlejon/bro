// A step of a world's thin things (thin.h), after its bodies have moved: they go over the same
// time in many substeps, the bodies' places in between known from where they ended and how fast.
//
// Each substep: where everything would go by itself, then, a few times over, each cord, each
// sheet's points and each pressed body moved to where the forces on it balance with what its
// own weight resists, the rest as it is. Everything goes in the order it was made, on one
// thread, in doubles: the same on every machine.
#include "thin_solve.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;
using namespace thin_detail;

namespace {

constexpr double kAir = 1.2;          // kg/m^3
constexpr double kBackOut = 0.05;     // of what they are apart: how far out something is let in a substep that began inside
constexpr std::size_t kLot = 200;     // edges or contacts to a thread at a time
constexpr std::size_t kFew = 256;     // points fewer than which are one thread's
constexpr int kThreads = 8;           // at most: a sheet has no more to share out
constexpr double kShare = 0.06;        // of what a substep's first pass moves a sheet: less than that is settled
constexpr int kTimes = 20;            // over each substep's blocks, at most
constexpr double kStill = 3e-5;       // of its radius: a point that moves less in one has settled (at 1e-4 folds stay standing)
constexpr double kFastest = 300;      // m/s
constexpr double kFirm = 10;          // times what a point resists: how firm its contacts and a sheet's edges are
constexpr double kLoad = 1;           // times what a load resists: how firm what presses because of it is, all of it together
constexpr double kLoadMost = 8;       // times what its points resist: and no firmer than that (from 20 on what is caught under a load throws it)
constexpr double kTaut = 1;           // of the pull times an edge's length over its radius twice: how firm what it presses is
constexpr double kHard = 1e4;         // times what the heaviest on a cord resists: how it resists being longer

}  // namespace

std::int32_t ThinSolve::bodyOf(std::uint32_t slot) {
    if (slot >= w.bodies.size()) return kNone;
    if (bodyAt.size() < w.bodies.size()) bodyAt.resize(w.bodies.size(), kNone);
    std::int32_t& at = bodyAt[slot];
    if (at != kNone) return at;
    at = static_cast<std::int32_t>(bodies.size());
    Body b;
    b.slot = slot;
    const BodyRec& r = w.bodies[slot];
    if (r.alive && b3Body_IsValid(r.id)) {
        b.id = r.id;
        b.end = b3Body_GetTransform(r.id);
        const b3AABB box = b3Body_ComputeAABB(r.id);
        for (int e = 0; e < 8; e++) {
            const D3 c{e & 1 ? box.upperBound.x : box.lowerBound.x, e & 2 ? box.upperBound.y : box.lowerBound.y, e & 4 ? box.upperBound.z : box.lowerBound.z};
            b.size = std::max(b.size, length(c - b.center));
        }
        const b3Pos c = b3Body_GetWorldCenter(r.id);
        b.center = {c.x, c.y, c.z};
        if (b3Body_GetType(r.id) != b3_staticBody) {
            b.vel = of(b3Body_GetLinearVelocity(r.id));
            b.spin = of(b3Body_GetAngularVelocity(r.id));
        }
        b.moves = b3Body_GetType(r.id) == b3_dynamicBody || dot(b.vel, b.vel) + dot(b.spin, b.spin) > 0;
        const float m = b3Body_GetMass(r.id);
        if (b3Body_GetType(r.id) == b3_dynamicBody && m > 0) {
            b.mass = static_cast<double>(m);
            const b3Matrix3 i = b3Body_GetWorldInverseRotationalInertia(r.id);
            b.invInertia = {i.cx.x, i.cy.x, i.cz.x, i.cy.y, i.cz.y, i.cz.z};
            b.inertia = b.invInertia.inverse();
            if (!std::isfinite(b.inertia.xx) || !std::isfinite(b.inertia.yy) || !std::isfinite(b.inertia.zz)) {
                b.invInertia = {};  // (one that does not turn)
                b.inertia = {1e12, 0, 0, 1e12, 0, 1e12};
            }
        }
    }
    bodies.push_back(b);
    return at;
}

void ThinSolve::gather() {
    for (const auto& k : t.things) {
        base.push_back(static_cast<std::int32_t>(pt.size()));
        if (!k) continue;
        const std::size_t o = pt.size(), n = k->count();
        pt.resize(o + n);
        for (std::size_t i = 0; i < n; i++) {
            Point& p = pt[o + i];
            p.x = p.p = of(&k->x[3 * i]);
            p.v = p.last = of(&k->v[3 * i]);
            p.m = 1 / k->w[i];
            p.radius = k->desc.radius;
            p.friction = k->desc.friction;
        }
        for (Thin::Hold& g : k->holds) {
            Point& p = pt[o + static_cast<std::size_t>(g.point)];
            p.held = true;
            if (g.body == kWorld) {
                p.from = of(g.from);
                p.at = of(g.at);
                for (int e = 0; e < 3; e++) g.from[e] = g.at[e];
            } else {
                p.body = bodyOf(g.body);
                const Body& b = bodies[static_cast<std::size_t>(p.body)];
                if (b3Body_IsValid(b.id)) {
                    const b3Pos c = b3Body_GetWorldPoint(b.id, toB3(of(g.at)));
                    p.r = D3{c.x, c.y, c.z} - b.center;
                }
            }
        }
    }
    lists.resize(t.things.size());
    for (std::size_t q = 0; q < t.things.size(); q++) {
        const Thin* k = t.things[q].get();
        if (!k) continue;
        Lists& l = lists[q];
        if ((l.led = k->led())) continue;
        // Which of `n` each point is in, by point.
        const auto by = [&](std::size_t n, int most, auto point, std::vector<std::int32_t>& of, std::vector<std::int32_t>& at) {
            at.assign(k->count() + 1, 0);
            for (std::size_t i = 0; i < n; i++) for (int e = 0; e < most; e++) if (const std::int32_t p = point(i, e); p >= 0) at[static_cast<std::size_t>(p) + 1]++;
            for (std::size_t i = 1; i < at.size(); i++) at[i] += at[i - 1];
            of.resize(static_cast<std::size_t>(at.back()));
            std::vector<std::int32_t> next(at.begin(), at.end() - 1);
            for (std::size_t i = 0; i < n; i++)
                for (int e = 0; e < most; e++)
                    if (const std::int32_t p = point(i, e); p >= 0) of[static_cast<std::size_t>(next[static_cast<std::size_t>(p)]++)] = static_cast<std::int32_t>(4 * i) + e;
        };
        by(k->edges.size(), 2, [&](std::size_t i, int e) { return e ? k->edges[i].b : k->edges[i].a; }, l.edge, l.edgeAt);
        by(k->bends.size(), 4, [&](std::size_t i, int e) { return k->bends[i].p[e]; }, l.bend, l.bendAt);
        l.tiedAt.assign(1, 0);
        for (std::size_t i = 0; i < k->count(); i++) {
            const auto from = l.tied.end() - l.tied.begin();
            if (k->sheet()) {
                for (std::int32_t e = l.edgeAt[i]; e < l.edgeAt[i + 1]; e++) {
                    const Thin::Edge& g = k->edges[static_cast<std::size_t>(l.edge[static_cast<std::size_t>(e)] / 4)];
                    for (const std::int32_t p : {g.a, g.b}) l.tied.push_back(p);
                }
                for (std::int32_t e = l.bendAt[i]; e < l.bendAt[i + 1]; e++)
                    for (const std::int32_t p : k->bends[static_cast<std::size_t>(l.bend[static_cast<std::size_t>(e)] / 4)].p) if (p >= 0) l.tied.push_back(p);
                std::sort(l.tied.begin() + from, l.tied.end());
                l.tied.erase(std::unique(l.tied.begin() + from, l.tied.end()), l.tied.end());
            }
            l.tiedAt.push_back(static_cast<std::int32_t>(l.tied.size()));
        }
    }
    for (const ThinSolver::Carry& c : t.carried) {
        const std::int32_t i = bodyOf(c.body);
        if (i < 0) continue;
        Body& b = bodies[static_cast<std::size_t>(i)];
        b.force = of(c.force);
        b.torque = of(c.torque);
        if (!(b.mass > 0)) continue;
        // It came by its speed over the whole step, not at its start.
        b.gain = b.vel - D3{c.vel[0], c.vel[1], c.vel[2]};
        b.whirl = b.spin - D3{c.spin[0], c.spin[1], c.spin[2]};
        b.dvel = b.gain * -1.0;
        b.dspin = b.whirl * -1.0;
        b.off = b.gain * (T / 2);
        b.turn = b.whirl * (T / 2);
    }
}

S3 ThinSolve::massOf(const Point& p) const {
    const double hh = 1 / (h * h);
    if (!p.held) return S3::about({1, 0, 0}, p.m * hh, p.m * hh);
    const Body& b = bodies[static_cast<std::size_t>(p.body)];
    const auto goes = [&](D3 e) { return e * (1 / b.mass) + cross(b.invInertia * cross(p.arm, e), p.arm); };
    const D3 x = goes({1, 0, 0}), y = goes({0, 1, 0}), z = goes({0, 0, 1});
    return S3{x.x, y.x, z.x, y.y, z.y, z.z}.inverse() * hh;
}

// A held point to where its body has it.
void ThinSolve::carry(Point& p) {
    const Body& b = bodies[static_cast<std::size_t>(p.body)];
    p.arm = p.r + turnedBy(turnOf(b), p.r);
    p.x = placeOf(b) + p.arm;
}

void ThinSolve::pushBody(Body& b, D3 r, D3 force) {
    const D3 by = force * h, lin = by * (1 / b.mass), ang = b.invInertia * cross(r, by);
    b.dvel += lin;
    b.dspin += ang;
    b.off += lin * h;
    b.turn += ang * h;
    b.push += by;
    b.twist += cross(r, by);
}

// How each contact lies as the substep begins, and how stiffly it is worked out.
void ThinSolve::touch() {
    const double hh = 1 / (h * h);
    std::vector<double> firm(pt.size());
    for (std::size_t i = 0; i < pt.size(); i++) firm[i] = pt[i].held && pt[i].body < 0 ? 0 : kFirm * pt[i].m * hh;
    for (std::size_t q = 0; q < t.things.size(); q++) {
        // (A cord's points are worked out together, a sheet's in turn: there what presses far more firmly
        // than a point resists throws the first it comes to, that pulls, and the pull makes it firmer yet.)
        if (!t.things[q] || t.things[q]->sheet()) continue;
        for (const Thin::Edge& e : t.things[q]->edges) {
            if (e.cut || !(e.now > 0)) continue;
            // (What a pull presses with grows as it does: this way it is as deep, a few hundredths of a
            // radius, whatever the pull.)
            const double r = t.things[q]->desc.radius, by = e.now * (1 / e.rest + kTaut * e.rest / (r * r));
            firm[static_cast<std::size_t>(base[q] + e.a)] += by;
            firm[static_cast<std::size_t>(base[q] + e.b)] += by;
        }
    }
    // What presses because of a load has to answer to that load, or it swings about it: all of a
    // thing's contacts together are as firm as the heaviest body it holds, or that lies on it, or
    // that comes to it through another thing.
    std::vector<std::int32_t> many(t.things.size(), 0);
    std::vector<double> loaded(t.things.size(), 0.0);
    for (std::size_t q = 0; q < t.things.size(); q++)
        if (t.things[q])
            for (const Thin::Hold& g : t.things[q]->holds)
                if (g.body != kWorld) loaded[q] = std::max(loaded[q], bodies[static_cast<std::size_t>(bodyAt[g.body])].mass);
    for (const Contact& c : contacts) {
        const std::size_t a = thingOf(c.p[0]), b = thingOf(c.p[c.points - 1]);
        if (c.body >= 0) loaded[a] = std::max(loaded[a], bodies[static_cast<std::size_t>(c.body)].mass);
        if (dot(c.force, c.force) > 0) { many[a]++; if (b != a) many[b]++; }
    }
    for (const Contact& c : contacts) {
        const std::size_t a = thingOf(c.p[0]), b = thingOf(c.p[c.points - 1]);
        if (a != b) loaded[a] = loaded[b] = std::max(loaded[a], loaded[b]);
    }
    for (Contact& c : contacts) {
        const Point* p[4] = {};
        for (int i = 0; i < c.points; i++) p[i] = &pt[static_cast<std::size_t>(c.p[i])];
        D3 d;
        c.stiff = 0;
        for (int i = 0; i < c.points; i++) {
            d += p[i]->p * c.k[i];
            c.stiff = std::max(c.stiff, firm[static_cast<std::size_t>(c.p[i])]);
        }
        const double most = kLoadMost * c.stiff;
        for (const std::size_t q : {thingOf(c.p[0]), thingOf(c.p[c.points - 1])})
            c.stiff = std::max(c.stiff, std::min(most, kLoad * loaded[q] * hh / std::max(1, many[q])));
        if (c.body >= 0) {
            const Body& b = bodies[static_cast<std::size_t>(c.body)];
            d = d - c.at;
            if (b.mass > 0) c.stiff = std::max(c.stiff, b.mass * hh / std::max(1, b.touches));
        }
        c.was = d;
        if (c.kind != Contact::Surface) {
            const double l = length(d);
            D3 n = l > 1e-9 ? d * (1 / l) : c.met ? c.n : D3{0, 1, 0};
            // Through to the other side of each other: back the way they came.
            const bool gone = c.met && l < 4 * c.apart && (c.gone || l < c.apart) && dot(n, c.n) < 0;
            if (gone) n = n * -1.0;
            c.gone = gone;
            c.n = n;
            c.met = true;
        }
        const double before = dot(d, c.n) - c.apart;
        // (Out of what it is in already it goes slowly, but on top of what it presses with: else a load
        // that lies on it would push it in ever deeper.)
        c.least = std::min(0.0, before + kBackOut * c.apart + std::max(0.0, dot(c.force, c.n)) / c.stiff);
    }
}

// What a contact presses and grips its first side with, and how stiffly it does across its surface.
D3 ThinSolve::forceOf(const Contact& c, double& across) const {
    D3 d;
    for (int i = 0; i < c.points; i++) d += pt[static_cast<std::size_t>(c.p[i])].x * c.k[i];
    if (c.body >= 0) d = d - surfaceOf(c);
    across = 0;
    // (Out of a surface it is a spring, a firm one. Were what it pressed with carried on and added to,
    // whatever moves together more heavily than the spring is firm would swing ever wider.)
    const double old = std::max(0.0, dot(c.force, c.n)), fn = -c.stiff * (dot(d, c.n) - c.apart - c.least);
    if (fn <= 0) return {};
    D3 slid = d - c.was;
    slid = slid - c.n * dot(slid, c.n);
    D3 ft = c.force - c.n * dot(c.force, c.n) - slid * c.stiff;
    // (By what it pressed with as the substep began: were the two to follow each other, neither would settle.)
    const double l = length(ft), most = c.friction * old;
    across = c.stiff;
    if (l > most) {
        ft = ft * (most / l);
        across = c.stiff * most / l;
    }
    return c.n * fn + ft;
}

void ThinSolve::bendOf(const Thin& k, const Thin::Bend& b, std::int32_t o, int e, bool cord, D3& f, S3& s) const {
    if (cord && (k.edges[static_cast<std::size_t>(b.p[0])].cut || k.edges[static_cast<std::size_t>(b.p[1])].cut)) return;
    D3 d;
    double all = 0;
    for (int i = 0; i < 4; i++) {
        if (b.p[i] < 0) continue;
        d += pt[static_cast<std::size_t>(o + b.p[i])].x * b.c[i];
        all += std::abs(b.c[i]);
    }
    if (b.rest > 0) d = d * (1 - b.rest / std::max(1e-12, length(d)));
    const double soft = 1 / b.compliance;
    f += d * (-b.c[e] * soft);
    // (A cord's points move together: as much as all of them could make of it.)
    const double by = std::abs(b.c[e]) * (cord ? all : std::abs(b.c[e])) * soft;
    s += S3{by, 0, 0, by, 0, by};
}

// The forces on point i but for its edges', and how they stiffen as it moves.
void ThinSolve::around(std::int32_t i, bool cord, const Thin& k, std::int32_t o, std::size_t thing, D3& f, S3& s) const {
    const auto at = static_cast<std::size_t>(i);
    for (std::int32_t q = first[at]; q < first[at + 1]; q++) {
        const Contact& c = contacts[static_cast<std::size_t>(ofPoint[static_cast<std::size_t>(q)])];
        double across, mine = 0;
        const D3 by = forceOf(c, across);
        if (across == 0 && dot(by, by) == 0) continue;
        for (int e = 0; e < c.points; e++) if (c.p[e] == i) mine += c.k[e];
        f += by * mine;
        s += S3::about(c.n, c.stiff, across) * (std::abs(mine) * (cord && c.kind != Contact::Surface ? (c.own ? 2.0 : 1.0) : std::abs(mine)));
    }
    const Lists& l = lists[thing];
    const auto mine = static_cast<std::size_t>(i - o);
    const std::vector<std::int32_t>&bend = cord ? l.bend : l.shaped, &bendAt = cord ? l.bendAt : l.shapedAt;
    for (std::int32_t q = bendAt[mine]; q < bendAt[mine + 1]; q++) {
        const std::int32_t b = bend[static_cast<std::size_t>(q)];
        bendOf(k, k.bends[static_cast<std::size_t>(b / 4)], o, b % 4, cord, f, s);
    }
}

// `n` edges of a cord from `from` on and the points at their ends, all at once. Each is tied to
// the next alone, so what is to be solved is three-banded, in blocks of 3 x 3. A cord that is
// closed goes on past its last edge to its first; whole, it has one edge more than the band holds.
void ThinSolve::cord(Thin& k, std::size_t thing, std::size_t from, std::size_t n, bool ring) {
    const std::int32_t o = base[thing];
    const std::size_t count = k.count(), edges = n + (ring ? 1 : 0);
    const auto at = [&](std::size_t i) { return static_cast<std::size_t>(o) + (from + i) % count; };
    const auto edge = [&](std::size_t i) -> Thin::Edge& { return k.edges[(from + i) % k.edges.size()]; };
    const auto fixed = [&](std::size_t i) {
        const Point& p = pt[at(i)];
        return p.held && (p.body < 0 || !(bodies[static_cast<std::size_t>(p.body)].mass > 0));
    };
    diag.resize(n + 1);
    rhs.resize(n + 1);
    band.resize(n + 1);
    solved.resize(n + 1);
    go.resize(n + 1);
    over.resize(n);
    dir.resize(edges);
    hard.resize(edges);
    taut.resize(edges);
    lengths.resize(edges);
    double heavy = 0;
    for (std::size_t i = 0; i <= n; i++) {
        const Point& p = pt[at(i)];
        diag[i] = {};
        rhs[i] = {};
        if (fixed(i)) continue;
        heavy = std::max(heavy, p.held ? bodies[static_cast<std::size_t>(p.body)].mass : p.m);
        around(static_cast<std::int32_t>(at(i)), true, k, o, thing, rhs[i], diag[i]);
        diag[i] += massOf(p);
        // (What a body has been given in this substep already it has gone by.)
        if (p.held) rhs[i] = rhs[i] - p.given;
        else rhs[i] += (p.to - p.x) * (p.m / (h * h));
    }
    for (std::size_t i = 0; i < edges; i++) {
        const Thin::Edge& e = edge(i);
        const D3 d = pt[static_cast<std::size_t>(o + e.b)].x - pt[static_cast<std::size_t>(o + e.a)].x;
        lengths[i] = std::max(1e-12, length(d));
        dir[i] = d * (1 / lengths[i]);
        hard[i] = kHard * heavy / (h * h);
        if (k.desc.stretch > 0) hard[i] = std::min(hard[i], 1 / (static_cast<double>(k.desc.stretch) * e.rest));
        taut[i] = std::max(0.0, e.now);
    }
    // An edge on a surface: its two points are next to each other, so what one does to the other is in the band.
    beside.assign(n, S3{});
    for (std::size_t i = 0; i < n; i++) {
        const auto a = static_cast<std::int32_t>(at(i)), b = static_cast<std::int32_t>(at(i + 1));
        for (std::int32_t q = first[at(i)]; q < first[at(i) + 1]; q++) {
            const Contact& c = contacts[static_cast<std::size_t>(ofPoint[static_cast<std::size_t>(q)])];
            if (c.kind != Contact::Surface || c.points != 2 || c.p[0] != a || c.p[1] != b) continue;
            double across;
            const D3 by = forceOf(c, across);
            if (across > 0 || dot(by, by) > 0) beside[i] += S3::about(c.n, c.stiff, across) * (-c.k[0] * c.k[1]);
        }
    }
    // Down the band, then back up.
    const auto down = [&](std::vector<D3>& v) {
        for (std::size_t i = 1; i <= n; i++) if (!fixed(i - 1)) v[i] += over[i - 1] * solved[i - 1].solve(v[i - 1]);
        for (std::size_t i = n + 1; i-- > 0;) v[i] = solved[i].solve(i < n ? v[i] + over[i] * v[i + 1] : v[i]);
    };
    // A pull holds its edge straight as well as short, and what is not known of that throws light
    // points about: solved again until no edge pulls much more than it was taken to.
    for (int again = 0; again < 6; again++) {
        std::copy(diag.begin(), diag.end(), band.begin());
        std::copy(rhs.begin(), rhs.end(), go.begin());
        for (std::size_t i = 0; i < edges; i++) {
            const D3 f = dir[i] * (hard[i] * (lengths[i] - edge(i).rest));
            go[i] += f;
            go[i < n ? i + 1 : 0] += f * -1.0;
            if (i == n) continue;
            over[i] = S3::about(dir[i], hard[i], taut[i] / lengths[i]);
            band[i] += over[i];
            band[i + 1] += over[i];
            over[i] += beside[i];
        }
        for (std::size_t i = 0; i <= n; i++) {
            if (i && !fixed(i - 1)) {
                const S3& s = over[i - 1];
                const F3& f = solved[i - 1];
                const D3 c[3] = {s * f.solve({s.xx, s.xy, s.xz}), s * f.solve({s.xy, s.yy, s.yz}), s * f.solve({s.xz, s.yz, s.zz})};
                band[i] += S3{-c[0].x, -c[1].x, -c[2].x, -c[1].y, -c[2].y, -c[2].z};
            }
            solved[i] = fixed(i) ? F3{} : F3(band[i]);
        }
        down(go);
        if (ring) {
            // With the edge that closes it (Woodbury): what a push between its two ends does to all,
            // three ways, and how much of each there has to be.
            const S3 s = S3::about(dir[n], hard[n], taut[n] / lengths[n]);
            const D3 unit[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, apart = s * (go[n] - go[0]);
            double m[3][4] = {{1, 0, 0, apart.x}, {0, 1, 0, apart.y}, {0, 0, 1, apart.z}};
            for (int j = 0; j < 3; j++) {
                loop[j].assign(n + 1, D3{});
                loop[j][n] = unit[j];
                loop[j][0] += unit[j] * -1.0;
                down(loop[j]);
                const D3 g = s * (loop[j][n] - loop[j][0]);
                m[0][j] += g.x; m[1][j] += g.y; m[2][j] += g.z;
            }
            for (int i = 0; i < 3; i++) {
                int most = i;
                for (int j = i + 1; j < 3; j++) if (std::abs(m[j][i]) > std::abs(m[most][i])) most = j;
                std::swap(m[i], m[most]);
                for (int j = 0; j < 3; j++) {
                    if (j == i) continue;
                    const double u = m[j][i] / m[i][i];
                    for (int c = i; c < 4; c++) m[j][c] -= u * m[i][c];
                }
            }
            for (int j = 0; j < 3; j++) for (std::size_t i = 0; i <= n; i++) go[i] += loop[j][i] * (-m[j][3] / m[j][j]);
        }
        bool more = false;
        for (std::size_t i = 0; i < edges; i++) {
            Thin::Edge& e = edge(i);
            e.now = hard[i] * (lengths[i] - e.rest + dot(dir[i], go[i < n ? i + 1 : 0] - go[i]));
            if (e.now > 1.5 * taut[i] + 0.1 * pt[static_cast<std::size_t>(o + e.a)].m * lengths[i] / (h * h)) {
                taut[i] = e.now;
                more = true;
            }
        }
        if (!more) break;
    }
    for (std::size_t i = 0; i <= n; i++) {
        if (fixed(i)) continue;
        Point& p = pt[at(i)];
        if (p.held) {
            const D3 f = massOf(p) * go[i];
            p.given += f;
            pushBody(bodies[static_cast<std::size_t>(p.body)], p.arm, f);
        } else {
            p.x += go[i];
            if (length(go[i]) < kStill * p.radius) continue;
            restless = true;
            stir(thing, static_cast<std::int32_t>(at(i)));
        }
    }
}

void ThinSolve::stir(std::size_t thing, std::int32_t i) {
    const auto at = static_cast<std::size_t>(i);
    const std::int32_t o = base[thing];
    const Lists& l = lists[thing];
    const auto wake = [&](std::size_t p) {
        std::atomic_ref<std::uint8_t> it(awake[p]);
        if (!it.load(std::memory_order_relaxed)) it.store(1, std::memory_order_relaxed);   // (mostly it is, and then no other thread's cache is stirred)
    };
    wake(at);
    for (std::int32_t q = l.tiedAt[static_cast<std::size_t>(i - o)]; q < l.tiedAt[static_cast<std::size_t>(i - o) + 1]; q++)
        wake(static_cast<std::size_t>(o + l.tied[static_cast<std::size_t>(q)]));
    for (std::int32_t q = first[at]; q < first[at + 1]; q++) {
        const Contact& c = contacts[static_cast<std::size_t>(ofPoint[static_cast<std::size_t>(q)])];
        for (int e = 0; e < c.points; e++) wake(static_cast<std::size_t>(c.p[e]));
    }
}

void ThinSolve::stirBy(Body& b, const std::vector<std::int32_t>& by) {
    const double gone = length(b.off - b.told) + length(b.turn - b.toldTurn) * b.size;
    bool all = true;
    for (std::int32_t q : by) {
        const Contact& c = contacts[static_cast<std::size_t>(q)];
        if (gone < kStill * pt[static_cast<std::size_t>(c.p[0])].radius) { all = false; continue; }
        for (int e = 0; e < c.points; e++) awake[static_cast<std::size_t>(c.p[e])] = 1;
    }
    if (all) b.told = b.off, b.toldTurn = b.turn;
}

// How much longer an edge gets a newton.
double ThinSolve::givesOf(const Thin& k, const Thin::Edge& e) const {
    return static_cast<double>(k.desc.stretch) * e.rest / (k.sheet() ? e.wide : 1.0);
}

// How a sheet's edge pulls, in this substep.
ThinSolve::Tie ThinSolve::tieOf(const Thin& k, std::int32_t o, const Thin::Edge& e) const {
    const double gives = givesOf(k, e);
    return {e.rest, kFirm / (h * h) * std::max(pt[static_cast<std::size_t>(o + e.a)].m, pt[static_cast<std::size_t>(o + e.b)].m), gives > 0 ? 1 / gives : 1e300};
}

// One of a sheet's points, unless nothing about it has moved since its last turn.
bool ThinSolve::sheetPoint(Thin& k, std::size_t thing, std::size_t i) {
    const std::int32_t o = base[thing];
    const Lists& l = lists[thing];
    const double hh = 1 / (h * h);
    Point& p = pt[static_cast<std::size_t>(o) + i];
    std::atomic_ref<std::uint8_t> woken(awake[static_cast<std::size_t>(o) + i]);
    if (!woken.load(std::memory_order_relaxed)) return false;
    woken.store(0, std::memory_order_relaxed);
    if (p.held && (p.body < 0 || !(bodies[static_cast<std::size_t>(p.body)].mass > 0))) return false;
    D3 f = p.held ? p.given * -1.0 : (p.to - p.x) * (p.m * hh);
    const S3 m = massOf(p);
    S3 s = m;
    around(o + static_cast<std::int32_t>(i), false, k, o, thing, f, s);
    for (std::int32_t q = l.edgeAt[i]; q < l.edgeAt[i + 1]; q++) {
        const Lists::To& e = l.tie[static_cast<std::size_t>(q)];
        const D3 d = pt[static_cast<std::size_t>(e.to)].x - p.x;
        const double lg = std::max(1e-12, length(d));
        double slope;
        const double pull = e.tie.pull(lg, slope);
        f += d * (pull / lg);
        s += S3::about(d * (1 / lg), slope, std::max(0.0, pull) / lg);
    }
    for (std::int32_t q = l.pullAt[i]; q < l.pullAt[i + 1]; q++) {
        const Lists::Pull& b = l.pull[static_cast<std::size_t>(q)];
        f += (pt[static_cast<std::size_t>(b.to)].x - p.x) * b.by;
    }
    s += S3{l.stiff[i], 0, 0, l.stiff[i], 0, l.stiff[i]};
    D3 by = F3(s).solve(f);
    // (Where an edge goes taut it is worked out how it pulls there only once it is there: no further past
    // that at a time than it can come back from.)
    double share = 1;
    const double far2 = dot(by, by);
    for (std::int32_t q = l.edgeAt[i]; q < l.edgeAt[i + 1]; q++) {
        const Lists::To& e = l.tie[static_cast<std::size_t>(q)];
        const double may = 1.5 * Tie::kTaut * e.tie.rest;
        if (far2 < may * may) continue;
        const D3 d = pt[static_cast<std::size_t>(e.to)].x - p.x;
        const double is = length(d), then = length(d - by), top = std::max(is, e.tie.rest) + may;
        if (then > top) share = std::min(share, (top - is) / (then - is));
    }
    by = by * share;
    if (p.held) {
        const D3 g = m * by;
        Body& b = bodies[static_cast<std::size_t>(p.body)];
        p.given += g;
        pushBody(b, p.arm, g);
        carry(p);
    } else {
        p.x += by;
        const double far = length(by);
        if (l.settled <= 0) shifts[static_cast<std::size_t>(o) + i] = far;
        if (far < std::max(kStill * p.radius, l.settled)) return false;
        stir(thing, o + static_cast<std::int32_t>(i));
        return true;
    }
    return false;
}

// A sheet's points, group after group (thin_colour.cpp).
void ThinSolve::sheet(Thin& k, std::size_t thing, bool forward) {
    const Groups& g = groups[thing];
    const std::size_t parts = g.meets.size(), n = (g.at.size() - 1) / parts;
    std::atomic<bool> moved{false};
    team.steps(g.meets, static_cast<std::uint32_t>(n), [&](std::size_t part, std::uint32_t j) {
        const std::size_t at = (forward ? j : n - 1 - j) * parts + part;
        bool any = false;
        for (std::int32_t i = g.at[at]; i < g.at[at + 1]; i++) any = sheetPoint(k, thing, static_cast<std::size_t>(g.points[static_cast<std::size_t>(i)])) || any;
        if (any && !moved.load(std::memory_order_relaxed)) moved.store(true, std::memory_order_relaxed);
    });
    restless = restless || moved.load(std::memory_order_relaxed);
    for (const std::int32_t i : g.alone) restless = sheetPoint(k, thing, static_cast<std::size_t>(i)) || restless;
}

// A body to where what touches it leaves it.
void ThinSolve::press(std::int32_t body, const std::vector<std::int32_t>& by) {
    Body& b = bodies[static_cast<std::size_t>(body)];
    if (!(b.mass > 0) || by.empty()) return;
    const double hh = 1 / (h * h);
    double a[6][7] = {};
    const auto rows = [&](const S3& s, int row, int col) {
        const double v[3][3] = {{s.xx, s.xy, s.xz}, {s.xy, s.yy, s.yz}, {s.xz, s.yz, s.zz}};
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) a[row + i][col + j] += v[i][j];
    };
    rows(S3{b.mass, 0, 0, b.mass, 0, b.mass} * hh, 0, 0);
    rows(b.inertia * hh, 3, 3);
    D3 f = b.pressed * -1.0, m = b.wrung * -1.0;
    for (std::int32_t q : by) {
        const Contact& c = contacts[static_cast<std::size_t>(q)];
        double across;
        const D3 g = forceOf(c, across) * -1.0;
        if (across == 0 && dot(g, g) == 0) continue;
        const D3 r = c.arm;
        f += g;
        m += cross(r, g);
        // With J = [1, -[r]x]: its own part, what it does to the turning, and that turning's.
        const S3 s = S3::about(c.n, c.stiff, across);
        rows(s, 0, 0);
        const D3 e[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        for (int j = 0; j < 3; j++) {
            const D3 turn = s * cross(e[j], r), back = cross(r, turn);
            const double t3[3] = {turn.x, turn.y, turn.z}, b3[3] = {back.x, back.y, back.z};
            for (int i = 0; i < 3; i++) {
                a[i][3 + j] += t3[i];
                a[3 + j][i] += t3[i];
                a[3 + i][3 + j] += b3[i];
            }
        }
    }
    const double v[6] = {f.x, f.y, f.z, m.x, m.y, m.z};
    for (int i = 0; i < 6; i++) a[i][6] = v[i];
    for (int i = 0; i < 6; i++) {
        for (int j = i + 1; j < 6; j++) {
            const double u = a[j][i] / a[i][i];
            for (int c = i; c < 7; c++) a[j][c] -= u * a[i][c];
        }
    }
    double x[6];
    for (int i = 5; i >= 0; i--) {
        x[i] = a[i][6];
        for (int j = i + 1; j < 6; j++) x[i] -= a[i][j] * x[j];
        x[i] /= a[i][i];
    }
    const D3 go{x[0], x[1], x[2]}, turn{x[3], x[4], x[5]};
    const D3 df = go * (b.mass * hh), dm = b.inertia * turn * hh;
    b.pressed += df;
    b.wrung += dm;
    b.off += go;
    b.turn += turn;
    b.dvel += go * (1 / h);
    b.dspin += turn * (1 / h);
    b.push += df * h;
    b.twist += dm * h;
}

void ThinSolve::air() {
    for (std::size_t q = 0; q < t.things.size(); q++) {
        const Thin* k = t.things[q].get();
        if (!k || lists[q].led || !(k->desc.drag > 0)) continue;
        const std::size_t o = static_cast<std::size_t>(base[q]);
        const auto wind = [&](std::size_t i) -> D3 {
            if (k->wind.empty()) return {};
            const float* a = &k->wind[k->wind.size() == 3 ? 0 : 3 * i];
            return {a[0], a[1], a[2]};
        };
        const double half = 0.5 * kAir * k->desc.drag * h;
        if (!k->sheet()) {
            for (const Thin::Edge& e : k->edges) {
                if (e.cut) continue;
                Point &a = pt[o + static_cast<std::size_t>(e.a)], &b = pt[o + static_cast<std::size_t>(e.b)];
                const D3 d = b.x - a.x, u = d * (1 / std::max(1e-12, length(d)));
                D3 v = (wind(static_cast<std::size_t>(e.a)) + wind(static_cast<std::size_t>(e.b)) - a.v - b.v) * 0.5;
                v = v - u * dot(v, u);
                const double c = half * 2 * k->desc.radius * e.rest * length(v), give = (1 / a.m + 1 / b.m) / 4;
                const D3 by = v * (c / (1 + c * give) / 2);
                if (!a.held) a.v += by * (1 / a.m);
                if (!b.held) b.v += by * (1 / b.m);
            }
        } else {
            const auto& f = k->desc.triangles;
            for (std::size_t i = 0; i < f.size(); i += 3) {
                Point* c[3];
                D3 v, sum;
                double give = 0;
                for (std::size_t e = 0; e < 3; e++) {
                    const auto g = static_cast<std::size_t>(f[i + e]);
                    c[e] = &pt[o + g];
                    v += (wind(g) - c[e]->v) * (1.0 / 3);
                    give += 1 / (9 * c[e]->m);
                }
                sum = cross(c[1]->x - c[0]->x, c[2]->x - c[0]->x);
                const double twice = length(sum);
                if (twice < 1e-14) continue;
                const D3 n = sum * (1 / twice);
                const double vn = dot(v, n), a = twice / 2;
                // Square on it: all of it. Along it: a little, by its skin.
                const double c0 = half * a * std::abs(vn), c1 = 0.02 * half * a * length(v);
                const D3 by = n * (vn * c0 / (1 + c0 * give) / 3) + (v - n * vn) * (c1 / (1 + c1 * give) / 3);
                for (Point* p : c) if (!p->held) p->v += by * (1 / p->m);
            }
        }
    }
}

void ThinSolve::speeds() {
    const double inv = 1 / h;
    for (Point& p : pt) {
        const D3 was = p.last;
        p.last = p.v = (p.x - p.p) * inv;
        // (Over some ten substeps: followed from one to the next, what lies still trembles.)
        p.gain = p.gain * 0.9 + (p.v - was) * (inv * 0.1);
        const double fast = length(p.v);
        if (fast <= kFastest) continue;
        p.v = std::isfinite(fast) ? p.v * (kFastest / fast) : D3{};
        if (!p.held) p.x = p.p + p.v * h;
    }
    for (std::size_t q = 0; q < t.things.size(); q++) {
        const Thin* k = t.things[q].get();
        if (!k || lists[q].led || !(k->desc.damping > 0)) continue;
        const double c = k->desc.damping * h, share = c / (1 + c);
        for (const Thin::Edge& e : k->edges) {
            if (e.cut) continue;
            Point &a = pt[static_cast<std::size_t>(base[q] + e.a)], &b = pt[static_cast<std::size_t>(base[q] + e.b)];
            const double wa = a.held ? 0 : 1 / a.m, wb = b.held ? 0 : 1 / b.m;
            if (!(wa + wb > 0)) continue;
            const D3 by = (b.v - a.v) * (share / (wa + wb));
            a.v += by * wa;
            b.v += by * -wb;
        }
    }
}

void ThinSolve::run() {
    gather();
    // (A few points are done before other threads would have woken.)
    team.with(w.fanout(), pt.size() < kFew ? 1 : std::min(w.workerCount, kThreads), [&] { solve(); });
    finish();
}

// How little is settled, by what the first pass moved: what flies about need not be worked out as
// finely as what lies still.
void ThinSolve::settle(std::size_t thing) {
    const auto o = static_cast<std::size_t>(base[thing]);
    const std::size_t n = t.things[thing]->count();
    double all = 0;
    for (std::size_t i = o; i < o + n; i++) all += shifts[i] * shifts[i];
    lists[thing].settled = std::max(1e-300, kShare * std::sqrt(all / static_cast<double>(n)));
}

void ThinSolve::solve() {
    for (auto& k : t.things) if (k) for (Thin::Edge& e : k->edges) e.pull = 0;
    const int n = std::max(1, static_cast<int>(std::ceil(T * t.rate - 1e-3)));
    h = T / n;
    rows();
    // What pulls each of them down (or wherever), taken once.
    std::vector<D3> g(pt.size(), D3{w.baseGravity[0], w.baseGravity[1], w.baseGravity[2]});
    if (w.customForcesActive) {
        for (std::size_t i = 0; i < pt.size(); i++) {
            const double at[3] = {pt[i].x.x, pt[i].x.y, pt[i].x.z};
            float a[3];
            world.sampleGravity(at, a);
            g[i] = {a[0], a[1], a[2]};
        }
    }
    std::vector<std::vector<std::int32_t>> onBody;
    const auto carried = [&] {
        for (std::size_t i = 0; i < pt.size(); i++) {
            Point& p = pt[i];
            if (p.body < 0) continue;
            const D3 was = p.x;
            carry(p);
            if (!(length(p.x - was) < kStill * p.radius)) stir(thingOf(static_cast<std::int32_t>(i)), static_cast<std::int32_t>(i));
        }
    };
    for (int s = 0; s < n; s++) {
        left = T - s * h;
        near();
        if (s == 0) doubtful();
        colours();
        awake.resize(pt.size());
        onBody.assign(bodies.size(), {});
        for (std::size_t i = 0; i < contacts.size(); i++)
            if (contacts[i].body >= 0) onBody[static_cast<std::size_t>(contacts[i].body)].push_back(static_cast<std::int32_t>(i));
        left = T - (s + 1) * h;
        air();
        for (Body& b : bodies) {
            b.pressed = b.wrung = {};
            if (!(b.mass > 0)) continue;
            // What was carried through its step was only a guess: it is given for real here.
            b.dvel += b.gain * (1.0 / n) + b.force * (-h / b.mass);
            b.dspin += b.whirl * (1.0 / n) + b.invInertia * b.torque * -h;
            b.off += b.dvel * h;
            b.turn += b.dspin * h;
        }
        const double share = (s + 1.0) / n;
        for (std::size_t i = 0; i < pt.size(); i++) {
            Point& p = pt[i];
            p.p = p.x;
            p.given = {};
            if (!p.held) {
                p.to = p.x + (p.v + g[i] * h) * h;
                // Looked for from where it would be if as much of its weight went into speed as did
                // lately: what lies or hangs is there already, what falls too.
                const double gg = dot(g[i], g[i]);
                p.x += (p.v + g[i] * (gg > 0 ? h * std::clamp(dot(p.gain, g[i]) / gg, 0.0, 1.0) : 0.0)) * h;
            }
            else if (p.body < 0) p.x = p.from + (p.at - p.from) * share;
        }
        carried();
        touch();
        awake.assign(pt.size(), 1);
        shifts.assign(pt.size(), 0.0);
        for (Body& b : bodies) b.told = b.off, b.toldTurn = b.turn;
        restless = true;
        for (int again = 0; again < kTimes && restless; again++) {
            restless = false;
            for (std::size_t q = 0; q < t.things.size(); q++) {
                Thin* k = t.things[q].get();
                if (!k || lists[q].led) continue;
                if (k->sheet()) {
                    if (again == 0) lists[q].settled = 0;
                    sheet(*k, q, (s + again) % 2 == 0);
                    if (again == 0) settle(q);
                } else {
                    // From one cut to the next: a closed one's begin after its first cut.
                    const std::size_t all = k->edges.size();
                    std::size_t from = 0;
                    if (k->desc.closed) {
                        while (from < all && !k->edges[from].cut) from++;
                        if (from == all) cord(*k, q, 0, all - 1, true);
                        else from++;
                    }
                    for (std::size_t i = 0; i < k->count() && !(k->desc.closed && from == all);) {
                        std::size_t n = 0;  // (a cut may leave a point by itself: a cord of none)
                        while (i + n + 1 < k->count() && !k->edges[(from + i + n) % all].cut) n++;
                        cord(*k, q, from + i, n, false);
                        i += n + 1;
                    }
                }
                carried();
            }
            for (std::size_t b = 0; b < bodies.size(); b++) {
                press(static_cast<std::int32_t>(b), onBody[b]);
                stirBy(bodies[b], onBody[b]);
            }
            carried();
        }
        // (Only now that all lie where these forces leave them: taken from what has not settled, they grow.)
        const auto each = [&](std::size_t many, const auto& job) {
            team.run((many + kLot - 1) / kLot, [&](std::size_t lot) { for (std::size_t i = lot * kLot; i < std::min(many, (lot + 1) * kLot); i++) job(i); });
        };
        each(contacts.size(), [&](std::size_t i) {
            double across;
            contacts[i].force = forceOf(contacts[i], across);
        });
        for (std::size_t q = 0; q < t.things.size(); q++) {
            Thin* k = t.things[q].get();
            if (!k || lists[q].led) continue;
            each(k->edges.size(), [&](std::size_t i) {
                Thin::Edge& e = k->edges[i];
                if (k->sheet()) {
                    double slope;
                    e.now = tieOf(*k, base[q], e).pull(length(pt[static_cast<std::size_t>(base[q] + e.b)].x - pt[static_cast<std::size_t>(base[q] + e.a)].x), slope);
                }
                if (!e.cut) e.pull += e.now / n;
            });
        }
        speeds();
    }
}

void ThinSolve::finish() {
    for (std::size_t q = 0; q < t.things.size(); q++) {
        Thin* k = t.things[q].get();
        if (!k) continue;
        for (std::size_t i = 0; i < k->count(); i++) {
            const Point& p = pt[static_cast<std::size_t>(base[q]) + i];
            const double x[3] = {p.x.x, p.x.y, p.x.z}, v[3] = {p.v.x, p.v.y, p.v.z};
            for (std::size_t e = 0; e < 3; e++) { k->x[3 * i + e] = x[e]; k->v[3 * i + e] = v[e]; }
        }
        if (k->desc.strength > 0 && !k->sheet())
            for (Thin::Edge& e : k->edges) if (e.pull > k->desc.strength) { e.cut = true; e.pull = 0; }
    }
    keep();
    t.carried.clear();
    std::sort(bodies.begin(), bodies.end(), [](const Body& a, const Body& b) { return a.slot < b.slot; });
    std::vector<std::uint32_t> shifted;
    for (const Body& b : bodies) {
        if (!(b.mass > 0) || !b3Body_IsValid(b.id)) continue;
        const bool now = dot(b.push, b.push) + dot(b.twist, b.twist) > 0;
        if (!now && dot(b.force, b.force) + dot(b.torque, b.torque) == 0) continue;
        b3Body_SetAwake(b.id, true);
        b3Body_SetLinearVelocity(b.id, toB3(b.vel + b.dvel));
        b3Body_SetAngularVelocity(b.id, toB3(b.spin + b.dspin));
        // Where they had it, not only how fast: a load hangs where its rope is.
        const b3WorldTransform to = poseNow(b);
        b3Body_SetTransform(b.id, to.p, to.q);
        const b3WorldTransform end = b3Body_GetTransform(b.id);
        BodyRec& r = w.bodies[b.slot];
        r.currPose.p[0] = end.p.x; r.currPose.p[1] = end.p.y; r.currPose.p[2] = end.p.z;
        r.currPose.q[0] = end.q.v.x; r.currPose.q[1] = end.q.v.y; r.currPose.q[2] = end.q.v.z; r.currPose.q[3] = end.q.s;
        put(r.linVel, b3Body_GetLinearVelocity(b.id));
        put(r.angVel, b3Body_GetAngularVelocity(b.id));
        shifted.push_back(b.slot);
        if (!now) continue;
        // (Half of the last guess and half of what it came to: a load that swings does not ring.)
        const D3 f = (b.push * (1 / T) + b.force) * 0.5, m = (b.twist * (1 / T) + b.torque) * 0.5;
        t.carried.push_back({b.slot, {f.x, f.y, f.z}, {m.x, m.y, m.z}});
    }
    for (Moved& m : w.moved)
        if (std::binary_search(shifted.begin(), shifted.end(), m.body)) m.pose = poseOf(b3Body_GetTransform(w.bodies[m.body].id));
    tell();
    strained();
    tears();
}

void ThinSolve::tell() {
    t.touching.clear();
    for (const Contact& c : contacts) {
        const double fn = dot(c.force, c.n);
        if (!(fn > 0)) continue;
        ContactPoint o;
        D3 on[2], v;   // the place on each side's points, and how fast the first goes over the second
        for (int i = 0; i < c.points; i++) {
            const Point& p = pt[static_cast<std::size_t>(c.p[i])];
            const bool second = c.k[i] < 0 || (c.kind != Contact::Surface && i >= (c.kind == Contact::Face ? 1 : 2));
            on[second] += p.x * std::abs(c.k[i]);
            v += p.v * c.k[i];
            ContactPoint::Side& side = second ? o.b : o.a;
            const std::size_t thing = thingOf(c.p[i]);
            side.thin = static_cast<std::uint32_t>(thing);
            side.points[side.count++] = c.p[i] - base[thing];
        }
        D3 at = (on[0] + on[1]) * 0.5;
        if (c.body >= 0) {
            const Body& b = bodies[static_cast<std::size_t>(c.body)];
            o.b.body = b.slot;
            on[1] = at = surfaceOf(c);
            const float here[3] = {static_cast<float>(at.x), static_cast<float>(at.y), static_cast<float>(at.z)};
            float vb[3];
            world.velocityAt(b.slot, here, vb);
            v = v - D3{vb[0], vb[1], vb[2]};
        }
        const D3 ft = c.force - c.n * fn, over = v - c.n * dot(v, c.n);
        const double most = c.friction * fn;
        o.at[0] = at.x; o.at[1] = at.y; o.at[2] = at.z;
        put(o.normal, toB3(c.n));
        put(o.friction, toB3(ft));
        o.press = static_cast<float>(fn);
        o.grip = most > 0 ? static_cast<float>(std::min(1.0, length(ft) / most)) : 0;
        o.slide = static_cast<float>(length(over));
        o.gap = static_cast<float>(dot(on[0] - on[1], c.n) - c.apart);
        t.touching.push_back(o);
    }
}

void World::Impl::carryThin() {
    for (ThinSolver::Carry& c : thin.carried) {
        if (!hasValidBody(c.body)) continue;
        put(c.vel, b3Body_GetLinearVelocity(bodies[c.body].id));
        put(c.spin, b3Body_GetAngularVelocity(bodies[c.body].id));
        // (What falls asleep in the step to come has no speed after it, and what the step gave it would be lost.)
        c.sleeps = b3Body_IsSleepEnabled(bodies[c.body].id);
        b3Body_EnableSleep(bodies[c.body].id, false);
        b3Body_ApplyForceToCenter(bodies[c.body].id, toB3(of(c.force)), true);
        b3Body_ApplyTorque(bodies[c.body].id, toB3(of(c.torque)), true);
    }
}

void World::Impl::stepThin(const World& self, float dt) {
    for (const ThinSolver::Carry& c : thin.carried)
        if (c.sleeps && hasValidBody(c.body)) b3Body_EnableSleep(bodies[c.body].id, true);
    if (!thin.any()) {
        thin.carried.clear();
        thin.kept.clear();
        thin.touching.clear();
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    ThinSolve s{self, *this, thin, static_cast<double>(dt)};
    s.run();
    thin.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

}  // namespace bro::dynamics
