#pragma once

#include "dynamics/event_tap.h"
#include "dynamics/solid.h"

#include <bromath/quat.h>
#include <bromath/vec.h>

#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::dynamics {

using bromath::Quat;
using bromath::Vec3;
using bromath::qconjugate;
using bromath::qmul;
using bromath::qnorm;
using bromath::qrotate;
using bromath::vcross;
using bromath::vdot;
using bromath::vlen;
using bromath::vlen2;

namespace solid {

inline Vec3 mulDiag(Vec3 d, Vec3 v) { return {d.x * v.x, d.y * v.y, d.z * v.z}; }

// Where a body is, in doubles: what a step moves it is added to it without rounding to a
// float's spacing at a city's coordinates (60 um at 900 m), which, rounded, sets each body a
// little off where its joints hold it every step, and what the joints pull back the next step
// is a speed that never lets a standing building sleep. What is read from it is a float: the
// way from one body to another, or from a body to a point.
struct DVec3 {
    double x = 0, y = 0, z = 0;
    DVec3& operator+=(Vec3 v) {
        x += v.x;
        y += v.y;
        z += v.z;
        return *this;
    }
    Vec3 f() const { return Vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)}; }
};
inline Vec3 operator-(const DVec3& a, const DVec3& b) {
    return Vec3{static_cast<float>(a.x - b.x), static_cast<float>(a.y - b.y), static_cast<float>(a.z - b.z)};
}
inline Vec3 operator-(Vec3 a, const DVec3& b) {
    return Vec3{static_cast<float>(a.x - b.x), static_cast<float>(a.y - b.y), static_cast<float>(a.z - b.z)};
}

// Turned by the small rotation w (rad, world): q + 0.5 [w, 0] q, normalized. (After every
// correction: left unnormalized over a substep's many, a light, long body turned far by each
// (a roof strip 11 m long and 16 cm thick) grows its quaternion, rotates its levers longer
// than they are, and the corrections that follow drive it faster each step.)
inline Quat turned(Quat q, Vec3 w) {
    const Quat d = qmul(Quat{w.x, w.y, w.z, 0.0f}, q);
    return qnorm(Quat{q.x + 0.5f * d.x, q.y + 0.5f * d.y, q.z + 0.5f * d.z, q.w + 0.5f * d.w});
}

// A symmetric 3x3 (xx, yy, zz, xy, xz, yz): a body's inverse inertia in the world, R D R^T.
struct Sym3 {
    float xx = 0, yy = 0, zz = 0, xy = 0, xz = 0, yz = 0;
    Vec3 operator*(Vec3 v) const {
        return Vec3{xx * v.x + xy * v.y + xz * v.z, xy * v.x + yy * v.y + yz * v.z, xz * v.x + yz * v.y + zz * v.z};
    }
};
inline Sym3 worldInverseInertia(Quat q, Vec3 d) {
    // R's columns are the body's axes in the world.
    const float x = q.x, y = q.y, z = q.z, w = q.w;
    const float r00 = 1 - 2 * (y * y + z * z), r01 = 2 * (x * y - z * w), r02 = 2 * (x * z + y * w);
    const float r10 = 2 * (x * y + z * w), r11 = 1 - 2 * (x * x + z * z), r12 = 2 * (y * z - x * w);
    const float r20 = 2 * (x * z - y * w), r21 = 2 * (y * z + x * w), r22 = 1 - 2 * (x * x + y * y);
    Sym3 s;
    s.xx = r00 * r00 * d.x + r01 * r01 * d.y + r02 * r02 * d.z;
    s.yy = r10 * r10 * d.x + r11 * r11 * d.y + r12 * r12 * d.z;
    s.zz = r20 * r20 * d.x + r21 * r21 * d.y + r22 * r22 * d.z;
    s.xy = r00 * r10 * d.x + r01 * r11 * d.y + r02 * r12 * d.z;
    s.xz = r00 * r20 * d.x + r01 * r21 * d.y + r02 * r22 * d.z;
    s.yz = r10 * r20 * d.x + r11 * r21 * d.y + r12 * r22 * d.z;
    return s;
}

// The rotation (rad, world) that takes b to a: 2 vec(a conj(b)), the short way.
inline Vec3 rotationBetween(Quat a, Quat b) {
    Quat d = qmul(a, qconjugate(b));
    if (d.w < 0) d = Quat{-d.x, -d.y, -d.z, -d.w};
    return Vec3{2.0f * d.x, 2.0f * d.y, 2.0f * d.z};
}

struct Body {
    // Where it was at the step's start (in doubles), and how far it has moved in the step: a
    // substep's move (a body at rest falls 2 um in one of 1/2400 s) is far under a float's
    // spacing at a city's coordinates (60 um at 900 m), so moves are kept apart from where it
    // is, and added to it once the step is done.
    DVec3 p{};
    Vec3 d{}, v{}, w{};
    Quat q{0, 0, 0, 1};
    Vec3 dPrev{};        // d at the substep's start
    Quat qPrev{0, 0, 0, 1};
    Vec3 half{};
    Vec3 reach{};        // its bounds' half size in the world: as it rests, or at the step's start
    Vec3 invInertia{};   // local, diagonal
    Sym3 invInertiaW{};  // in the world, as it was turned at the start of the substep (awake bodies)
    float invMass = 0;   // 0: fixed
    float friction = 0.6f;
    bool asleep = false;
    bool loose = false;  // no longer joined to anything fixed
    int held = 0;        // its joints not broken
    float still = 0;     // s it has hardly moved
    DVec3 stillAt{};     // where it was, and how it was turned, when it came still
    Quat stillQ{0, 0, 0, 1};
    bool wakeNext = false;
    std::string material;
};

struct GroundTile {
    float x0 = 0, z0 = 0, cell = 1, top = 0;
    int nx = 0, nz = 0;
    std::vector<float> h;
};

// Workers that run a count of jobs, each job on one of them (the caller's thread too), and
// return once all are done. Between runs they spin a moment, then sleep.
class Pool {
public:
    explicit Pool(int threads);
    ~Pool();
    Pool(const Pool&) = delete;
    Pool& operator=(const Pool&) = delete;
    int threads() const { return static_cast<int>(workers_.size()) + 1; }
    void run(int count, const std::function<void(int)>& job);

private:
    void work();
    void drain();
    std::vector<std::thread> workers_;
    std::mutex m_;
    std::condition_variable cv_;
    std::atomic<std::uint64_t> word_{0};
    std::atomic<int> left_{0};
    const std::function<void(int)>* job_ = nullptr;
    std::atomic<bool> stop_{false};
};

// The awake bodies joined to each other (by joints that hold, or touching), solved as one:
// what is asleep or fixed is not moved by the solve, so islands are solved apart, at once.
struct Island {
    std::uint32_t bodies = 0, bodyCount = 0;        // into Impl::islandBodies
    std::uint32_t joints = 0, jointCount = 0;       // into Impl::islandJoints
    std::uint32_t contacts = 0, contactCount = 0;   // into Impl::islandContacts
};

struct Joint {
    std::uint32_t a = 0, b = 0;
    Vec3 ra{}, rb{};     // where, on each, it holds (their own frames)
    Quat rest{0, 0, 0, 1};  // b's turn as a's sees it: conj(qa) qb as joined
    Vec3 axis{};         // in a's frame: the face of a it is on
    float compression = 0, tension = 0, shear = 0, torque = 0, give = 0, bend = 0;
    float slip = 0, turn = 0;
    float force = 0, moment = 0;
    float gaveNow = 0;   // m it gave, and rad it turned, in the last step
    bool broken = false;
};

struct Contact {
    std::uint32_t a = 0, b = 0;
    Vec3 ra{}, rb{};     // on each, in their own frames
    Vec3 n{};            // world, a to b
    float depth0 = 0;    // how far they were into each other when it was found
    float lambdaN = 0;   // this substep's
    float maxLambdaN = 0;
    float approachSpeed = 0;
};

}  // namespace solid

struct Solid::Impl {
    SolidDesc desc;
    std::vector<solid::Body> bodies;
    std::vector<solid::Joint> joints;
    std::vector<std::vector<std::uint32_t>> jointsOf;   // each body's joints (two joined by one that holds do not collide)
    std::vector<solid::Contact> contacts;
    std::vector<std::uint32_t> brokenNow;
    std::vector<SolidContactEvent> contactEvents;
    std::vector<SolidBreakEvent> breakEvents;
    double simTime = 0.0;
    SolidTap tap;
    // The end of a step: simTime moved on, and what the step made kept for the tap.
    void tapStep(float dt);
    std::uint64_t steps = 0;
    SolidCounts counts{};
    int awakeNow = 0, brokenAll = 0;
    // The awake bodies, kept as they wake and sleep (for those reading them: a step finds its
    // own), and each one's place in it.
    std::vector<std::uint32_t> awakeSet, awakeAt;
    void markAwake(std::uint32_t i, bool awake);
    std::vector<solid::GroundTile> ground;   // newest first
    float groundTop = -1e30f;                // the highest of them
    float groundAt(float x, float z, Vec3& n) const;

    std::unique_ptr<solid::Pool> pool;
    std::vector<std::uint32_t> parent;   // union-find over the awake bodies, by body
    std::vector<std::uint32_t> islandOf; // each awake body's island
    std::vector<solid::Island> islands;
    std::vector<std::uint32_t> islandOrder;  // largest first
    std::vector<std::uint32_t> islandBodies, islandJoints, islandContacts;
    // Islands of this many bodies or more are solved wide (coloured, on all the workers).
    static constexpr std::uint32_t kWideIsland = 128;
    static constexpr std::uint32_t kWideShare = 8;   // ...and more than this share of the awake bodies
    std::uint32_t wideAt = kWideIsland;              // this step's
    static constexpr std::uint32_t kColours = 32;         // the colours; past them, one thread
    static constexpr std::uint32_t kBodyRun = 64;         // bodies a run, wide
    static constexpr std::uint32_t kConstraintRun = 32;   // joints or contacts a run, wide
    // A joint (first, 1), or a pair's contact points (contacts[first, first + count)), coloured.
    struct Unit {
        std::uint32_t first = 0, count = 0, colour = 0;
    };
    std::vector<std::uint64_t> colourMask;  // by body: the colours its constraints have taken
    std::vector<std::uint32_t> wideBodies;
    std::vector<Unit> units, colouredJoints, colouredContacts;         // by colour
    std::vector<std::uint32_t> jointColourStart, contactColourStart;   // kColours + 2 each
    std::vector<std::uint32_t> wakeList;   // the sleepers to wake at the next step
    std::vector<std::uint32_t> sleepers;   // the bodies a step puts to sleep
    std::vector<std::uint32_t> heldMark;   // stepTag: found held to something fixed this step
    std::uint32_t stepTag = 0;

    // The bodies at rest (asleep, or fixed) by the grid cells their bounds cover: kept as they
    // sleep and wake, so a standing city costs nothing to look up against.
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> resting;
    // The awake bodies by the cell (kAwakeCell a side) of their centres, each step: (cell,
    // body), sorted; those too big for it, apart.
    std::vector<std::pair<std::uint64_t, std::uint32_t>> awakeCells;
    std::vector<std::uint32_t> bigAwake, bigMark;  // bigMark: stepTag, big this step
    static constexpr float kAwakeCell = 8.0f;
    std::vector<std::uint32_t> awakeList;
    std::vector<std::uint32_t> seen;
    std::vector<std::uint32_t> queue;
    std::uint32_t stamp = 0;

    static constexpr float kCell = 8.0f;  // m, the resting bodies' cells

    float invMassOf(const solid::Body& b) const { return b.asleep ? 0.0f : b.invMass; }
    // (Taken as the body was turned at the start of the substep: it turns little within one.)
    Vec3 invInertiaWorld(const solid::Body& b, Vec3 n) const {
        if (b.asleep || b.invMass == 0) return Vec3{0, 0, 0};
        return b.invInertiaW * n;
    }

    // Moves a's point (world offset ra from a) and b's (rb from b) toward each other along
    // corr (b's point is to come by -corr's share, a's by +corr's): the gap closed, against
    // compliance alpha, the multiplier no more than cap. Returns the multiplier.
    // `full`: what the multiplier would have been uncapped.
    float correct(std::uint32_t ia, std::uint32_t ib, Vec3 ra, Vec3 rb, Vec3 corr, float alpha, float h2, float cap,
                  float* full);
    // Turns a by +rot's share and b by -rot's. Returns the multiplier.
    float correctTurn(std::uint32_t ia, std::uint32_t ib, Vec3 rot, float alpha, float h2, float cap, float* full);

    void collide(float dt);
    // The contacts of awakeList[from, to), and the sleepers to wake for them.
    void collideRun(std::size_t from, std::size_t to, float dt, std::vector<solid::Contact>& found,
                    std::vector<std::uint32_t>& toWake) const;
    static constexpr std::size_t kCollideRun = 32;  // awake bodies a run of the contacts' finding, at least
    std::vector<std::vector<solid::Contact>> runFound;
    std::vector<std::vector<std::uint32_t>> runWake;
    std::uint32_t find(std::uint32_t i);
    void buildIslands();
    // An island through the step's substeps, on this thread.
    void solveIsland(const solid::Island& isl, float dt);
    // The first `wide` of islandOrder (the large ones), together on all the pool's workers:
    // their joints and contacts coloured first.
    void solveWide(std::size_t wide, float dt);
    void colour(std::size_t wide);
    void integrate(solid::Body& b, float h, Vec3 g);
    void settle(solid::Body& b, float h);
    void solveJoint(std::uint32_t j, float h2);    // `pushed`: how far (m) a contact's first overlap may have been pushed out by this substep.
    void solveContact(solid::Contact& c, float h2, float pushed);
    // A joint broken in a solve, after: what collides, what wakes.
    void afterBreak(std::uint32_t j);
    // The bodies about a broken joint no longer joined to anything fixed, woken to fall.
    void wakeUnheld(std::uint32_t from);
    void wakeBody(std::uint32_t i);
    // The cells a body's bounds (grown by `grow`) cover.
    void cellRange(const solid::Body& b, float grow, int lo[3], int hi[3]) const;
    void addResting(std::uint32_t i);
    void removeResting(std::uint32_t i);
};

}  // namespace bro::dynamics
