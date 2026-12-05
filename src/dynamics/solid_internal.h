#pragma once

#include "dynamics/solid.h"

#include <bromath/quat.h>
#include <bromath/vec.h>

#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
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

// Turned by the small rotation w (rad, world): q + 0.5 [w, 0] q.
inline Quat turned(Quat q, Vec3 w) {
    const Quat d = qmul(Quat{w.x, w.y, w.z, 0.0f}, q);
    return qnorm(Quat{q.x + 0.5f * d.x, q.y + 0.5f * d.y, q.z + 0.5f * d.z, q.w + 0.5f * d.w});
}

// The rotation (rad, world) that takes b to a: 2 vec(a conj(b)), the short way.
inline Vec3 rotationBetween(Quat a, Quat b) {
    Quat d = qmul(a, qconjugate(b));
    if (d.w < 0) d = Quat{-d.x, -d.y, -d.z, -d.w};
    return Vec3{2.0f * d.x, 2.0f * d.y, 2.0f * d.z};
}

struct Body {
    Vec3 p{}, v{}, w{};
    Quat q{0, 0, 0, 1};
    Vec3 pPrev{};
    Quat qPrev{0, 0, 0, 1};
    Vec3 half{};
    Vec3 invInertia{};   // local, diagonal
    float invMass = 0;   // 0: fixed
    float friction = 0.6f;
    bool asleep = false;
    bool loose = false;  // no longer joined to anything fixed
    int held = 0;        // its joints not broken
    int still = 0;       // steps it has hardly moved
    bool wakeNext = false;
};

struct Joint {
    std::uint32_t a = 0, b = 0;
    Vec3 ra{}, rb{};     // where, on each, it holds (their own frames)
    Quat rest{0, 0, 0, 1};  // b's turn as a's sees it: conj(qa) qb as joined
    Vec3 axis{};         // in a's frame: the face of a it is on
    float compression = 0, tension = 0, shear = 0, torque = 0, give = 0, bend = 0;
    float slip = 0, turn = 0;
    float force = 0, moment = 0;
    float use = 0;       // the most of any of its strengths it bore in the last step (0..1)
    bool broken = false;
};

struct Contact {
    std::uint32_t a = 0, b = 0;
    Vec3 ra{}, rb{};     // on each, in their own frames
    Vec3 n{};            // world, a to b
    float depth0 = 0;    // how far they were into each other when it was found
    float lambdaN = 0;   // this substep's
};

}  // namespace solid

struct Solid::Impl {
    SolidDesc desc;
    std::vector<solid::Body> bodies;
    std::vector<solid::Joint> joints;
    std::vector<std::vector<std::uint32_t>> jointsOf;   // each body's joints
    std::unordered_set<std::uint64_t> joined;           // pairs an unbroken joint holds: they do not collide
    std::vector<solid::Contact> contacts;
    std::vector<std::uint32_t> brokenNow;
    bool brokeThisStep = false;
    SolidCounts counts{};

    // The bodies at rest (asleep, or fixed) by the grid cells their bounds cover: kept as they
    // sleep and wake, so a standing city costs nothing to look up against.
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> resting;
    // The awake bodies by cell, each step: (cell << 32 | body), sorted.
    std::vector<std::pair<std::uint64_t, std::uint32_t>> awakeCells;
    std::vector<std::uint32_t> awakeList;
    std::vector<std::uint32_t> seen;
    std::vector<std::uint32_t> queue;
    std::uint32_t stamp = 0;

    static constexpr float kCell = 4.0f;
    static std::uint64_t pairKey(std::uint32_t a, std::uint32_t b) {
        if (a > b) std::swap(a, b);
        return (static_cast<std::uint64_t>(a) << 32) | b;
    }

    float invMassOf(const solid::Body& b) const { return b.asleep ? 0.0f : b.invMass; }
    Vec3 invInertiaWorld(const solid::Body& b, Vec3 n) const {
        if (b.asleep || b.invMass == 0) return Vec3{0, 0, 0};
        const Vec3 l = qrotate(qconjugate(b.q), n);
        return qrotate(b.q, solid::mulDiag(b.invInertia, l));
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
    void solveJoints(float h2);
    // `pushed`: how far (m) a contact's first overlap may have been pushed out by this substep.
    void solveContacts(float h2, float pushed);
    void breakJoint(std::uint32_t j);
    void wakeUnheld();
    void wakeBody(std::uint32_t i);
    // The cells a body's bounds (grown by `grow`) cover.
    void cellRange(const solid::Body& b, float grow, int lo[3], int hi[3]) const;
    void addResting(std::uint32_t i);
    void removeResting(std::uint32_t i);
};

}  // namespace bro::dynamics
