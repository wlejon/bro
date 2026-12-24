// A step of a world's thin things: what thin_solver.cpp solves and thin_near.cpp finds.
// Only those two include it.
#pragma once

#include "dynamics/thin_solver.h"
#include "world_internal.h"
#include "team.h"

#include <cmath>
#include <cstdint>
#include <algorithm>
#include <tuple>
#include <vector>

namespace bro::dynamics {

namespace thin_detail {

struct D3 {
    double x = 0, y = 0, z = 0;
};
inline D3 operator+(D3 a, D3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline D3 operator-(D3 a, D3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline D3 operator*(D3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline D3& operator+=(D3& a, D3 b) { return a = a + b; }
inline double dot(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline D3 cross(D3 a, D3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double length(D3 a) { return std::sqrt(dot(a, a)); }
inline D3 of(const double* p) { return {p[0], p[1], p[2]}; }
inline D3 of(b3Vec3 p) { return {p.x, p.y, p.z}; }
inline b3Vec3 toB3(D3 a) { return {static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z)}; }

// How far `r` goes as it turns about `by` (its length the angle). In a series, not by the
// library's sine, which is not the same on every machine.
inline D3 turnedBy(D3 by, D3 r) {
    const double q = dot(by, by), whole = 6.283185307179586;
    if (q > 9.9) {  // more than half way round: as it is with whole turns left out
        const double a = std::sqrt(q), left = a - whole * std::round(a / whole);
        return turnedBy(by * (left / a), r);
    }
    double s = 0, c = 0;  // sin(a) / a and (1 - cos(a)) / a^2
    for (int i = 12; i > 0; i--) {
        s = 1 - s * q / ((2.0 * i) * (2.0 * i + 1));
        c = 1 - c * q / ((2.0 * i + 1) * (2.0 * i + 2));
    }
    const D3 side = cross(by, r);
    return side * s + cross(by, side) * (0.5 * c);
}

// A symmetric 3 x 3.
struct S3 {
    double xx = 0, xy = 0, xz = 0, yy = 0, yz = 0, zz = 0;
    D3 operator*(D3 v) const { return {xx * v.x + xy * v.y + xz * v.z, xy * v.x + yy * v.y + yz * v.z, xz * v.x + yz * v.y + zz * v.z}; }
    S3& operator+=(const S3& o) {
        xx += o.xx; xy += o.xy; xz += o.xz; yy += o.yy; yz += o.yz; zz += o.zz;
        return *this;
    }
    S3 operator*(double s) const { return {xx * s, xy * s, xz * s, yy * s, yz * s, zz * s}; }
    // `along` in the direction n (of length 1) and `across` in every other.
    static S3 about(D3 n, double along, double across) {
        const double d = along - across;
        return {across + d * n.x * n.x, d * n.x * n.y, d * n.x * n.z, across + d * n.y * n.y, d * n.y * n.z, across + d * n.z * n.z};
    }
    S3 inverse() const {
        const double a = yy * zz - yz * yz, b = xz * yz - xy * zz, c = xy * yz - xz * yy, i = 1 / (xx * a + xy * b + xz * c);
        return {a * i, b * i, c * i, (xx * zz - xz * xz) * i, (xy * xz - xx * yz) * i, (xx * yy - xy * xy) * i};
    }
};

// L D L^T of an S3: what solves by it stays right where one direction is stiffer than the others
// by more than the square root of what a double tells apart, which its inverse does not.
struct F3 {
    double a = 0, b = 0, c = 0, i0 = 0, i1 = 0, i2 = 0;  // L's three, D's three over one
    F3() = default;
    explicit F3(const S3& s) {
        i0 = 1 / s.xx;
        a = s.xy * i0;
        b = s.xz * i0;
        i1 = 1 / (s.yy - a * s.xy);
        const double t = s.yz - a * s.xz;
        c = t * i1;
        i2 = 1 / (s.zz - b * s.xz - c * t);
    }
    D3 solve(D3 v) const {
        const double y = v.y - a * v.x, z = (v.z - b * v.x - c * y) * i2, w = y * i1 - c * z;
        return {v.x * i0 - a * w - b * z, w, z};
    }
};

constexpr std::int32_t kNone = -1;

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
    D3 pressed, wrung;                // by what touches it, in this substep (N, N m)
    std::int32_t touches = 0;
    b3WorldTransform end = b3WorldTransform_identity;  // where its step took it
    D3 told, toldTurn;                // where it was when what touches it was last woken
    double size = 0;                  // no part of it is further from its centre
    bool moves = false;
    D3 seen;                          // its turn, when what is near was last looked for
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
    D3 lo[2] = {{1e30, 1e30, 1e30}, {1e30, 1e30, 1e30}}, hi[2] = {{-1e30, -1e30, -1e30}, {-1e30, -1e30, -1e30}};
    void take(int w, D3 a, D3 b) {
        lo[w] = {std::min(lo[w].x, a.x), std::min(lo[w].y, a.y), std::min(lo[w].z, a.z)};
        hi[w] = {std::max(hi[w].x, b.x), std::max(hi[w].y, b.y), std::max(hi[w].z, b.z)};
    }
    void take(int w, D3 x, double by) { take(w, x - D3{by, by, by}, x + D3{by, by, by}); }
    void take(const Span& o) { for (int w = 0; w < 2; w++) take(w, o.lo[w], o.hi[w]); }
    bool same(const Span& o) const {
        bool all = true;
        for (int w = 0; w < 2; w++)
            all = all && lo[w].x == o.lo[w].x && lo[w].y == o.lo[w].y && lo[w].z == o.lo[w].z && hi[w].x == o.hi[w].x && hi[w].y == o.hi[w].y && hi[w].z == o.hi[w].z;
        return all;
    }
    // (Apart the same way at both ends of the time, they are apart all through it.)
    bool apart(const Span& o) const {
        return (lo[0].x > o.hi[0].x && lo[1].x > o.hi[1].x) || (o.lo[0].x > hi[0].x && o.lo[1].x > hi[1].x) ||
               (lo[0].y > o.hi[0].y && lo[1].y > o.hi[1].y) || (o.lo[0].y > hi[0].y && o.lo[1].y > hi[1].y) ||
               (lo[0].z > o.hi[0].z && lo[1].z > o.hi[1].z) || (o.lo[0].z > hi[0].z && o.lo[1].z > hi[1].z);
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
        // What of them stays as it is through a step, by point (rows()): its edges, and what its bends come to
        // together: each other point's pull on it is `by` times how far off it is.
        struct To { std::int32_t to; Tie tie; };
        struct Pull { std::int32_t to; double by; };
        std::vector<To> tie;
        std::vector<Pull> pull;
        std::vector<std::int32_t> pullAt, shaped, shapedAt;  // (and the bends that keep a shape, which are not so simple)
        std::vector<double> stiff;                           // against bending
    };
    std::vector<std::uint8_t> awake;  // points of sheets that something about has moved since they were last seen to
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
    void colours();
    void rows();
    struct Groups {                   // of a sheet, cut into parts: group g's points in part p from at[g * parts + p] on; those worked out one by one
        std::vector<std::int32_t> points, at, alone;
        std::vector<std::uint64_t> meets;   // by part: the others that have a point one of its own feels
    };
    std::vector<Groups> groups;       // by thing
    std::vector<std::uint8_t> colour; // by point
    void solve();
    void tell();   // World::contacts
    void doubtful();  // World::warnings, as a step begins and as it ends
    void strained();
    std::vector<Contact> heldIn;      // what held points met as the step began
    bool sheetPoint(Thin& k, std::size_t thing, std::size_t i);  // whether it moved
    void parts();
    void nearSelf();

    // thin_pairs.cpp
    void findPairs();
    void pairs();
    bool pairsOf();
    bool astray(std::size_t i) const;
    void expect(std::size_t i);
    void box(thin_detail::Element& e) const;
    bool nears(const thin_detail::Couple& c, double by) const;
    void meet(std::int32_t i, std::int32_t j, std::vector<thin_detail::Couple>& out) const;
    struct Tree {
        std::vector<std::int32_t> order;
        std::vector<thin_detail::Span> box;   // box[i] about box[2 i] and box[2 i + 1]; the lots' own from `lots` on
        std::size_t lots = 1;
    };
    Tree grow(const std::vector<std::int32_t>& those) const;
    template <class Of>
    void among(const Tree& one, const Tree& other, const Of& which);
    Tree trees[6];                    // of edges, points and triangles; then of the led ones of each
    std::vector<std::int32_t> lotOf, strays;  // each element's lot in its tree; points not where they were going
    thin_detail::Span others;         // about all that is not led
    D3 goes;                          // how all of them went together then

    // thin_near.cpp
    void inside(const std::vector<ThinSolver::Kept>& old, const std::vector<bool>& taken);

    void tears();   // thin_tear.cpp

    // thin_solver.cpp
    void gather();
    void air();                       // thin_air.cpp
    void carriedAir(const Thin& k, std::size_t o);
    void sinks(std::vector<D3>& g) const;   // what of their weight water does not bear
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
