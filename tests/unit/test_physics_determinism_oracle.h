#pragma once

// M47 Track 4A: Real-code formal oracles for Physics (box3d / bro::dynamics::World):
//   1. Bit-exact determinism across fresh-run vs in-place mid-collision rollback vs
//      cold snapshot restore (BWR1 envelope + PoseD + velocity + sleep + touching + diffWorldSnapshots).
//   2. Bit-exact determinism across worker counts (1 vs 4) and sync step() vs stepAsync()+join().
//   3. Contact manifold, sleeping-island, unit-quaternion, non-interpenetration, and
//      impulse wake-propagation invariants.
//   4. Adversarial NaN/Inf/zero-extent/negative-mass confinement and malformed snapshot rejection.

#include "dynamics/frame.h"
#include "dynamics/world.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <vector>

namespace bro::physics_oracle {

namespace {

int gFail = 0;

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::cerr << "FAIL [physics_oracle]: " << msg << std::endl;
        ++gFail;
    }
}

struct BodyBitState {
    dynamics::PoseD pose;
    float lin[3] = {};
    float ang[3] = {};
    bool awake = false;
    int touching = 0;
};

struct WorldSceneIds {
    std::vector<std::uint32_t> dynamicBodies;
    std::uint32_t ground = dynamics::kWorld;
    std::uint32_t ramp = dynamics::kWorld;
    std::uint32_t hingeJoint = dynamics::kWorld;
    std::uint32_t ballJoint = dynamics::kWorld;
};

bool isFiniteBodyState(const BodyBitState& s) noexcept {
    for (int k = 0; k < 3; ++k) {
        if (!std::isfinite(s.pose.p[k]) || !std::isfinite(s.lin[k]) || !std::isfinite(s.ang[k])) return false;
    }
    double q2 = 0.0;
    for (int k = 0; k < 4; ++k) {
        if (!std::isfinite(s.pose.q[k])) return false;
        q2 += static_cast<double>(s.pose.q[k]) * static_cast<double>(s.pose.q[k]);
    }
    return std::fabs(std::sqrt(q2) - 1.0) < 1e-3;
}

bool bitEqualBodyState(const BodyBitState& a, const BodyBitState& b) noexcept {
    return std::memcmp(a.pose.p, b.pose.p, sizeof(a.pose.p)) == 0 &&
           std::memcmp(a.pose.q, b.pose.q, sizeof(a.pose.q)) == 0 &&
           std::memcmp(a.lin, b.lin, sizeof(a.lin)) == 0 &&
           std::memcmp(a.ang, b.ang, sizeof(a.ang)) == 0 &&
           a.awake == b.awake &&
           a.touching == b.touching;
}

std::vector<BodyBitState> captureBodies(const dynamics::World& w, const std::vector<std::uint32_t>& ids) {
    std::vector<BodyBitState> out;
    out.reserve(ids.size());
    for (std::uint32_t id : ids) {
        BodyBitState s;
        s.pose = w.poseD(id);
        w.velocity(id, s.lin, s.ang);
        s.awake = w.isAwake(id);
        s.touching = w.touching(id);
        out.push_back(s);
    }
    return out;
}

WorldSceneIds buildCollisionJointScene(dynamics::World& w, int workers) {
    w.setWorkers(workers);
    w.setGravity(0.0f, -9.81f, 0.0f);

    WorldSceneIds ids;
    dynamics::BodyDesc ground;
    ground.mass = 0.0f;
    ground.pose.p[1] = -0.5f;
    const float groundHalf[3] = {20.0f, 0.5f, 20.0f};
    ids.ground = w.addBox(ground, groundHalf);

    // Angled ramp to induce oblique collisions, sliding, and spin.
    dynamics::BodyDesc ramp;
    ramp.mass = 0.0f;
    ramp.pose.p[0] = -3.0f;
    ramp.pose.p[1] = 0.8f;
    const float angle = 0.28f;
    ramp.pose.q[2] = -std::sin(angle * 0.5f);
    ramp.pose.q[3] = std::cos(angle * 0.5f);
    const float rampHalf[3] = {2.5f, 0.15f, 2.0f};
    ids.ramp = w.addBox(ramp, rampHalf);

    // 4-box tower on ground.
    const float boxHalf[3] = {0.4f, 0.4f, 0.4f};
    for (int i = 0; i < 4; ++i) {
        dynamics::BodyDesc bd;
        bd.mass = 2.0f + 0.5f * static_cast<float>(i);
        bd.friction = 0.55f;
        bd.restitution = 0.15f;
        bd.pose.p[0] = 0.05f * static_cast<float>(i % 2);
        bd.pose.p[1] = 0.45f + 0.85f * static_cast<float>(i);
        ids.dynamicBodies.push_back(w.addBox(bd, boxHalf));
    }

    // Rolling sphere launched down the ramp into the tower.
    dynamics::BodyDesc sp;
    sp.mass = 3.5f;
    sp.friction = 0.4f;
    sp.restitution = 0.35f;
    sp.pose.p[0] = -4.2f;
    sp.pose.p[1] = 2.1f;
    const std::uint32_t sphereId = w.addSphere(sp, 0.45f);
    const float spLin[3] = {4.5f, 0.0f, 0.15f};
    const float spAng[3] = {0.0f, 0.0f, -6.0f};
    w.setVelocity(sphereId, spLin, spAng);
    ids.dynamicBodies.push_back(sphereId);

    // Tumbling capsule.
    dynamics::BodyDesc cap;
    cap.mass = 1.8f;
    cap.pose.p[0] = 1.5f;
    cap.pose.p[1] = 2.6f;
    cap.pose.q[0] = std::sin(0.35f);
    cap.pose.q[3] = std::cos(0.35f);
    ids.dynamicBodies.push_back(w.addCapsule(cap, 0.25f, 0.5f));

    // Hinged 2-body pendulum + ball-jointed link.
    dynamics::BodyDesc p1;
    p1.mass = 1.5f;
    p1.pose.p[0] = 3.5f;
    p1.pose.p[1] = 3.0f;
    const std::uint32_t b1 = w.addBox(p1, boxHalf);
    dynamics::BodyDesc p2;
    p2.mass = 1.2f;
    p2.pose.p[0] = 4.6f;
    p2.pose.p[1] = 3.0f;
    const std::uint32_t b2 = w.addBox(p2, boxHalf);
    ids.dynamicBodies.push_back(b1);
    ids.dynamicBodies.push_back(b2);

    dynamics::JointDesc hinge;
    hinge.kind = dynamics::JointKind::Hinge;
    hinge.a = ids.ground;
    hinge.b = b1;
    hinge.anchor[0] = 3.5f;
    hinge.anchor[1] = 4.0f;
    hinge.axis[2] = 1.0f;
    ids.hingeJoint = w.addJoint(hinge);

    dynamics::JointDesc ball;
    ball.kind = dynamics::JointKind::Ball;
    ball.a = b1;
    ball.b = b2;
    ball.anchor[0] = 4.05f;
    ball.anchor[1] = 3.0f;
    ids.ballJoint = w.addJoint(ball);

    return ids;
}

void checkSnapshotRollbackDeterminism() {
    constexpr float kDt = 1.0f / 60.0f;
    constexpr int kSubsteps = 4;
    constexpr int kSnapStep = 45;
    constexpr int kTotalSteps = 120;

    dynamics::World fresh;
    const WorldSceneIds ids = buildCollisionJointScene(fresh, 1);
    expect(ids.ground != dynamics::kWorld && ids.ramp != dynamics::kWorld, "ground and ramp created");
    for (std::uint32_t id : ids.dynamicBodies) expect(id != dynamics::kWorld, "dynamic body created");
    expect(ids.hingeJoint != dynamics::kWorld && ids.ballJoint != dynamics::kWorld,
           "hinge and ball joints created");
    const auto initialStates = captureBodies(fresh, ids.dynamicBodies);

    std::vector<std::uint8_t> snapMid;
    bool sawContacts = false;
    for (int step = 0; step < kSnapStep; ++step) {
        fresh.step(kDt, kSubsteps);
        if (!fresh.touched().empty()) sawContacts = true;
    }
    expect(sawContacts, "collision scene actually experienced dynamic contacts");
    expect(fresh.takeWorldSnapshot(snapMid), "takeWorldSnapshot at mid-collision step 45");
    expect(snapMid.size() > 16 && std::memcmp(snapMid.data(), "BWR1", 4) == 0, "valid BWR1 header");

    for (int step = kSnapStep; step < kTotalSteps; ++step) fresh.step(kDt, kSubsteps);
    const auto freshStates = captureBodies(fresh, ids.dynamicBodies);
    double maxDisp = 0.0;
    for (std::size_t i = 0; i < freshStates.size(); ++i) {
        const double dx = freshStates[i].pose.p[0] - initialStates[i].pose.p[0];
        const double dy = freshStates[i].pose.p[1] - initialStates[i].pose.p[1];
        const double dz = freshStates[i].pose.p[2] - initialStates[i].pose.p[2];
        maxDisp = std::max(maxDisp, std::sqrt(dx * dx + dy * dy + dz * dz));
    }
    expect(maxDisp > 1.0, "non-trivial rigid-body motion occurred across rollout");
    const std::uint64_t freshSteps = fresh.stepCount();
    const double freshTime = fresh.simTime();
    std::vector<std::uint8_t> snapFreshEnd;
    expect(fresh.takeWorldSnapshot(snapFreshEnd), "takeWorldSnapshot at step 120 (fresh)");
    for (const auto& st : freshStates) {
        expect(isFiniteBodyState(st), "fresh run body state finite with unit quaternion");
    }

    // 1a. In-place rollback on the same live World from step 120 back to step 45, then re-simulate.
    expect(fresh.restoreWorldSnapshot(snapMid.data(), snapMid.size()), "in-place restore at step 45");
    for (int step = kSnapStep; step < kTotalSteps; ++step) fresh.step(kDt, kSubsteps);
    const auto inplaceStates = captureBodies(fresh, ids.dynamicBodies);
    std::vector<std::uint8_t> snapInplaceEnd;
    expect(fresh.takeWorldSnapshot(snapInplaceEnd), "takeWorldSnapshot at step 120 (in-place rollback)");

    const double inplaceTime = fresh.simTime();
    expect(fresh.stepCount() == freshSteps, "in-place rollback stepCount matches fresh run");
    expect(std::memcmp(&freshTime, &inplaceTime, sizeof(double)) == 0,
           "in-place rollback simTime bit-exact");
    for (std::size_t i = 0; i < freshStates.size(); ++i) {
        expect(bitEqualBodyState(freshStates[i], inplaceStates[i]),
               "in-place rollback body pose/vel/awake/touching bit-exact vs fresh run");
    }
    dynamics::World::SnapshotDiff diffInplace;
    expect(dynamics::World::diffWorldSnapshots(snapFreshEnd.data(), snapFreshEnd.size(),
                                               snapInplaceEnd.data(), snapInplaceEnd.size(), 8, diffInplace),
           "diffWorldSnapshots(fresh, inplace) succeeds");
    expect(diffInplace.count == 0 && diffInplace.names.empty(),
           "in-place rollback final snapshot has 0 diffs vs fresh run");

    // 1b. Cold rollback into a brand-new World instance, then re-simulate step 45 -> 120.
    dynamics::World cold;
    cold.setWorkers(1);
    expect(cold.restoreWorldSnapshot(snapMid.data(), snapMid.size()), "cold restore into fresh World");
    for (int step = kSnapStep; step < kTotalSteps; ++step) cold.step(kDt, kSubsteps);
    const auto coldStates = captureBodies(cold, ids.dynamicBodies);
    std::vector<std::uint8_t> snapColdEnd;
    expect(cold.takeWorldSnapshot(snapColdEnd), "takeWorldSnapshot at step 120 (cold rollback)");

    const double coldTime = cold.simTime();
    expect(cold.stepCount() == freshSteps && std::memcmp(&freshTime, &coldTime, sizeof(double)) == 0,
           "cold rollback stepCount and simTime match fresh run");
    for (std::size_t i = 0; i < freshStates.size(); ++i) {
        expect(bitEqualBodyState(freshStates[i], coldStates[i]),
               "cold rollback body pose/vel/awake/touching bit-exact vs fresh run");
    }
    dynamics::World::SnapshotDiff diffCold;
    expect(dynamics::World::diffWorldSnapshots(snapFreshEnd.data(), snapFreshEnd.size(),
                                               snapColdEnd.data(), snapColdEnd.size(), 8, diffCold),
           "diffWorldSnapshots(fresh, cold) succeeds");
    expect(diffCold.count == 0 && diffCold.names.empty(),
           "cold rollback final snapshot has 0 diffs vs fresh run");

    // Negative check: genuinely distinct timestamps MUST report non-zero diffs (non-vacuous oracle).
    dynamics::World::SnapshotDiff diffDistinct;
    expect(dynamics::World::diffWorldSnapshots(snapMid.data(), snapMid.size(),
                                               snapFreshEnd.data(), snapFreshEnd.size(), 8, diffDistinct),
           "diffWorldSnapshots(mid, end) succeeds");
    expect(diffDistinct.count > 0 && !diffDistinct.names.empty(),
           "diffWorldSnapshots detects genuine state divergence between step 45 and step 120");
}

void checkWorkerAndAsyncDeterminism() {
    constexpr float kDt = 1.0f / 60.0f;
    constexpr int kSubsteps = 4;
    constexpr int kSteps = 90;

    dynamics::World w1, w4, wAsync;
    const auto ids1 = buildCollisionJointScene(w1, 1);
    const auto ids4 = buildCollisionJointScene(w4, 4);
    const auto idsA = buildCollisionJointScene(wAsync, 2);

    for (int s = 0; s < kSteps; ++s) {
        w1.step(kDt, kSubsteps);
        w4.step(kDt, kSubsteps);
        wAsync.stepAsync(kDt, kSubsteps);
        wAsync.join();
    }

    const auto st1 = captureBodies(w1, ids1.dynamicBodies);
    const auto st4 = captureBodies(w4, ids4.dynamicBodies);
    const auto stA = captureBodies(wAsync, idsA.dynamicBodies);
    bool movedAny = false;
    for (std::size_t i = 0; i < st1.size(); ++i) {
        expect(isFiniteBodyState(st1[i]), "worker/async run body state finite with unit quaternion");
        if (std::fabs(st1[i].pose.p[0]) > 0.5 || std::fabs(st1[i].pose.p[1]) > 0.5) movedAny = true;
        expect(bitEqualBodyState(st1[i], st4[i]),
               "1-worker vs 4-worker collision+joint simulation must be bit-exact");
        expect(bitEqualBodyState(st1[i], stA[i]),
               "sync step() vs stepAsync()+join() simulation must be bit-exact");
    }
    expect(movedAny, "worker/async scene had non-trivial body motion");
    std::vector<std::uint8_t> snap1, snap4, snapA;
    expect(w1.takeWorldSnapshot(snap1) && w4.takeWorldSnapshot(snap4) && wAsync.takeWorldSnapshot(snapA),
           "takeWorldSnapshot succeeds for w1/w4/wAsync");
    dynamics::World::SnapshotDiff diff14, diff1A;
    expect(dynamics::World::diffWorldSnapshots(snap1.data(), snap1.size(), snap4.data(), snap4.size(), 8, diff14) &&
           diff14.count == 0 && diff14.names.empty(),
           "1-worker vs 4-worker full BWR1 world snapshots have 0 diffs");
    expect(dynamics::World::diffWorldSnapshots(snap1.data(), snap1.size(), snapA.data(), snapA.size(), 8, diff1A) &&
           diff1A.count == 0 && diff1A.names.empty(),
           "sync vs stepAsync full BWR1 world snapshots have 0 diffs");
}

void checkContactManifoldsAndSleepingIslands() {
    dynamics::World w;
    w.setWorkers(1);
    w.setGravity(0.0f, -9.81f, 0.0f);

    dynamics::BodyDesc ground;
    ground.mass = 0.0f;
    ground.pose.p[1] = -0.5f;
    const float gHalf[3] = {15.0f, 0.5f, 15.0f};
    w.addBox(ground, gHalf);

    const float half[3] = {0.4f, 0.4f, 0.4f};
    std::vector<std::uint32_t> tower;
    for (int i = 0; i < 3; ++i) {
        dynamics::BodyDesc b;
        b.mass = 1.5f;
        b.friction = 0.7f;
        b.restitution = 0.0f;
        b.pose.p[1] = 0.41f + 0.82f * static_cast<float>(i);
        tower.push_back(w.addBox(b, half));
    }

    // Step through impact and check active contact manifold invariants while awake.
    bool sawValidContact = false;
    for (int s = 0; s < 25; ++s) {
        w.step(1.0f / 60.0f, 4);
        std::vector<dynamics::ContactState> contacts;
        w.activeContacts(contacts);
        for (const auto& c : contacts) {
            expect(std::isfinite(c.normalForce) && c.normalForce >= 0.0f,
                   "activeContact normalForce finite and non-negative");
            expect(std::isfinite(c.slideSpeed) && c.slideSpeed >= 0.0f,
                   "activeContact slideSpeed finite and non-negative");
            expect(std::isfinite(c.rollSpeed) && c.rollSpeed >= 0.0f,
                   "activeContact rollSpeed finite and non-negative");
            const double nlen = std::sqrt(double(c.normal[0]) * c.normal[0] +
                                          double(c.normal[1]) * c.normal[1] +
                                          double(c.normal[2]) * c.normal[2]);
            expect(std::fabs(nlen - 1.0) < 1e-4, "activeContact normal is unit length");
            sawValidContact = true;
        }
    }
    expect(sawValidContact, "3-box tower drop observed valid active contacts");

    // Step until all 3 tower bodies settle to sleep (sleeping island).
    bool allAsleep = false;
    for (int s = 0; s < 360; ++s) {
        w.step(1.0f / 60.0f, 4);
        if (!w.isAwake(tower[0]) && !w.isAwake(tower[1]) && !w.isAwake(tower[2])) {
            allAsleep = true;
            break;
        }
    }
    expect(allAsleep, "3-box tower settles into a sleeping island");
    const auto settled = captureBodies(w, tower);
    for (int i = 0; i < 3; ++i) {
        expect(isFiniteBodyState(settled[i]), "settled tower box finite with unit quaternion");
        const double expectedY = 0.40 + 0.80 * static_cast<double>(i);
        expect(std::fabs(settled[i].pose.p[1] - expectedY) < 0.04,
               "settled tower box sits accurately without tunneling or interpenetration");
        if (i > 0) {
            const double dy = settled[i].pose.p[1] - settled[i - 1].pose.p[1];
            expect(dy > 0.76 && dy < 0.84, "stacked tower boxes maintain non-interpenetrating separation");
        }
    }
    std::vector<dynamics::Awake> awakeList;
    w.awake(awakeList);
    expect(awakeList.empty(), "awake() list is empty when entire island sleeps");

    // Apply a downward + lateral impulse to the TOP box; wake must propagate down the island.
    const auto topPose = w.pose(tower[2]);
    const float imp[3] = {1.2f, -0.5f, 0.0f};
    w.applyImpulse(tower[2], imp, topPose.p);
    w.step(1.0f / 60.0f, 4);
    expect(w.isAwake(tower[2]) && w.isAwake(tower[1]) && w.isAwake(tower[0]),
           "impulse on top box wakes entire stacked contact island");
    w.awake(awakeList);
    expect(awakeList.size() == 3, "awake() list matches all 3 woken tower bodies");
}

void checkAdversarialNanInfConfinement() {
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();
    const double dnan = std::numeric_limits<double>::quiet_NaN();

    dynamics::World w;
    w.setWorkers(1);
    w.setGravity(0.0f, -9.81f, 0.0f);

    dynamics::BodyDesc ground;
    ground.mass = 0.0f;
    ground.pose.p[1] = -0.5f;
    const float gHalf[3] = {10.0f, 0.5f, 10.0f};
    w.addBox(ground, gHalf);

    dynamics::BodyDesc validDesc;
    validDesc.mass = 2.0f;
    validDesc.pose.p[1] = 1.0f;
    const float bHalf[3] = {0.5f, 0.5f, 0.5f};
    const std::uint32_t b = w.addBox(validDesc, bHalf);
    expect(b != dynamics::kWorld, "valid dynamic box created");

    // Non-finite / non-positive / negative-material / density-overflow creations must fail closed cleanly.
    const int bodiesBeforeReject = w.counts().bodies;
    const float nanHalf[3] = {qnan, 0.5f, 0.5f};
    const float negHalf[3] = {-0.5f, 0.5f, 0.5f};
    const float infHalf[3] = {pinf, 0.5f, 0.5f};
    const float tinyHalf[3] = {1e-15f, 1e-15f, 1e-15f};
    expect(w.addBox(validDesc, nanHalf) == dynamics::kWorld, "addBox rejects NaN half-extents");
    expect(w.addBox(validDesc, negHalf) == dynamics::kWorld, "addBox rejects negative half-extents");
    expect(w.addBox(validDesc, infHalf) == dynamics::kWorld, "addBox rejects Inf half-extents");
    expect(w.addBox(validDesc, tinyHalf) == dynamics::kWorld, "addBox rejects density-+Inf tiny extents");
    expect(w.addSphere(validDesc, qnan) == dynamics::kWorld, "addSphere rejects NaN radius");
    expect(w.addSphere(validDesc, pinf) == dynamics::kWorld, "addSphere rejects Inf radius");
    expect(w.addSphere(validDesc, 1e-15f) == dynamics::kWorld, "addSphere rejects density-+Inf tiny radius");
    expect(w.addCapsule(validDesc, pinf, 0.5f) == dynamics::kWorld, "addCapsule rejects Inf radius");
    dynamics::BodyDesc badMass = validDesc;
    badMass.mass = qnan;
    expect(w.addBox(badMass, bHalf) == dynamics::kWorld, "addBox rejects NaN mass");
    badMass.mass = -5.0f;
    expect(w.addBox(badMass, bHalf) == dynamics::kWorld, "addBox rejects negative mass");
    {
        dynamics::BodyDesc negMat = validDesc;
        negMat.friction = -0.5f;
        expect(w.addBox(negMat, bHalf) == dynamics::kWorld, "addBox rejects negative friction");
        negMat = validDesc;
        negMat.restitution = -0.1f;
        expect(w.addBox(negMat, bHalf) == dynamics::kWorld, "addBox rejects negative restitution");
        negMat = validDesc;
        negMat.linearDamping = -1.0f;
        expect(w.addBox(negMat, bHalf) == dynamics::kWorld, "addBox rejects negative linearDamping");
        negMat = validDesc;
        negMat.angularDamping = -1.0f;
        expect(w.addBox(negMat, bHalf) == dynamics::kWorld, "addBox rejects negative angularDamping");
    }
    dynamics::BodyDesc badPose = validDesc;
    badPose.pose.p[0] = ninf;
    expect(w.addBox(badPose, bHalf) == dynamics::kWorld, "addBox rejects Inf pose");
    dynamics::BodyDesc zeroQuat = validDesc;
    zeroQuat.pose.q[0] = zeroQuat.pose.q[1] = zeroQuat.pose.q[2] = zeroQuat.pose.q[3] = 0.0f;
    expect(w.addBox(zeroQuat, bHalf) == dynamics::kWorld, "addBox rejects zero-length quaternion");
    dynamics::BodyDesc badVel = validDesc;
    badVel.velocity[1] = qnan;
    expect(w.addBox(badVel, bHalf) == dynamics::kWorld, "addBox rejects NaN initial velocity");
    dynamics::BodyDesc badPosD = validDesc;
    badPosD.hasPosD = true;
    badPosD.posD[0] = dnan;
    expect(w.addBox(badPosD, bHalf) == dynamics::kWorld, "addBox rejects NaN posD");
    const float badHullPts[12] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, qnan};
    expect(w.addHull(validDesc, badHullPts, 4) == dynamics::kWorld, "addHull rejects NaN vertex");
    const std::int32_t triIdx[3] = {0, 1, 2};
    const float badMeshPts[9] = {0, 0, 0, pinf, 0, 0, 0, 1, 0};
    expect(w.addMesh(validDesc, badMeshPts, 3, triIdx, 1) == dynamics::kWorld, "addMesh rejects Inf vertex");
    const float badHf[4] = {0.0f, qnan, 0.0f, 0.0f};
    const float hfScale[3] = {1.0f, 1.0f, 1.0f};
    expect(w.addHeightField(validDesc, badHf, 2, 2, hfScale, -1.0f, 1.0f) == dynamics::kWorld,
           "addHeightField rejects NaN height");
    dynamics::Part badPart;
    badPart.h[0] = qnan;
    expect(w.addBoxes(validDesc, &badPart, 1) == dynamics::kWorld, "addBoxes rejects NaN part half-extents");
    expect(w.addBoxes(validDesc, nullptr, 1) == dynamics::kWorld, "addBoxes rejects null parts");
    expect(w.counts().bodies == bodiesBeforeReject, "rejected body creations leave bodyCount unchanged");

    // Positive contract checks: non-unit valid quaternion normalizes to unit length; addBoxes ignores d.mass.
    {
        dynamics::BodyDesc nonUnit = validDesc;
        nonUnit.pose.p[0] = 4.0f;
        nonUnit.pose.q[0] = 1.0f; nonUnit.pose.q[1] = 1.0f; nonUnit.pose.q[2] = 1.0f; nonUnit.pose.q[3] = 1.0f;
        const std::uint32_t nb = w.addBox(nonUnit, bHalf);
        expect(nb != dynamics::kWorld, "addBox accepts and normalizes valid non-unit quaternion");
        if (nb != dynamics::kWorld) {
            expect(isFiniteBodyState(captureBodies(w, {nb})[0]), "non-unit quaternion normalized to unit length");
            w.removeBody(nb);
        }
        dynamics::BodyDesc ignoredMass = validDesc;
        ignoredMass.mass = qnan;
        ignoredMass.pose.p[0] = 5.0f;
        dynamics::Part goodPart;
        goodPart.mass = 1.0f;
        const std::uint32_t ab = w.addBoxes(ignoredMass, &goodPart, 1);
        expect(ab != dynamics::kWorld, "addBoxes ignores BodyDesc::mass per API contract");
        if (ab != dynamics::kWorld) w.removeBody(ab);
    }

    // Joint mutators (Hinge + Ball) with NaN/Inf/huge quaternion stay attached through live step().
    dynamics::JointDesc badJoint;
    badJoint.kind = dynamics::JointKind::Hinge;
    badJoint.a = dynamics::kWorld;
    badJoint.b = b;
    badJoint.anchor[0] = qnan;
    expect(w.addJoint(badJoint) == dynamics::kWorld, "addJoint rejects NaN anchor");
    dynamics::BodyDesc bJointed = validDesc;
    bJointed.pose.p[0] = -2.5f;
    const std::uint32_t jb = w.addBox(bJointed, bHalf);
    dynamics::JointDesc goodHinge;
    goodHinge.kind = dynamics::JointKind::Hinge;
    goodHinge.a = dynamics::kWorld;
    goodHinge.b = jb;
    goodHinge.anchor[0] = -2.5f;
    goodHinge.anchor[1] = 2.0f;
    const std::uint32_t jHinge = w.addJoint(goodHinge);
    dynamics::JointDesc goodBall;
    goodBall.kind = dynamics::JointKind::Ball;
    goodBall.a = dynamics::kWorld;
    goodBall.b = jb;
    goodBall.anchor[0] = -2.5f;
    goodBall.anchor[1] = 2.0f;
    const std::uint32_t jBall = w.addJoint(goodBall);
    expect(jHinge != dynamics::kWorld && jBall != dynamics::kWorld, "valid hinge and ball joints created");
    const float hugeQuat[4] = {0.0f, 0.0f, 0.0f, 1e30f};
    const float nanQuat[4] = {qnan, 0.0f, 0.0f, 1.0f};
    w.setJointMotor(jHinge, qnan, 10.0f, true);
    w.setJointTarget(jHinge, pinf, 5.0f, 0.5f, 10.0f, true);
    w.setJointLimits(jHinge, qnan, 1.0f, true);
    w.setJointRotation(jBall, nanQuat, 5.0f, 0.5f, 10.0f, true);
    w.setJointRotation(jBall, hugeQuat, 5.0f, 0.5f, 10.0f, true);

    // HeightField update, GravityZone, ReferenceFrame, FrameCoupling, diffCaptureStep, raycast, capsule guards.
    {
        const float goodHf[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const std::uint32_t hfBody = w.addHeightField(ground, goodHf, 2, 2, hfScale, -1.0f, 1.0f);
        expect(hfBody != dynamics::kWorld, "valid heightfield created");
        expect(!w.updateHeightField(hfBody, badHf, 2, 2, hfScale, -1.0f, 1.0f),
               "updateHeightField rejects NaN height");
        w.removeBody(hfBody);

        dynamics::GravityZoneDesc badZone;
        badZone.gravity[1] = qnan;
        expect(w.addGravityZone(badZone) == 0, "addGravityZone rejects NaN gravity");

        auto rf = std::make_shared<dynamics::ReferenceFrame>();
        dynamics::FrameStateD goodFs;
        goodFs.p[0] = 3.0;
        rf->setState(goodFs);
        dynamics::FrameStateD badFs = goodFs;
        badFs.a[1] = pinf;
        rf->setState(badFs);
        rf->advanceState(badFs, qnan, true);
        expect(rf->state().p[0] == 3.0 && rf->state().a[1] == 0.0,
               "ReferenceFrame rejects non-finite state/dt preserving prior state");

        dynamics::FrameCoupling badC;
        badC.linearScale = qnan;
        w.setFrameCoupling(badC);
        expect(std::isfinite(w.frameCoupling().linearScale), "setFrameCoupling rejects NaN");

        const float badF[3] = {qnan, 0.0f, 0.0f};
        auto rec = w.diffCaptureStep(&b, 1, qnan, 4, badF, nullptr, nullptr, nullptr, nullptr, nullptr);
        expect(rec != nullptr, "diffCaptureStep safely rejects NaN dt/force");

        const double nanO[3] = {dnan, 0.0, 0.0};
        const double infD[3] = {pinf, 0.0, 0.0};
        expect(!w.raycastD(nanO, infD, 10.0, 0xffffffffu).hit, "raycastD rejects NaN/Inf ray");
        expect(!w.raycastDSnapshot(nanO, infD, 10.0, 0xffffffffu).hit, "raycastDSnapshot rejects NaN/Inf ray");
        dynamics::Capsule badCap;
        badCap.radius = qnan;
        expect(w.collideCapsuleD(nanO, badCap, 0xffffffffu).empty(), "collideCapsuleD rejects NaN");
        const float zeroV[3] = {0.0f, 0.0f, 0.0f};
        expect(w.moveCapsuleD(nanO, badCap, nanO, zeroV, 0xffffffffu, 4).planes.empty(),
               "moveCapsuleD rejects NaN");
    }

    // Adversarial non-finite mutators must be confined leaving live state & clocks bit-identical.
    const auto beforeBarrage = captureBodies(w, {b});
    const std::uint64_t stepsBeforeBarrage = w.stepCount();
    const double timeBeforeBarrage = w.simTime();
    w.setGravity(qnan, pinf, ninf);
    w.setMaxSpeed(qnan);
    w.setContactHertz(pinf);
    w.setHitSpeed(qnan);
    const float nan3[3] = {qnan, 1.0f, 0.0f};
    const float inf3[3] = {0.0f, pinf, 0.0f};
    const float zero3[3] = {0.0f, 0.0f, 0.0f};
    const double nan3d[3] = {dnan, 0.0, 0.0};
    dynamics::Pose badP;
    badP.p[1] = qnan;
    w.setPose(b, badP);
    w.setPose(b, zeroQuat.pose);
    dynamics::PoseD badPd;
    badPd.p[2] = dnan;
    w.setPoseD(b, badPd);
    w.setContactRecycleDistance(qnan);
    w.setVelocity(b, nan3, zero3);
    w.setVelocity(b, zero3, inf3);
    w.applyImpulse(b, nan3, zero3);
    w.applyImpulse(b, zero3, inf3);
    w.applyImpulseD(b, inf3, nan3d);
    w.applyForce(b, nan3, zero3);
    w.applyForceD(b, nan3, nan3d);
    w.applyTorque(b, inf3);
    w.moveTo(b, badP, 1.0f / 60.0f);
    w.moveTo(b, validDesc.pose, qnan);
    w.step(qnan, 4);
    w.step(-1.0f, 4);
    w.step(pinf, 4);
    w.stepAsync(qnan, 4);
    w.join();
    w.stepAsync(-1.0f, 4);
    w.join();

    // Verify bit-exact preservation immediately after rejected mutator barrage.
    const auto afterBarrage = captureBodies(w, {b});
    const double timeAfterBarrage = w.simTime();
    expect(bitEqualBodyState(beforeBarrage[0], afterBarrage[0]) &&
           w.stepCount() == stepsBeforeBarrage &&
           std::memcmp(&timeBeforeBarrage, &timeAfterBarrage, sizeof(double)) == 0,
           "rejected mutator barrage leaves body state, stepCount, and simTime bit-identical");

    // Step normally with both `b` and jointed `jb` and verify everything remains finite.
    float grav[3] = {};
    w.gravity(grav);
    expect(std::isfinite(grav[0]) && std::isfinite(grav[1]) && std::isfinite(grav[2]) &&
           std::fabs(grav[1] + 9.81f) < 1e-4f, "gravity unaffected by non-finite setGravity");
    for (int s = 0; s < 15; ++s) w.step(1.0f / 60.0f, 4);
    auto st = captureBodies(w, {b, jb});
    expect(isFiniteBodyState(st[0]) && isFiniteBodyState(st[1]),
           "bodies (including jointed body) remain finite after adversarial NaN/Inf mutator barrage");
    w.removeJoint(jHinge);
    w.removeJoint(jBall);
    w.removeBody(jb);

    // Extreme finite impulse + tiny mass must remain finite (clamped by max linear speed).
    dynamics::BodyDesc lightDesc = validDesc;
    lightDesc.mass = 1e-3f;
    lightDesc.pose.p[0] = 2.0f;
    const std::uint32_t light = w.addBox(lightDesc, bHalf);
    const float hugeImp[3] = {1e5f, 1e5f, -1e5f};
    const float pt[3] = {2.1f, 1.2f, 0.1f};
    w.applyImpulse(light, hugeImp, pt);
    for (int s = 0; s < 10; ++s) w.step(1.0f / 60.0f, 4);
    auto stLight = captureBodies(w, {b, light});
    expect(isFiniteBodyState(stLight[0]) && isFiniteBodyState(stLight[1]),
           "extreme finite impulse on tiny mass remains finite without NaN/Inf");

    // Truncated / bogus snapshot bytes must be rejected leaving live state bit-identical.
    std::vector<std::uint8_t> goodSnap;
    expect(w.takeWorldSnapshot(goodSnap), "capture good snapshot before fuzz");
    const auto beforeFuzz = captureBodies(w, {b, light});
    for (std::size_t truncLen : {std::size_t(0), std::size_t(3), std::size_t(12), goodSnap.size() / 2}) {
        expect(!w.restoreWorldSnapshot(goodSnap.data(), truncLen),
               "truncated BWR1 snapshot rejected cleanly");
    }
    std::vector<std::uint8_t> badMagic = goodSnap;
    badMagic[0] ^= 0xFF;
    expect(!w.restoreWorldSnapshot(badMagic.data(), badMagic.size()), "corrupted BWR1 magic rejected");
    // Invalid BWR1 version (bytes 4..7), trailing garbage, corrupted bCount, and NaN tail gravity/simTime.
    {
        std::vector<std::uint8_t> badVer = goodSnap;
        badVer[4] ^= 0x55;
        expect(!w.restoreWorldSnapshot(badVer.data(), badVer.size()), "corrupted BWR1 version rejected");

        std::vector<std::uint8_t> trailing = goodSnap;
        trailing.push_back(0x00);
        expect(!w.restoreWorldSnapshot(trailing.data(), trailing.size()), "BWR1 snapshot with trailing bytes rejected");

        // Tail layout ends with: gravity[3] (12B), steps (8B), lastDt (4B), simTime (8B) = 32B total.
        if (goodSnap.size() >= 32) {
            std::vector<std::uint8_t> nanGrav = goodSnap;
            std::memcpy(nanGrav.data() + nanGrav.size() - 32, &qnan, sizeof(float));
            expect(!w.restoreWorldSnapshot(nanGrav.data(), nanGrav.size()),
                   "BWR1 snapshot with NaN tail gravity rejected");

            std::vector<std::uint8_t> nanSimT = goodSnap;
            std::memcpy(nanSimT.data() + nanSimT.size() - 8, &dnan, sizeof(double));
            expect(!w.restoreWorldSnapshot(nanSimT.data(), nanSimT.size()),
                   "BWR1 snapshot with NaN tail simTime rejected");

            std::vector<std::uint8_t> zeroDt = goodSnap;
            const float zf = 0.0f;
            std::memcpy(zeroDt.data() + zeroDt.size() - 12, &zf, sizeof(float));
            expect(!w.restoreWorldSnapshot(zeroDt.data(), zeroDt.size()),
                   "BWR1 snapshot with zero tail lastDt rejected");
        }
    }
    dynamics::World::SnapshotDiff badDiff;
    expect(!dynamics::World::diffWorldSnapshots(badMagic.data(), badMagic.size(),
                                                goodSnap.data(), goodSnap.size(), 8, badDiff),
           "diffWorldSnapshots rejects corrupted BWR1 magic");
    const auto afterFuzz = captureBodies(w, {b, light});
    for (std::size_t i = 0; i < beforeFuzz.size(); ++i) {
        expect(bitEqualBodyState(beforeFuzz[i], afterFuzz[i]),
               "rejected snapshots leave live physics state bit-identical");
    }
}

}  // namespace

inline int runPhysicsDeterminismOracle() {
    std::cout << "[physics-oracle] Real bro::dynamics::World (Box3D) determinism, manifolds, islands & NaN confinement"
              << std::endl;
    gFail = 0;
    checkSnapshotRollbackDeterminism();
    checkWorkerAndAsyncDeterminism();
    checkContactManifoldsAndSleepingIslands();
    checkAdversarialNanInfConfinement();
    if (gFail == 0) {
        std::cout << "  verified bit-exact rollback (in-place & cold), 1-vs-4 workers, sync-vs-async, sleep islands & NaN confinement"
                  << std::endl;
    }
    return gFail;
}

}  // namespace bro::physics_oracle
