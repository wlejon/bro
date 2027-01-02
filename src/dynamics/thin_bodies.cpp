// The bodies a step of the thin things moves: what they weigh to them, and where what holds to
// them and presses on them leaves them (thin_solver.cpp has the step itself).
#include "thin_solve.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;
using namespace thin_detail;

namespace {

constexpr double kStill = 3e-5;       // of its radius: a point that moves less has settled

// All that resists a body's going and turning, to be solved at once.
struct Whole {
    double a[6][7] = {};
    Whole() = default;
    Whole(const Body& b, double h) {
        const double hh = 1 / (h * h);
        if (b.jointed) {
            for (int i = 0; i < 6; i++) for (int j = 0; j < 6; j++) a[i][j] = b.whole.a[i][j] * hh;
            return;
        }
        rows(S3{b.mass, 0, 0, b.mass, 0, b.mass} * hh, 0, 0);
        rows(b.inertia * hh, 3, 3);
    }
    void rows(const S3& s, int row, int col) {
        const double v[3][3] = {{s.xx, s.xy, s.xz}, {s.xy, s.yy, s.yz}, {s.xz, s.yz, s.zz}};
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) a[row + i][col + j] += v[i][j];
    }
    void add(const Whole& o) { for (int i = 0; i < 6; i++) for (int j = 0; j < 6; j++) a[i][j] += o.a[i][j]; }
    // What does so by `s` at `r` from its centre. With J = [1, -[r]x]: its own part, what it does to the
    // turning, and that turning's.
    void add(const S3& s, D3 r) {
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
    void solve(D3 f, D3 m, D3& go, D3& turn) {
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
        go = {x[0], x[1], x[2]};
        turn = {x[3], x[4], x[5]};
    }
};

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
        const b3Pos c = b3Body_GetWorldCenter(r.id);
        b.center = {c.x, c.y, c.z};
        const b3AABB box = b3Body_ComputeAABB(r.id);
        for (int e = 0; e < 8; e++) {
            const D3 corner{e & 1 ? box.upperBound.x : box.lowerBound.x, e & 2 ? box.upperBound.y : box.lowerBound.y, e & 4 ? box.upperBound.z : box.lowerBound.z};
            b.size = std::max(b.size, length(corner - b.center));
        }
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
            if (!r.joints.empty()) onJoints(b, r);
        }
    }
    bodies.push_back(b);
    return at;
}

S3 ThinSolve::massOf(const Point& p) const {
    const double hh = 1 / (h * h);
    if (!p.held) return S3::about({1, 0, 0}, p.m * hh, p.m * hh);
    const Body& b = bodies[static_cast<std::size_t>(p.body)];
    const auto goes = [&](D3 e) {
        D3 go, turn;
        b.giveBy(e, cross(p.arm, e), go, turn);
        return go + cross(turn, p.arm);
    };
    const D3 x = goes({1, 0, 0}), y = goes({0, 1, 0}), z = goes({0, 0, 1});
    return S3{x.x, y.x, z.x, y.y, z.y, z.z}.inverse() * hh;
}

// Each body goes from where its step found it to where that left it, by `n` substeps: with its speeds changing
// evenly, and what that leaves it short of its place made up smoothly between. (A motor or a blow gives a body its
// speed at once. Taken as evenly given, it would begin beside where it was, and pull at what is held on it there.)
void ThinSolve::ways(int n) {
    for (const ThinSolver::Carry& c : t.carried) {
        const std::int32_t i = bodyOf(c.body);
        if (i < 0) continue;
        Body& b = bodies[static_cast<std::size_t>(i)];
        if (!(b.mass > 0)) continue;
        b.gain = b.vel - of(b3Vec3{c.vel[0], c.vel[1], c.vel[2]});
        b.whirl = b.spin - of(b3Vec3{c.spin[0], c.spin[1], c.spin[2]});
        b.dvel = b.gain * -1.0;
        b.dspin = b.whirl * -1.0;
        const b3Quat was{{c.turned[0], c.turned[1], c.turned[2]}, c.turned[3]}, by = b3MulQuat(was, b3Conjugate(b.end.q));
        const double sine = length(of(by.v)), angle = 2 * std::atan2(sine, std::abs(static_cast<double>(by.s))) * (by.s < 0 ? -1 : 1);
        b.off = of(c.at) - b.center + b.vel * T;
        b.turn = (sine > 1e-9 ? of(by.v) * (angle / sine) : of(by.v) * 2.0) + b.spin * T;
        const double evenly = T * (n - 1.0) / (2.0 * n);   // (what `gain` takes back of itself, substep by substep)
        b.aside = b.gain * evenly - b.off;
        b.askew = b.whirl * evenly - b.turn;
    }
}

// A held point to where its body has it.
void ThinSolve::carry(Point& p) {
    const Body& b = bodies[static_cast<std::size_t>(p.body)];
    p.arm = p.r + turnedBy(turnOf(b), p.r);
    p.x = placeOf(b) + p.arm;
}

void ThinSolve::pushBody(Body& b, D3 r, D3 force) {
    const D3 by = force * h;
    D3 lin, ang;
    b.giveBy(by, cross(r, by), lin, ang);
    b.dvel += lin;
    b.dspin += ang;
    b.off += lin * h;
    b.turn += ang * h;
    b.push += by;
    b.twist += cross(r, by);
}

void ThinSolve::stirBy(Body& b, const std::vector<std::int32_t>& by) {
    const double gone = length(b.off - b.told) + length(b.turn - b.toldTurn) * b.size;
    std::atomic<bool> all{true};
    each(by.size(), [&](std::size_t i) {
        const Contact& c = contacts[static_cast<std::size_t>(by[i])];
        if (gone < kStill * pt[static_cast<std::size_t>(c.p[0])].radius) { all.store(false, std::memory_order_relaxed); return; }
        for (int e = 0; e < c.points; e++) std::atomic_ref(awake[static_cast<std::size_t>(c.p[e])]).store(1, std::memory_order_relaxed);
    });
    if (all) b.told = b.off, b.toldTurn = b.turn;
}

// A body goes and turns, by what is given it.
void ThinSolve::moved(Body& b, D3 go, D3 turn) {
    b.off += go;
    b.turn += turn;
    b.dvel += go * (1 / h);
    b.dspin += turn * (1 / h);
    D3 f, m;
    b.takes(go * (1 / h), turn * (1 / h), f, m);
    b.push += f;
    b.twist += m;
}

// A body to where what touches it leaves it.
void ThinSolve::press(std::int32_t body, const std::vector<std::int32_t>& by) {
    Body& b = bodies[static_cast<std::size_t>(body)];
    if (!(b.mass > 0) || by.empty()) return;
    Whole a(b, h);
    D3 f = b.pressed * -1.0, m = b.wrung * -1.0;
    // (In lots of so many however many threads there are, so that they add up to the same.)
    constexpr std::size_t kLot = 48;
    struct Part { D3 f, m; Whole a; };
    std::vector<Part> parts((by.size() + kLot - 1) / kLot);
    team.run(parts.size(), [&](std::size_t lot) {
        Part& p = parts[lot];
        for (std::size_t i = lot * kLot; i < std::min(by.size(), (lot + 1) * kLot); i++) {
            const Contact& c = contacts[static_cast<std::size_t>(by[i])];
            double across;
            const D3 g = forceOf(c, across) * -1.0;
            if (across == 0 && dot(g, g) == 0) continue;
            p.f += g;
            p.m += cross(c.arm, g);
            p.a.add(S3::about(c.n, c.stiff, across), c.arm);
        }
    });
    for (const Part& p : parts) f += p.f, m += p.m, a.add(p.a);
    D3 go, turn;
    a.solve(f, m, go, turn);
    D3 took, turned;
    b.takes(go * (1 / (h * h)), turn * (1 / (h * h)), took, turned);
    b.pressed += took;
    b.wrung += turned;
    moved(b, go, turn);
}

// The bodies a sheet is held to, each to where all that pulls on it leaves it, at once: were each point to
// move it by itself, not knowing of the others, a light one (a boom, a hoop) would never come to rest.
void ThinSolve::hang(const Thin& k, std::size_t thing) {
    const std::vector<std::int32_t>& hung = groups[thing].hung;
    const auto o = static_cast<std::size_t>(base[thing]);
    for (std::size_t from = 0, to = 0; from < hung.size(); from = to) {
        const std::int32_t body = pt[o + static_cast<std::size_t>(hung[from])].body;
        bool any = false;
        for (to = from; to < hung.size(); to++) {
            const std::size_t at = o + static_cast<std::size_t>(hung[to]);
            if (pt[at].body != body) break;
            any = any || awake[at];
            awake[at] = 0;
        }
        if (!any) continue;
        Body& b = bodies[static_cast<std::size_t>(body)];
        Whole a(b, h);
        D3 f, m;
        pulled.resize(to - from);
        for (std::size_t q = from; q < to; q++) {
            const auto i = static_cast<std::size_t>(hung[q]);
            const Point& p = pt[o + i];
            auto& [by, s] = pulled[q - from];
            by = p.given * -1.0;
            s = {};
            pulls(k, thing, i, by, s);
            f += by;
            m += cross(p.arm, by);
            a.add(s, p.arm);
        }
        D3 go, turn;
        a.solve(f, m, go, turn);
        double share = 1, far = 0;
        for (std::size_t q = from; q < to; q++) {
            const auto i = static_cast<std::size_t>(hung[q]);
            share = std::min(share, shareOf(thing, i, go + cross(turn, pt[o + i].arm)));
        }
        for (std::size_t q = from; q < to; q++) {
            Point& p = pt[o + static_cast<std::size_t>(hung[q])];
            const D3 by = go + cross(turn, p.arm);
            p.given += (pulled[q - from].first - pulled[q - from].second * by) * share;
            far = std::max(far, length(by) * share);
        }
        moved(b, go * share, turn * share);
        if (far >= std::max(kStill * k.desc.radius, lists[thing].settled)) restless = true;
    }
}

}  // namespace bro::dynamics
