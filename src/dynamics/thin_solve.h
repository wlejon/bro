// A step of a world's thin things: what thin_solver.cpp solves and thin_near.cpp finds.
// Only those two include it.
#pragma once

#include "dynamics/thin_solver.h"
#include "world_internal.h"
#include "team.h"
#include "thin_math.h"

#include <bromath/simd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <tuple>
#include <vector>

namespace bro::dynamics {

namespace thin_detail {

constexpr std::int32_t kNone = -1;

// How something goes and turns by a force and a torque, or the other way about: six by six, going first.
struct Six {
    double a[6][6] = {};
    Six inverse() const;
    void of(D3 go, D3 turn, D3& f, D3& m) const {
        const double v[6] = {go.x, go.y, go.z, turn.x, turn.y, turn.z};
        double o[6] = {};
        for (int i = 0; i < 6; i++) for (int j = 0; j < 6; j++) o[i] += a[i][j] * v[j];
        f = {o[0], o[1], o[2]};
        m = {o[3], o[4], o[5]};
    }
};

struct Body {
    std::uint32_t slot = 0;
    b3BodyId id = b3_nullBodyId;
    double mass = 0;                  // 0: nothing moves it
    S3 inertia, invInertia;           // in the world
    D3 center, vel, spin;             // at the end of the step
    D3 dvel, dspin;                   // what the thin things have changed of them
    D3 off, turn;                     // and how far that has taken it
    D3 push, twist;                   // all they gave it (N s, about its centre)
    D3 force, torque;                 // what was carried through its step
    D3 gain, whirl;                   // what its step changed of its speeds
    D3 aside, askew;                  // how far its way there was from that of speeds that changed evenly
    D3 pressed, wrung;                // by what touches it, in this substep (N, N m)
    std::int32_t touches = 0;
    b3WorldTransform end = b3WorldTransform_identity;  // where its step took it
    D3 told, toldTurn;                // where it was when what touches it was last woken
    double size = 0;                  // no part of it is further from its centre
    bool moves = false;
    D3 seen;                          // its turn, when what is near was last looked for
    bool jointed = false;             // it resists with what it is jointed to (thin_joints.cpp): by `whole`, and gives by `gives`
    Six whole, gives;
    std::vector<std::pair<std::uint32_t, Six>> others;   // those, by slot, and how each goes and turns as this one does
    // What a force and a torque about its centre do to its speeds, and what it takes to do that.
    void giveBy(D3 f, D3 m, D3& go, D3& turn) const {
        if (jointed) return gives.of(f, m, go, turn);
        go = f * (1 / mass);
        turn = invInertia * m;
    }
    void takes(D3 go, D3 turn, D3& f, D3& m) const {
        if (jointed) return whole.of(go, turn, f, m);
        f = go * mass;
        m = inertia * turn;
    }
};

struct alignas(64) Point {            // (no two threads write to one line)
    D3 x, p, to, v;                   // place, place at the substep's start, where it would go by itself, speed
    D3 last, gain;                    // its speed as the last substep left it, and how fast that has been changing
    double m = 0;
    std::int32_t body = kNone;        // held by it, `r` from its centre
    D3 arm;                           // `r` as the body has turned by now
    D3 r, given;                      // and what it has given that in this substep (N)
    D3 from, at;                      // held in the world
    bool held = false;
    float radius = 0, friction = 0;
    D3 n, flown;                      // across the sheet, and where what goes with it there would take it
    double dragged = 0;               // and how much of that there is (kg)
    double level = 0;                 // of the water's surface over it, and how that runs there (as the step began)
    D3 runs;
};

// What touches: a point and a body's surface, the inside of an edge and a body's surface, two
// edges, or a point and a triangle.
struct Contact {
    enum Kind : std::uint8_t { Surface, Edges, Face };
    Kind kind = Surface;
    std::uint8_t points = 1;
    bool own = false;                 // a cord with itself
    bool gone = false, met = false;   // past each other; n is known
    std::int32_t p[4] = {kNone, kNone, kNone, kNone};
    std::int32_t body = kNone;
    double k[4] = {0, 0, 0, 0};       // its points' shares: the first side's more than 0, the second's less
    double apart = 0, friction = 0;
    double stiff = 0;                 // N/m
    double least = 0;                 // how far from apart it may still be (what was too deep comes out slowly)
    D3 n;                             // from the second side to the first
    D3 at, arm;                       // the body's surface as the substep began: the place, and from the body's centre
    D3 was;                           // how the two lay as the substep began
    D3 force;                         // on the first side (N)
    std::uint64_t key = 0;
};

// What may come to touch: a Contact with only what it is, for there are many times more of them.
struct Couple {
    std::int32_t p[4];
    std::uint64_t key;
    double apart;
    float friction;
    Contact::Kind kind;
    bool own;
};

// The box something is in now, and the one it will be in when pairs are looked for again: between
// the two it goes straight from one to the other.
struct Span {
    // The least of x, y and z now, and then; the most of them likewise, less than nothing for more: so the
    // least of each of two is about both. Rounded outward.
    float at[12] = {1e30f, 1e30f, 1e30f, 1e30f, 1e30f, 1e30f, 1e30f, 1e30f, 1e30f, 1e30f, 1e30f, 1e30f};
    void take(int w, D3 x, double by) {
        const auto out = [](double v) { return static_cast<float>(v - std::abs(v) * 1.2e-7); };
        const float now[6] = {out(x.x - by), out(x.y - by), out(x.z - by), out(-x.x - by), out(-x.y - by), out(-x.z - by)};
        for (int k = 0; k < 3; k++) at[3 * w + k] = std::min(at[3 * w + k], now[k]), at[6 + 3 * w + k] = std::min(at[6 + 3 * w + k], now[3 + k]);
    }
    void take(const Span& o) { for (int k = 0; k < 12; k++) at[k] = std::min(at[k], o.at[k]); }
    bool same(const Span& o) const { return std::equal(at, at + 12, o.at); }
    // (Apart the same way at both ends of the time, they are apart all through it.)
    bool apart(const Span& o) const {
        int over[6], under[6], any = 0;
        for (int k = 0; k < 6; k++) over[k] = at[k] + o.at[6 + k] > 0, under[k] = o.at[k] + at[6 + k] > 0;
        for (int k = 0; k < 3; k++) any |= (over[k] & over[k + 3]) | (under[k] & under[k + 3]);
        return any != 0;
    }
};

// So many of them side by side, to be looked at together.
constexpr std::size_t kLeaf = 4;
struct Spans {
    float at[12][kLeaf];
    Spans() { for (auto& k : at) for (float& v : k) v = 1e30f; }
    void set(std::size_t i, const Span& o) { for (int k = 0; k < 12; k++) at[k][i] = o.at[k]; }
    void take(std::size_t i, const Span& o) { for (int k = 0; k < 12; k++) at[k][i] = std::min(at[k][i], o.at[k]); }
    Span all() const { Span o; for (std::size_t i = 0; i < kLeaf; i++) o.take(of(i)); return o; }
    Span of(std::size_t i) const { Span o; for (int k = 0; k < 12; k++) o.at[k] = at[k][i]; return o; }
    // Which are not apart from it: a bit each.
    unsigned near(const Span& o) const {
        using V = bromath::Simd4f;
        static_assert(kLeaf == 4);
        // How far apart: the way they are most, the less of now and then.
        V most(-1.0f);
        for (int k = 0; k < 3; k++) {
            const V over = simdMin(V::load(at[k]) + V(o.at[6 + k]), V::load(at[k + 3]) + V(o.at[9 + k]));
            const V under = simdMin(V::load(at[6 + k]) + V(o.at[k]), V::load(at[9 + k]) + V(o.at[k + 3]));
            most = simdMax(most, simdMax(over, under));
        }
        float apart[kLeaf];
        most.store(apart);
        unsigned is = 0;
        for (std::size_t i = 0; i < kLeaf; i++) is |= static_cast<unsigned>(!(apart[i] > 0)) << i;
        return is;
    }
};

// An edge, a point or a triangle.
struct Element {
    std::int32_t a, b, c, thing, edge;
    std::uint32_t id;
    float reach;
    Span in;
};

// The nearest places of two edges: s along a-b, t along c-d.
void nearestOfEdges(D3 a, D3 b, D3 c, D3 d, double& s, double& t);
// The nearest place of a triangle to p, as shares of its corners.
void nearestOfFace(D3 p, D3 a, D3 b, D3 c, double out[3]);

}  // namespace thin_detail

struct ThinSolve {
    using D3 = thin_detail::D3;
    using S3 = thin_detail::S3;
    using Body = thin_detail::Body;
    using Point = thin_detail::Point;
    using Contact = thin_detail::Contact;

    const World& world;
    World::Impl& w;
    ThinSolver& t;
    double T, h = 0, left = 0;        // the step, a substep, and what is left of the step
    std::vector<Point> pt;
    std::vector<Body> bodies;
    std::vector<std::int32_t> bodyAt; // slot -> bodies
    std::vector<std::int32_t> base;   // thing -> its first point
    // By point: which place it is near where several are held as one (a shackle, a masthead, a peg), or kNone.
    // What is near the same one does not touch there: it could not but be in one another. Empty: no such place.
    std::vector<std::int32_t> knotOf;
    void ties();
    double through(const Thin& k, std::size_t o, const Thin::Hold& g, const Body& b) const;
    std::size_t thingOf(std::int32_t i) const { return static_cast<std::size_t>(std::upper_bound(base.begin(), base.end(), i) - base.begin()) - 1; }
    std::vector<Contact> contacts;
    std::vector<std::int32_t> ofPoint, first;  // the contacts of each point: ofPoint[first[i] .. first[i + 1]]
    std::vector<thin_detail::Couple> couples;  // what may touch until a point is further than its `roam` from where it was going when `listed`
    // Edges, then points, then triangles: from `points` and `faces` on. In each, those of the things that
    // are led come last: from `led[0]`, `led[1]` and `led[2]` on.
    std::vector<thin_detail::Element> elements;
    std::size_t points = 0, faces = 0, led[3] = {0, 0, 0};
    std::vector<D3> listed, going;    // where each point was then, and its speed
    int since = 0, until = 0;         // substeps since then, and how many it was for
    std::vector<double> roam;
    // How a sheet's edge pulls at a length. About its own it is as firm as is worked out well; drawn out,
    // it goes taut as cloth does, its pull e times as great with each kTaut of its length more. So a
    // great load draws it out by a few hundredths, however light its points are. That goes by its length
    // alone: made firmer after a pull instead, a substep late, a sheet shakes itself to pieces.
    struct Tie {
        static constexpr double kTaut = 0.008, kMost = 8;   // (and from kMost of those on straight)
        double rest, firm, most;      // most: N/m, of what gives (`stretch`)
        double pull(double is, double& slope) const {
            const double by = is - rest, taut = kTaut * rest;
            slope = std::min(firm, most);
            double f = slope * by;
            if (by < 0.1 * taut) return f;
            const double to = std::min(by, kMost * taut), up = std::exp(to / taut), down = 1 / up;
            const double stiff = firm * 0.5 * (up + down), g = firm * taut * 0.5 * (up - down) + stiff * (by - to);
            if (!(g < most * by)) { slope = most; return most * by; }
            slope = stiff;
            return g;
        }
    };
    struct Lists {                    // a sheet's edges and bends by point, and the points they tie it to
        double settled = 0;   // m: what goes less than this in a pass has settled
        bool led = false;     // all of it is held in the world: it is where it is led, whatever it meets
        std::vector<std::int32_t> edge, edgeAt, bend, bendAt, tied, tiedAt;
        std::vector<std::int32_t> face, faceAt;   // the faces a point is a corner of: which of all their corners it is
        // What of them stays as it is through a step, by point (rows()): its edges, and what its bends come to
        // together: each other point's pull on it is `by` times how far off it is.
        struct To { std::int32_t to; Tie tie; };
        struct Pull { std::int32_t to; double by; };
        std::vector<To> tie;
        std::vector<Pull> pull;
        std::vector<std::int32_t> pullAt, shaped, shapedAt;  // (and the bends that keep a shape, which are not so simple)
        std::vector<double> stiff;                           // against bending
    };
    std::vector<std::uint8_t> awake;  // points that something about has moved since they were last seen to
    std::vector<Lists> lists;
    std::vector<double> shifts;       // how far each point went in the substep's first pass
    void settle(std::size_t thing);
    bool restless = false;            // something still moved in the last pass
    std::vector<S3> diag, over, band, beside; // cord()'s
    std::vector<thin_detail::F3> solved;
    std::vector<D3> rhs, dir, go, loop[3];
    std::vector<double> hard, taut, lengths;

    std::int32_t bodyOf(std::uint32_t slot);
    // Where a body's centre is now, and how it has turned from where its step took it.
    D3 placeOf(const Body& b) const { return b.center + b.off - b.vel * left; }
    D3 turnOf(const Body& b) const { return b.turn - b.spin * left; }
    b3WorldTransform poseNow(const Body& b) const;
    void ways(int n);
    // A contact's place on its body's surface, now.
    D3 surfaceOf(const Contact& c) const {
        const Body& b = bodies[static_cast<std::size_t>(c.body)];
        return placeOf(b) + c.arm + turnedBy(turnOf(b) - b.seen, c.arm);
    }

    // thin_near.cpp
    void near();
    void keep();
    void nearBodies();
    // job(from, to, out) over [0, n) in lots, at once on the world's threads; what each lot found
    // follows on `into` in the lots' order, so it is the same however many threads there are.
    template <class What, class Job>
    void gatherAll(std::size_t n, std::size_t lot, std::vector<What>& into, const Job& job) {
        auto& found = std::get<std::vector<std::vector<What>>>(lotsOf);
        const std::size_t lots = (n + lot - 1) / lot;
        if (found.size() < lots) found.resize(lots);
        team.run(lots, [&](std::size_t i) {
            found[i].clear();
            job(i * lot, std::min(n, (i + 1) * lot), found[i]);
        });
        for (std::size_t i = 0; i < lots; i++) into.insert(into.end(), found[i].begin(), found[i].end());
    }
    std::tuple<std::vector<std::vector<Contact>>, std::vector<std::vector<thin_detail::Couple>>> lotsOf;
    Team team;
    // job(i) for each i in [0, many), at once, in lots.
    template <class Job>
    void each(std::size_t many, const Job& job) {
        constexpr std::size_t lot = 200;
        team.run((many + lot - 1) / lot, [&](std::size_t q) { for (std::size_t i = q * lot; i < std::min(many, (q + 1) * lot); i++) job(i); });
    }
    void colours();
    void rows();
    struct Groups {                   // of a sheet, cut into parts: group g's points in part p from at[g * parts + p] on; those worked out one by one
        std::vector<std::int32_t> points, at, alone;
        std::vector<std::int32_t> hung;     // those held to bodies that move, by body
        std::vector<std::uint64_t> meets;   // by part: the others that have a point one of its own feels
    };
    std::vector<Groups> groups;       // by thing
    std::vector<std::uint8_t> colour; // by point
    void solve();
    void tell();   // World::contacts
    void doubtful();  // World::warnings, as a step begins and as it ends
    void strained();
    // Of each point, then each edge: nothing is near it until so much of `roved` has gone by, or (0) it is to be
    // looked at closely, or (less) nothing is known. `roved`: by how much at most a point and a body came nearer.
    std::vector<double> clear;
    double roved = 0;
    std::size_t rovers = 0;          // how many bodies there were when that was looked for
    std::vector<Contact> heldIn;      // what held points met as the step began
    bool sheetPoint(Thin& k, std::size_t thing, std::size_t i);  // whether it moved
    void pulls(const Thin& k, std::size_t thing, std::size_t i, D3& f, S3& s) const;
    double shareOf(std::size_t thing, std::size_t i, D3 by) const;
    void hang(const Thin& k, std::size_t thing);
    void moved(Body& b, D3 go, D3 turn);
    std::vector<std::pair<D3, S3>> pulled;  // hang()'s: each held point's force and how it stiffens
    void parts();
    void nearSelf();

    // thin_pairs.cpp
    void findPairs();
    std::vector<std::uint8_t> lone;   // by thing: no thin thing can touch it, nor it itself
    void pairs();
    bool pairsOf();
    bool astray(std::size_t i) const;
    void expect(std::size_t i);
    void box(thin_detail::Element& e) const;
    bool nears(const thin_detail::Couple& c, double by) const;
    void meet(std::int32_t i, std::int32_t j, std::vector<thin_detail::Couple>& out) const;
    struct Tree {
        std::vector<std::int32_t> order;
        // Their own boxes, as they stand in `order`; then a box about each lot of those, a lot at a time; and so
        // on up to one lot.
        std::vector<std::vector<thin_detail::Spans>> level;
    };
    Tree grow(const std::vector<std::int32_t>& those) const;
    template <class Of>
    void among(const Tree& one, const Tree& other, const Of& which);
    Tree trees[6];                    // of edges, points and triangles; then of the led ones of each
    std::vector<std::int32_t> inOrder, strays;  // each element's place in its tree's order; points not where they were going
    thin_detail::Span others;         // about all that is not led
    D3 goes;                          // how all of them went together then

    // thin_near.cpp
    void inside(const std::vector<ThinSolver::Kept>& old, const std::vector<bool>& taken);

    void tears();   // thin_tear.cpp

    // thin_solver.cpp
    void gather();
    void air();                       // thin_air.cpp
    void sheetAir(const Thin& k, std::size_t thing, std::size_t o);
    struct About { D3 n, gives; double area = 0, w = 0, runs = 0, evened = 0, bent = 0; };       // a sheet's point
    struct Flow { D3 twice, n, v; double area2 = 0, across = 0, along = 0, dw = 0, dl = 0, share[3] = {}; };  // and its faces
    std::vector<About> about;
    std::vector<Flow> flows;
    void sinks(std::vector<D3>& g);         // what of their weight water does not bear
    double wet(const Point& p) const;       // how much of it is under water
    struct Round { D3 v; double density; }; // what is round a point
    Round round(const Thin& k, std::size_t o, std::size_t i) const;
    std::vector<Round> rounds;
    void touch();
    D3 forceOf(const Contact& c, double& across) const;
    void around(std::int32_t i, bool cord, const Thin& k, std::int32_t o, std::size_t thing, D3& f, S3& s) const;
    void bendOf(const Thin& k, const Thin::Bend& b, std::int32_t o, int e, bool cord, D3& f, S3& s) const;
    S3 massOf(const Point& p) const;
    void carry(Point& p);
    void stir(std::size_t thing, std::int32_t i);   // a point has moved: what that is felt by is awake
    void onJoints(Body& b, const world_detail::BodyRec& r) const;   // thin_joints.cpp
    void takeAlong(std::vector<std::uint32_t>& shifted) const;
    void place(std::uint32_t slot, D3 center, D3 go, D3 turn, D3 vel, D3 spin) const;
    void stirBy(Body& b, const std::vector<std::int32_t>& by);
    void pushBody(Body& b, D3 r, D3 force);
    void cord(Thin& k, std::size_t thing, std::size_t from, std::size_t n, bool ring);
    Tie tieOf(const Thin& k, std::int32_t o, const Thin::Edge& e) const;
    double givesOf(const Thin& k, const Thin::Edge& e) const;
    void sheet(Thin& k, std::size_t thing, bool forward);
    void press(std::int32_t body, const std::vector<std::int32_t>& by);
    void speeds();
    void finish();
    void run();
};

}  // namespace bro::dynamics
