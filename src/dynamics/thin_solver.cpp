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

constexpr double kBackOut = 0.05;     // of what they are apart: how far out something is let in a substep that began inside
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

void ThinSolve::ties() {
    struct Held { std::uint32_t body; D3 at; std::size_t thing; std::int32_t point; double radius; std::int32_t place; };
    std::vector<Held> all;
    double widest = 0;
    for (std::size_t q = 0; q < t.things.size(); q++) {
        const Thin* k = t.things[q].get();
        if (!k || k->led()) continue;
        widest = std::max(widest, static_cast<double>(k->desc.radius));
        for (const Thin::Hold& g : k->holds) all.push_back({g.body, of(g.at), q, g.point, k->desc.radius, kNone});
    }
    std::sort(all.begin(), all.end(), [](const Held& a, const Held& b) { return std::tie(a.body, a.at.x, a.thing, a.point) < std::tie(b.body, b.at.x, b.thing, b.point); });
    std::int32_t places = 0;
    for (std::size_t i = 0; i < all.size(); i++)
        for (std::size_t j = i + 1; j < all.size() && all[j].body == all[i].body && all[j].at.x - all[i].at.x < 2 * widest; j++) {
            Held &a = all[i], &b = all[j];
            if (!(length(a.at - b.at) < a.radius + b.radius) || (a.thing == b.thing && t.things[a.thing]->sheet())) continue;
            if (a.place == kNone) a.place = b.place != kNone ? b.place : places++;
            b.place = a.place;
        }
    if (!places) return;
    knotOf.assign(pt.size(), kNone);
    for (const Held& g : all) {
        if (g.place == kNone) continue;
        const Thin& k = *t.things[g.thing];
        const auto o = static_cast<std::size_t>(base[g.thing]);
        const double by = 4 * g.radius;
        for (std::size_t i = 0; i < k.count(); i++)
            if (static_cast<std::int32_t>(i) == g.point || k.restDistance2(static_cast<std::int32_t>(i), g.point) < by * by) knotOf[o + i] = g.place;
    }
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
                    g.through = through(*k, o, g, b);
                }
            }
        }
    }
    ties();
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
    }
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

// How much longer an edge gets a newton.
double ThinSolve::givesOf(const Thin& k, const Thin::Edge& e) const {
    return static_cast<double>(k.desc.stretch) * e.rest / (k.sheet() ? e.wide : 1.0);
}

// How a sheet's edge pulls, in this substep.
ThinSolve::Tie ThinSolve::tieOf(const Thin& k, std::int32_t o, const Thin::Edge& e) const {
    const double gives = givesOf(k, e);
    return {e.rest, kFirm / (h * h) * std::max(pt[static_cast<std::size_t>(o + e.a)].m, pt[static_cast<std::size_t>(o + e.b)].m), gives > 0 ? 1 / gives : 1e300};
}

// The forces on one of a sheet's points from the rest of it and what it touches, and how they stiffen as it moves.
void ThinSolve::pulls(const Thin& k, std::size_t thing, std::size_t i, D3& f, S3& s) const {
    const std::int32_t o = base[thing];
    const Lists& l = lists[thing];
    const Point& p = pt[static_cast<std::size_t>(o) + i];
    around(o + static_cast<std::int32_t>(i), false, k, o, thing, f, s);
    for (std::int32_t q = l.edgeAt[i]; q < l.edgeAt[i + 1]; q++) {
        const Lists::To& e = l.tie[static_cast<std::size_t>(q)];
        const Point& to = pt[static_cast<std::size_t>(e.to)];
        if (p.held && to.held && to.body == p.body) continue;   // (they go together)
        const D3 d = to.x - p.x;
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
}

// How much of `by` it may go at a time.
double ThinSolve::shareOf(std::size_t thing, std::size_t i, D3 by) const {
    // (Where an edge goes taut it is worked out how it pulls there only once it is there: no further past
    // that at a time than it can come back from.)
    double share = 1;
    const Lists& l = lists[thing];
    const Point& p = pt[static_cast<std::size_t>(base[thing]) + i];
    const double far2 = dot(by, by);
    for (std::int32_t q = l.edgeAt[i]; q < l.edgeAt[i + 1]; q++) {
        const Lists::To& e = l.tie[static_cast<std::size_t>(q)];
        const double may = 1.5 * Tie::kTaut * e.tie.rest;
        if (far2 < may * may) continue;
        const D3 d = pt[static_cast<std::size_t>(e.to)].x - p.x;
        const double is = length(d), then = length(d - by), top = std::max(is, e.tie.rest) + may;
        if (then > top) share = std::min(share, (top - is) / (then - is));
    }
    return share;
}

// One of a sheet's points, unless nothing about it has moved since its last turn.
bool ThinSolve::sheetPoint(Thin& k, std::size_t thing, std::size_t i) {
    const std::int32_t o = base[thing];
    const Lists& l = lists[thing];
    Point& p = pt[static_cast<std::size_t>(o) + i];
    std::atomic_ref<std::uint8_t> woken(awake[static_cast<std::size_t>(o) + i]);
    if (!woken.load(std::memory_order_relaxed)) return false;
    woken.store(0, std::memory_order_relaxed);
    const double hh = 1 / (h * h);
    D3 f = (p.to - p.x) * (p.m * hh);
    S3 s{p.m * hh, 0, 0, p.m * hh, 0, p.m * hh};
    if (p.dragged > 0) {
        f += p.n * (dot(p.flown - p.x, p.n) * p.dragged * hh);
        s += S3::about(p.n, p.dragged * hh, 0);
    }
    pulls(k, thing, i, f, s);
    D3 by = F3(s).solve(f);
    by = by * shareOf(thing, i, by);
    p.x += by;
    const double far = length(by);
    if (l.settled <= 0) shifts[static_cast<std::size_t>(o) + i] = far;
    if (far < std::max(kStill * p.radius, l.settled)) return false;
    stir(thing, o + static_cast<std::int32_t>(i));
    return true;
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
    hang(k, thing);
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
    ways(n);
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
    sinks(g);
    std::vector<std::vector<std::int32_t>> onBody;
    std::vector<std::size_t> bound;   // what is held on a body
    for (std::size_t i = 0; i < pt.size(); i++) if (pt[i].body >= 0) bound.push_back(i);
    struct Had { D3 place, turn; bool moved = true; };
    std::vector<Had> had;             // where each body was when what it holds was last carried
    const auto carried = [&] {
        if (had.size() < bodies.size()) had.resize(bodies.size(), Had{{1e300, 0, 0}, {}});
        for (std::size_t i = 0; i < bodies.size(); i++) {
            const D3 place = placeOf(bodies[i]), turn = turnOf(bodies[i]);
            Had& was = had[i];
            was.moved = place.x != was.place.x || place.y != was.place.y || place.z != was.place.z || turn.x != was.turn.x || turn.y != was.turn.y || turn.z != was.turn.z;
            was.place = place;
            was.turn = turn;
        }
        for (const std::size_t i : bound) {
            Point& p = pt[i];
            if (!had[static_cast<std::size_t>(p.body)].moved) continue;
            const D3 was = p.x;
            carry(p);
            if (!(length(p.x - was) < kStill * p.radius)) stir(thingOf(static_cast<std::int32_t>(i)), static_cast<std::int32_t>(i));
        }
    };
    for (int s = 0; s < n; s++) {
        left = T - s * h;
        for (auto& k : t.things) if (k) k->haul(h, (s + 0.5) / n);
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
            D3 go, turn;
            b.giveBy(b.force * -h, b.torque * -h, go, turn);
            b.dvel += b.gain * (1.0 / n) + go;
            b.dspin += b.whirl * (1.0 / n) + turn;
            const double u = (s + 0.5) / n, some = u * (1 - u) / (n / 6.0 + 1 / (12.0 * n));   // (all of them, 1)
            b.off += b.dvel * h + b.aside * some;
            b.turn += b.dspin * h + b.askew * some;
        }
        const double share = (s + 1.0) / n;
        each(pt.size(), [&](std::size_t i) {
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
        });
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
                    // (Not again, unless something about it has moved since: a line that lies still does not wait on a load.)
                    const auto o = awake.begin() + base[q], end = o + static_cast<std::ptrdiff_t>(k->count());
                    if (std::find(o, end, std::uint8_t{1}) == end) continue;
                    std::fill(o, end, std::uint8_t{0});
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
        // Where they had it, not only how fast: a load hangs where its rope is.
        place(b.slot, b.center, b.off, b.turn, b.vel + b.dvel, b.spin + b.dspin);
        shifted.push_back(b.slot);
        if (!now) continue;
        // (Half of the last guess and half of what it came to: a load that swings does not ring.)
        const D3 f = (b.push * (1 / T) + b.force) * 0.5, m = (b.twist * (1 / T) + b.torque) * 0.5;
        t.carried.push_back({b.slot, {f.x, f.y, f.z}, {m.x, m.y, m.z}});
    }
    takeAlong(shifted);
    std::sort(shifted.begin(), shifted.end());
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
        const b3Pos at = b3Body_GetWorldCenter(bodies[c.body].id);
        const b3Quat q = b3Body_GetRotation(bodies[c.body].id);
        c.at[0] = at.x; c.at[1] = at.y; c.at[2] = at.z;
        c.turned[0] = q.v.x; c.turned[1] = q.v.y; c.turned[2] = q.v.z; c.turned[3] = q.s;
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
