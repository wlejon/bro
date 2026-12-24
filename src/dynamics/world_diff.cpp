#include "dynamics/world_internal.h"
#include "box3d/diff.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::dynamics {

struct World::DiffStepRecord {
    b3DiffStepTrace trace{};
    ~DiffStepRecord() { b3DiffStepTrace_Destroy(&trace); }
};

void World::DiffStepRecordDeleter::operator()(DiffStepRecord* p) const {
    delete p;
}

World::DiffStepPtr World::diffCaptureStep(const std::uint32_t* bodies, std::size_t bodyCount,
                                          float dt, int substeps,
                                          const float* forcesOpt, const float* torquesOpt,
                                          float* outPos, float* outQuat, float* outLinVel, float* outAngVel,
                                          DiffStepStats* statsOut) {
    join();
    DiffStepPtr rec(new DiffStepRecord());
    b3DiffStepTrace_Init(&rec->trace);
    if (!bodies || bodyCount == 0 || !std::isfinite(dt) || !(dt > 0.0f)) return rec;
    if (forcesOpt) {
        for (std::size_t i = 0; i < bodyCount * 3; ++i) {
            if (!std::isfinite(forcesOpt[i])) return rec;
        }
    }
    if (torquesOpt) {
        for (std::size_t i = 0; i < bodyCount * 3; ++i) {
            if (!std::isfinite(torquesOpt[i])) return rec;
        }
    }

    std::vector<b3BodyId> ids(bodyCount, b3_nullBodyId);
    for (std::size_t i = 0; i < bodyCount; ++i) {
        const std::uint32_t b = bodies[i];
        if (b < impl_->bodies.size() && impl_->bodies[b].alive) {
            ids[i] = impl_->bodies[b].id;
        }
    }

    b3DiffCaptureStep(impl_->world, ids.data(), static_cast<int>(bodyCount),
                      dt, substeps, forcesOpt, torquesOpt, &rec->trace);

    const std::size_t traced = static_cast<std::size_t>(rec->trace.bodyCount);
    for (std::size_t i = 0; i < traced && i < bodyCount; ++i) {
        const b3DiffBodyState& bs = rec->trace.bodies[i];
        if (outPos) std::memcpy(outPos + i * 3, bs.pos1, 3 * sizeof(float));
        if (outQuat) std::memcpy(outQuat + i * 4, bs.quat1, 4 * sizeof(float));
        if (outLinVel) std::memcpy(outLinVel + i * 3, bs.linVel1, 3 * sizeof(float));
        if (outAngVel) std::memcpy(outAngVel + i * 3, bs.angVel1, 3 * sizeof(float));
    }
    if (statsOut) {
        statsOut->contactPoints = rec->trace.contactPointCount;
        statsOut->stickingManifolds = rec->trace.stickingManifoldCount;
        statsOut->slidingManifolds = rec->trace.slidingManifoldCount;
        statsOut->joints = rec->trace.jointCount;
        statsOut->unmodeledJoints = rec->trace.unmodeledJointCount;
    }
    return rec;
}

void World::diffBackwardStep(const DiffStepRecord& rec, float reg,
                             DiffBodyGrad* gradsInOut,
                             float* dForcesOut, float* dTorquesOut) {
    static_assert(sizeof(DiffBodyGrad) == sizeof(b3DiffBodyGrad), "DiffBodyGrad ABI match");
    b3DiffBackwardStep(&rec.trace, reg, reinterpret_cast<b3DiffBodyGrad*>(gradsInOut), dForcesOut, dTorquesOut);
}

void World::diffBackwardRollout(const DiffStepRecord* const* recs, std::size_t stepCount, float reg,
                                DiffBodyGrad* gradsInOut,
                                float* dForcesOut, float* dTorquesOut) {
    if (!recs || stepCount == 0) return;
    std::vector<const b3DiffStepTrace*> traces(stepCount);
    for (std::size_t i = 0; i < stepCount; ++i) traces[i] = &recs[i]->trace;
    b3DiffBackwardRollout(traces.data(), static_cast<int>(stepCount), reg,
                          reinterpret_cast<b3DiffBodyGrad*>(gradsInOut), dForcesOut, dTorquesOut);
}

void World::diffStepJacobian(const DiffStepRecord& rec, float reg,
                             double* AOut, double* BForceOut, double* BTorqueOut) {
    b3DiffStepJacobian(&rec.trace, reg, AOut, BForceOut, BTorqueOut);
}

struct World::MotionState {
    b3DiffWorldState* box3d = nullptr;
    struct Kept {
        std::uint32_t slot;
        b3BodyId id;
        PoseD prevPose, currPose;
        float linVel[3], angVel[3];
    };
    std::vector<Kept> kept;
    ~MotionState() { b3DiffWorldState_Destroy(box3d); }
};

void World::MotionStateDeleter::operator()(MotionState* p) const {
    delete p;
}

World::MotionStatePtr World::saveMotionState() {
    join();
    MotionStatePtr st(new MotionState());
    st->box3d = b3DiffSaveWorldState(impl_->world);
    for (std::uint32_t i = 0; i < impl_->bodies.size(); ++i) {
        const auto& r = impl_->bodies[i];
        if (!r.alive || r.fixed) continue;
        MotionState::Kept k{i, r.id, r.prevPose, r.currPose, {}, {}};
        std::memcpy(k.linVel, r.linVel, sizeof(k.linVel));
        std::memcpy(k.angVel, r.angVel, sizeof(k.angVel));
        st->kept.push_back(k);
    }
    return st;
}

void World::restoreMotionState(const MotionState& st) {
    join();
    b3DiffRestoreWorldState(st.box3d);
    for (const auto& k : st.kept) {
        // (The slot must still hold the same body: an id carries its generation.)
        if (k.slot >= impl_->bodies.size()) continue;
        auto& r = impl_->bodies[k.slot];
        if (!r.alive || !B3_ID_EQUALS(r.id, k.id)) continue;
        r.prevPose = k.prevPose;
        r.currPose = k.currPose;
        std::memcpy(r.linVel, k.linVel, sizeof(r.linVel));
        std::memcpy(r.angVel, k.angVel, sizeof(r.angVel));
    }
    impl_->snapshotDirty = true;
}

namespace {

void wU8(std::vector<std::uint8_t>& b, std::uint8_t v) { b.push_back(v); }
void wU16(std::vector<std::uint8_t>& b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    b.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}
void wU32(std::vector<std::uint8_t>& b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
}
void wI32(std::vector<std::uint8_t>& b, std::int32_t v) { wU32(b, static_cast<std::uint32_t>(v)); }
void wU64(std::vector<std::uint8_t>& b, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFu));
}
void wF32(std::vector<std::uint8_t>& b, float v) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &v, 4);
    wU32(b, bits);
}
void wF64(std::vector<std::uint8_t>& b, double v) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &v, 8);
    wU64(b, bits);
}
void wBytes(std::vector<std::uint8_t>& b, const void* p, std::size_t n) {
    const auto* c = static_cast<const std::uint8_t*>(p);
    b.insert(b.end(), c, c + n);
}

struct SnapCursor {
    const std::uint8_t* p = nullptr;
    std::size_t n = 0;
    std::size_t pos = 0;
    bool avail(std::size_t k) const { return k <= n && pos <= n - k; }
    // Whether `count` records of at least `minBytes` each could still follow: a count read from
    // the bytes is checked before anything is sized by it.
    bool fits(std::uint32_t count, std::size_t minBytes) const { return count <= (n - pos) / minBytes; }
    bool u8(std::uint8_t& v) { if (!avail(1)) return false; v = p[pos++]; return true; }
    bool u16(std::uint16_t& v) {
        if (!avail(2)) return false;
        v = static_cast<std::uint16_t>(p[pos]) | static_cast<std::uint16_t>(p[pos + 1] << 8);
        pos += 2;
        return true;
    }
    bool u32(std::uint32_t& v) {
        if (!avail(4)) return false;
        v = static_cast<std::uint32_t>(p[pos]) |
            (static_cast<std::uint32_t>(p[pos + 1]) << 8) |
            (static_cast<std::uint32_t>(p[pos + 2]) << 16) |
            (static_cast<std::uint32_t>(p[pos + 3]) << 24);
        pos += 4;
        return true;
    }
    bool i32(std::int32_t& v) { std::uint32_t u = 0; if (!u32(u)) return false; v = static_cast<std::int32_t>(u); return true; }
    bool u64(std::uint64_t& v) {
        if (!avail(8)) return false;
        v = 0;
        for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[pos + i]) << (8 * i);
        pos += 8;
        return true;
    }
    bool f32(float& v) { std::uint32_t u = 0; if (!u32(u)) return false; std::memcpy(&v, &u, 4); return true; }
    bool f64(double& v) { std::uint64_t u = 0; if (!u64(u)) return false; std::memcpy(&v, &u, 8); return true; }
    bool str(std::string& s) {
        std::uint32_t len = 0;
        if (!u32(len) || !avail(len)) return false;
        s.assign(reinterpret_cast<const char*>(p + pos), len);
        pos += len;
        return true;
    }
};

// The fewest bytes takeWorldSnapshot writes for one body record (an empty material and no
// joints) and the bytes of one joint record.
constexpr std::size_t kBodyRecMinBytes = 4 + 2 + 1 + 1 + 4 + 4 + 1 + 4 + 12 + 4 + 4 + 4 + 4;
constexpr std::size_t kJointRecBytes = 4 + 2 + 1 + 1 + 4 + 4;

// A snapshot can come from another peer, so the body and joint tables it carries are checked
// before they replace this world's: every index they hold names a record of the right kind
// (free-list entries name dead records, once each; joint ends and a body's joints name records
// that are alive and name each other back), every enum is one the engine has, live records have
// Box3D ids, and the counts are the live records. Box3D's half checks its own bytes.
bool tablesConsistent(const std::vector<world_detail::BodyRec>& bodies, const std::vector<std::uint32_t>& freeBodies,
                      std::int32_t bodyCount, const std::vector<world_detail::JointRec>& joints,
                      const std::vector<std::uint32_t>& freeJoints, std::int32_t jointCount) {
    const auto freeListOk = [](const std::vector<std::uint32_t>& list, std::size_t size, auto alive) {
        std::vector<bool> seen(size, false);
        for (std::uint32_t s : list) {
            if (s >= size || seen[s] || alive(s)) return false;
            seen[s] = true;
        }
        return true;
    };
    std::int32_t liveBodies = 0, liveJoints = 0;
    for (const auto& r : bodies) {
        if (static_cast<std::uint8_t>(r.shape) > static_cast<std::uint8_t>(BodyShape::Mesh)) return false;
        if (!r.alive) {
            if (!r.joints.empty()) return false;
            continue;
        }
        if (r.id.index1 <= 0) return false;
        liveBodies++;
    }
    for (std::uint32_t slot = 0; slot < joints.size(); ++slot) {
        const auto& j = joints[slot];
        if (static_cast<std::uint8_t>(j.kind) > static_cast<std::uint8_t>(JointKind::Filter)) return false;
        if (!j.alive) continue;
        if (j.id.index1 <= 0) return false;
        for (std::uint32_t end : {j.a, j.b}) {
            if (end == kWorld) continue;
            if (end >= bodies.size() || !bodies[end].alive) return false;
            const auto& on = bodies[end].joints;
            if (std::find(on.begin(), on.end(), slot) == on.end()) return false;
        }
        liveJoints++;
    }
    for (std::uint32_t slot = 0; slot < bodies.size(); ++slot) {
        for (std::uint32_t j : bodies[slot].joints) {
            if (j >= joints.size() || !joints[j].alive || (joints[j].a != slot && joints[j].b != slot)) return false;
        }
    }
    return liveBodies == bodyCount && liveJoints == jointCount &&
           freeListOk(freeBodies, bodies.size(), [&](std::uint32_t s) { return bodies[s].alive; }) &&
           freeListOk(freeJoints, joints.size(), [&](std::uint32_t s) { return joints[s].alive; });
}

// The ropes' and cloths' state. As with structures' plans, the things themselves are not in it: a
// snapshot is of a world that has the same ones. A world without any adds nothing to its own.
void writeThin(std::vector<std::uint8_t>& out, const ThinSolver& t) {
    if (!t.any()) return;
    wU32(out, static_cast<std::uint32_t>(t.things.size()));
    for (const auto& k : t.things) {
        wU8(out, k ? 1 : 0);
        if (k) k->write(out);
    }
    wU32(out, static_cast<std::uint32_t>(t.carried.size()));
    for (const auto& c : t.carried) {
        wU32(out, c.body);
        for (double f : c.force) wF64(out, f);
        for (double f : c.torque) wF64(out, f);
    }
    wU32(out, static_cast<std::uint32_t>(t.kept.size()));
    for (const auto& p : t.kept) {
        wU64(out, p.key);
        for (double f : p.force) wF64(out, f);
        for (double n : p.n) wF64(out, n);
        for (double a : p.at) wF64(out, a);
        wU8(out, p.gone ? 1 : 0);
    }
}

bool readThin(const std::uint8_t* data, std::size_t size, std::size_t& pos, ThinSolver& t,
              const std::vector<world_detail::BodyRec>& bodies, bool apply) {
    if (!t.any()) return true;
    SnapCursor c{data, size, pos};
    std::uint32_t things = 0, carried = 0, kept = 0;
    const auto lives = [&](std::uint32_t b) { return b < bodies.size() && bodies[b].alive; };
    if (!c.u32(things) || things != t.things.size()) return false;
    for (const auto& k : t.things) {
        std::uint8_t there = 0;
        if (!c.u8(there) || (there != 0) != (k != nullptr)) return false;
        if (k && !k->read(data, size, c.pos, apply, lives)) return false;
    }
    if (!c.u32(carried) || !c.fits(carried, 52)) return false;
    std::vector<ThinSolver::Carry> nc(carried);
    for (auto& k : nc) {
        if (!c.u32(k.body) || !lives(k.body)) return false;
        for (double& f : k.force) if (!c.f64(f) || !std::isfinite(f)) return false;
        for (double& f : k.torque) if (!c.f64(f) || !std::isfinite(f)) return false;
    }
    if (!c.u32(kept) || !c.fits(kept, 81)) return false;
    std::vector<ThinSolver::Kept> np(kept);
    for (auto& k : np) {
        std::uint8_t gone = 0;
        if (!c.u64(k.key)) return false;
        for (double& f : k.force) if (!c.f64(f) || !std::isfinite(f)) return false;
        for (double& n : k.n) if (!c.f64(n) || !std::isfinite(n)) return false;
        for (double& a : k.at) if (!c.f64(a) || !std::isfinite(a)) return false;
        if (!c.u8(gone) || gone > 1) return false;
        k.gone = gone != 0;
    }
    if (apply) {
        t.carried = std::move(nc);
        t.kept = std::move(np);
        t.touching.clear();
    }
    pos = c.pos;
    return true;
}

} // namespace

bool World::takeWorldSnapshot(std::vector<std::uint8_t>& out) {
    join();
    out.clear();
    if (!b3World_IsValid(impl_->world)) return false;
    b3WorldSnapshot snap = b3World_TakeSnapshot(impl_->world);
    if (!snap.data || snap.size <= 0) return false;

    out.reserve(static_cast<std::size_t>(snap.size) + 256 + impl_->bodies.size() * 64 + impl_->joints.size() * 24);
    wBytes(out, "BWR1", 4);
    wU32(out, 1u);
    wU32(out, static_cast<std::uint32_t>(snap.size));
    wBytes(out, snap.data, static_cast<std::size_t>(snap.size));
    b3FreeSnapshot(snap);

    wU32(out, static_cast<std::uint32_t>(impl_->bodies.size()));
    for (const auto& r : impl_->bodies) {
        wI32(out, r.id.index1);
        wU16(out, r.id.generation);
        const std::uint8_t flags = (r.alive ? 1u : 0u) | (r.fixed ? 2u : 0u) |
                                   (r.bullet ? 4u : 0u) | (r.events ? 8u : 0u);
        wU8(out, flags);
        wU8(out, r.snapGeom);
        wU32(out, r.layers);
        wU32(out, r.structure);
        wU8(out, static_cast<std::uint8_t>(r.shape));
        wF32(out, r.extentSize);
        for (int k = 0; k < 3; ++k) wF32(out, r.localHalf[k]);
        wF32(out, r.localRadius);
        wF32(out, r.localHalfHeight);
        wU32(out, static_cast<std::uint32_t>(r.material.size()));
        if (!r.material.empty()) wBytes(out, r.material.data(), r.material.size());
        wU32(out, static_cast<std::uint32_t>(r.joints.size()));
        for (std::uint32_t j : r.joints) wU32(out, j);
    }
    wU32(out, static_cast<std::uint32_t>(impl_->freeBodies.size()));
    for (std::uint32_t fb : impl_->freeBodies) wU32(out, fb);
    wI32(out, impl_->bodyCount);

    wU32(out, static_cast<std::uint32_t>(impl_->joints.size()));
    for (const auto& j : impl_->joints) {
        wI32(out, j.id.index1);
        wU16(out, j.id.generation);
        wU8(out, static_cast<std::uint8_t>(j.kind));
        wU8(out, j.alive ? 1u : 0u);
        wU32(out, j.a);
        wU32(out, j.b);
    }
    wU32(out, static_cast<std::uint32_t>(impl_->freeJoints.size()));
    for (std::uint32_t fj : impl_->freeJoints) wU32(out, fj);
    wI32(out, impl_->jointCount);

    for (int k = 0; k < 3; ++k) wF32(out, impl_->baseGravity[k]);
    wU64(out, impl_->steps);
    wF32(out, impl_->lastDt);
    wF64(out, impl_->simTime);
    writeThin(out, impl_->thin);
    std::vector<std::uint32_t> holding;
    for (std::uint32_t slot = 0; slot < impl_->bodies.size(); slot++) if (waterIn(slot) > 0) holding.push_back(slot);
    const Wakes& wakes = impl_->sea.wakes;
    if (holding.empty() && !wakes.any()) return true;
    wU32(out, static_cast<std::uint32_t>(holding.size()));
    for (const std::uint32_t slot : holding) wU32(out, slot), wF64(out, impl_->skins.at(slot).held), wF64(out, impl_->skins.at(slot).level);
    wU32(out, static_cast<std::uint32_t>(wakes.n));
    if (wakes.any()) {
        wF64(out, wakes.cell);
        wF64(out, static_cast<double>(wakes.fromX));
        wF64(out, static_cast<double>(wakes.fromZ));
        wU8(out, wakes.lies);
        for (const auto* f : {&wakes.rises, &wakes.runs, &wakes.pressed}) for (const float v : *f) wF32(out, v);
    }
    return true;
}

bool World::restoreWorldSnapshot(const std::uint8_t* data, std::size_t size) {
    join();
    if (!data || size < 16 || !b3World_IsValid(impl_->world)) return false;

    const std::uint16_t localWorld0 = static_cast<std::uint16_t>(impl_->world.index1 - 1u);
    const bool isEnvelope = (std::memcmp(data, "BWR1", 4) == 0);

    const std::uint8_t* b3Data = data;
    std::size_t b3Size = size;

    std::vector<world_detail::BodyRec> parsedBodies;
    std::vector<std::uint32_t> parsedFreeBodies;
    std::int32_t parsedBodyCount = 0;
    std::vector<world_detail::JointRec> parsedJoints;
    std::vector<std::uint32_t> parsedFreeJoints;
    std::int32_t parsedJointCount = 0;
    float parsedGravity[3] = {0.0f, -9.81f, 0.0f};
    std::uint64_t parsedSteps = 0;
    float parsedLastDt = 1.0f / 60.0f;
    double parsedSimTime = 0.0;
    std::size_t thinAt = 0;
    struct Holding { std::uint32_t body = 0; double held = 0, level = 0; };
    std::vector<Holding> holding;
    Wakes wakes;

    if (isEnvelope) {
        SnapCursor c{data, size, 4};
        std::uint32_t ver = 0, snapLen = 0;
        if (!c.u32(ver) || ver != 1u || !c.u32(snapLen) || !c.avail(snapLen)) return false;
        b3Data = data + c.pos;
        b3Size = snapLen;
        c.pos += snapLen;

        std::uint32_t bCount = 0;
        if (!c.u32(bCount) || !c.fits(bCount, kBodyRecMinBytes)) return false;
        parsedBodies.resize(bCount);
        for (std::uint32_t i = 0; i < bCount; ++i) {
            auto& r = parsedBodies[i];
            std::int32_t idx1 = 0;
            std::uint16_t gen = 0;
            std::uint8_t flags = 0, shapeU8 = 0;
            if (!c.i32(idx1) || !c.u16(gen) || !c.u8(flags) || !c.u8(r.snapGeom) ||
                !c.u32(r.layers) || !c.u32(r.structure) || !c.u8(shapeU8) || !c.f32(r.extentSize)) return false;
            r.id = idx1 > 0 ? b3BodyId{idx1, localWorld0, gen} : b3_nullBodyId;
            r.alive = (flags & 1u) != 0;
            r.fixed = (flags & 2u) != 0;
            r.bullet = (flags & 4u) != 0;
            r.events = (flags & 8u) != 0;
            r.shape = static_cast<BodyShape>(shapeU8);
            for (int k = 0; k < 3; ++k) if (!c.f32(r.localHalf[k])) return false;
            if (!c.f32(r.localRadius) || !c.f32(r.localHalfHeight) || !c.str(r.material)) return false;
            if (!std::isfinite(r.extentSize) || !world_detail::finite3f(r.localHalf) ||
                !std::isfinite(r.localRadius) || !std::isfinite(r.localHalfHeight)) return false;
            std::uint32_t jn = 0;
            if (!c.u32(jn) || !c.fits(jn, 4)) return false;
            r.joints.resize(jn);
            for (std::uint32_t k = 0; k < jn; ++k) if (!c.u32(r.joints[k])) return false;
        }
        std::uint32_t fbCount = 0;
        if (!c.u32(fbCount) || !c.fits(fbCount, 4)) return false;
        parsedFreeBodies.resize(fbCount);
        for (std::uint32_t i = 0; i < fbCount; ++i) if (!c.u32(parsedFreeBodies[i])) return false;
        if (!c.i32(parsedBodyCount)) return false;

        std::uint32_t jCount = 0;
        if (!c.u32(jCount) || !c.fits(jCount, kJointRecBytes)) return false;
        parsedJoints.resize(jCount);
        for (std::uint32_t i = 0; i < jCount; ++i) {
            auto& j = parsedJoints[i];
            std::int32_t idx1 = 0;
            std::uint16_t gen = 0;
            std::uint8_t kindU8 = 0, aliveU8 = 0;
            if (!c.i32(idx1) || !c.u16(gen) || !c.u8(kindU8) || !c.u8(aliveU8) ||
                !c.u32(j.a) || !c.u32(j.b)) return false;
            j.id = idx1 > 0 ? b3JointId{idx1, localWorld0, gen} : b3_nullJointId;
            j.kind = static_cast<JointKind>(kindU8);
            j.alive = aliveU8 != 0;
        }
        std::uint32_t fjCount = 0;
        if (!c.u32(fjCount) || !c.fits(fjCount, 4)) return false;
        parsedFreeJoints.resize(fjCount);
        for (std::uint32_t i = 0; i < fjCount; ++i) if (!c.u32(parsedFreeJoints[i])) return false;
        if (!c.i32(parsedJointCount)) return false;

        for (int k = 0; k < 3; ++k) if (!c.f32(parsedGravity[k])) return false;
        if (!c.u64(parsedSteps) || !c.f32(parsedLastDt) || !c.f64(parsedSimTime)) return false;
        thinAt = c.pos;
        if (!readThin(data, size, c.pos, impl_->thin, parsedBodies, false)) return false;
        std::uint32_t hCount = 0;
        const bool wet = c.pos != size;   // (what no water does anything in ends here)
        if (wet && !c.u32(hCount)) return false;
        if (!c.fits(hCount, 20)) return false;
        holding.resize(hCount);
        for (Holding& one : holding)
            if (!c.u32(one.body) || !c.f64(one.held) || !c.f64(one.level) || !std::isfinite(one.level) || !std::isfinite(one.held) || one.held < 0) return false;
        std::uint32_t side = 0;
        if ((wet && !c.u32(side)) || side > 1024) return false;
        if (side) {
            double fromX = 0, fromZ = 0;
            std::uint8_t lies = 0;
            const std::size_t all = static_cast<std::size_t>(side) * side;
            if (!c.f64(wakes.cell) || !c.f64(fromX) || !c.f64(fromZ) || !c.u8(lies) || !c.fits(static_cast<std::uint32_t>(3 * all), 4)) return false;
            if (!(wakes.cell > 0) || !(std::abs(fromX) < 1e15) || !(std::abs(fromZ) < 1e15) || (side & (side - 1)) || side < 16) return false;
            wakes.n = static_cast<int>(side);
            wakes.fromX = static_cast<std::int64_t>(fromX);
            wakes.fromZ = static_cast<std::int64_t>(fromZ);
            wakes.lies = lies != 0;
            for (auto* f : {&wakes.rises, &wakes.runs, &wakes.pressed}) {
                f->resize(all);
                for (float& v : *f) if (!c.f32(v) || !std::isfinite(v)) return false;
            }
        }
        if (c.pos != size) return false;
        if (!world_detail::finite3f(parsedGravity) || !std::isfinite(parsedLastDt) || !(parsedLastDt > 0.0f) ||
            !std::isfinite(parsedSimTime)) return false;
        if (!tablesConsistent(parsedBodies, parsedFreeBodies, parsedBodyCount,
                              parsedJoints, parsedFreeJoints, parsedJointCount)) return false;
    }

    if (!b3World_RestoreSnapshot(impl_->world, b3Data, static_cast<int>(b3Size))) return false;

    if (isEnvelope) {
        // Restored mesh/heightField shapes now reference Box3D's snapshotGeoSlots;
        // release any previous host-owned mesh/heightField blobs so repeated restores never leak.
        for (auto& old : impl_->bodies) {
            if (old.mesh) b3DestroyMesh(old.mesh);
            if (old.heightField) b3DestroyHeightField(old.heightField);
            old.mesh = nullptr;
            old.heightField = nullptr;
        }
        impl_->bodies = std::move(parsedBodies);
        impl_->freeBodies = std::move(parsedFreeBodies);
        impl_->bodyCount = parsedBodyCount;
        impl_->joints = std::move(parsedJoints);
        impl_->freeJoints = std::move(parsedFreeJoints);
        impl_->jointCount = parsedJointCount;
        for (int k = 0; k < 3; ++k) impl_->baseGravity[k] = parsedGravity[k];
        impl_->steps = parsedSteps;
        impl_->lastDt = parsedLastDt;
        impl_->simTime = parsedSimTime;
        impl_->sea.turnTo(parsedSimTime);
        readThin(data, size, thinAt, impl_->thin, impl_->bodies, true);
        // (Those of a world whose water has none, or another square, are not for it.)
        if (Wakes& now = impl_->sea.wakes; now.n == wakes.n && now.cell == wakes.cell) now = std::move(wakes);
        for (auto& [slot, skin] : impl_->skins) skin.held = skin.level = 0;
        for (const Holding& one : holding)
            if (const auto it = impl_->skins.find(one.body); it != impl_->skins.end()) it->second.held = one.held, it->second.level = one.level;
    }

    // Re-attach engine slot userData pointers (scrubbed inside Box3D snapshots) and refresh caches.
    for (std::uint32_t slot = 0; slot < impl_->bodies.size(); ++slot) {
        auto& r = impl_->bodies[slot];
        if (!r.alive || !b3Body_IsValid(r.id)) continue;
        b3Body_SetUserData(r.id, world_detail::tag(slot));
        const b3WorldTransform t = b3Body_GetTransform(r.id);
        r.currPose.p[0] = t.p.x;
        r.currPose.p[1] = t.p.y;
        r.currPose.p[2] = t.p.z;
        r.currPose.q[0] = t.q.v.x;
        r.currPose.q[1] = t.q.v.y;
        r.currPose.q[2] = t.q.v.z;
        r.currPose.q[3] = t.q.s;
        r.prevPose = r.currPose;
        world_detail::put(r.linVel, b3Body_GetLinearVelocity(r.id));
        world_detail::put(r.angVel, b3Body_GetAngularVelocity(r.id));
        r.aabbOf = b3_nullBodyId;
    }
    for (std::uint32_t slot = 0; slot < impl_->joints.size(); ++slot) {
        auto& j = impl_->joints[slot];
        if (!j.alive || !b3Joint_IsValid(j.id)) continue;
        b3Joint_SetUserData(j.id, world_detail::tag(slot));
    }
    for (const auto& f : impl_->fields) {
        if (!f) continue;
        for (const auto& [k, p] : f->patches) {
            if (b3Body_IsValid(p.bodyId)) b3Body_SetUserData(p.bodyId, world_detail::tag(f->bodySlot));
        }
    }

    impl_->moved.clear();
    impl_->broken.clear();
    impl_->touched.clear();
    impl_->hits.clear();
    impl_->prevMovedSlots.clear();
    impl_->fresh.clear();
    impl_->snapshotDirty = true;
    impl_->staticSnapDirty = true;
    return true;
}

namespace {

struct SnapRecord {
    std::string name;
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

// The records of a takeWorldSnapshot: Box3D's, then one for what this library keeps beside them.
bool snapshotRecords(const std::uint8_t* data, std::size_t size, std::vector<SnapRecord>& out) {
    if (!data || size < 4 || std::memcmp(data, "BWR1", 4) != 0) return false;
    SnapCursor c{data, size, 4};
    std::uint32_t ver = 0, len = 0, bodyCount = 0;
    if (!c.u32(ver) || ver != 1u || !c.u32(len) || !c.avail(len)) return false;
    const std::uint8_t* image = data + c.pos;
    c.pos += len;
    const std::size_t tables = c.pos;

    // Box3D's index of each live body, to its id here.
    std::unordered_map<std::int32_t, std::uint32_t> slotOf;
    if (!c.u32(bodyCount) || !c.fits(bodyCount, kBodyRecMinBytes)) return false;
    for (std::uint32_t slot = 0; slot < bodyCount; ++slot) {
        std::int32_t index1 = 0;
        std::uint16_t generation = 0;
        std::uint8_t flags = 0;
        std::string material;
        std::uint32_t joints = 0;
        if (!c.i32(index1) || !c.u16(generation) || !c.u8(flags)) return false;
        constexpr std::size_t kToMaterial = 1 + 4 + 4 + 1 + 4 + 12 + 4 + 4;
        if (!c.avail(kToMaterial)) return false;
        c.pos += kToMaterial;
        if (!c.str(material) || !c.u32(joints) || !c.fits(joints, 4)) return false;
        c.pos += std::size_t{joints} * 4;
        if (flags & 1u) slotOf[index1 - 1] = slot;
    }

    struct Listing {
        const std::uint8_t* image;
        const std::unordered_map<std::int32_t, std::uint32_t>& slotOf;
        std::vector<SnapRecord>& out;
    } listing{image, slotOf, out};
    const auto list = [](const char* name, int offset, int bytes, void* context) {
        auto& l = *static_cast<Listing*>(context);
        std::string named = name;
        if (named == "snapshot header") return;  // a hash of the rest
        if (named.starts_with("body ") && named.size() > 5 && named[5] >= '0' && named[5] <= '9') {
            const std::size_t end = named.find_first_not_of("0123456789", 5);
            const auto it = l.slotOf.find(std::atoi(named.c_str() + 5));
            const std::string rest = end == std::string::npos ? std::string() : named.substr(end);
            named = it != l.slotOf.end() ? "body " + std::to_string(it->second) + rest : "Box3D's " + named;
        }
        l.out.push_back({std::move(named), l.image + offset, static_cast<std::size_t>(bytes)});
    };
    if (!b3VisitSnapshotRecords(image, static_cast<int>(len), list, &listing)) return false;
    out.push_back({"bro's body and joint tables, gravity and clock", data + tables, size - tables});
    return true;
}

} // namespace

bool World::diffWorldSnapshots(const std::uint8_t* a, std::size_t sizeA, const std::uint8_t* b,
                               std::size_t sizeB, std::size_t limit, SnapshotDiff& out) {
    out = {};
    std::vector<SnapRecord> ra, rb;
    if (!snapshotRecords(a, sizeA, ra) || !snapshotRecords(b, sizeB, rb)) return false;
    std::unordered_map<std::string_view, const SnapRecord*> inA, inB;
    for (const auto& r : ra) inA.emplace(r.name, &r);
    for (const auto& r : rb) inB.emplace(r.name, &r);
    const auto note = [&](const std::string& name, const char* where) {
        if (out.count++ < limit) out.names.push_back(name + where);
    };
    for (const auto& r : ra) {
        const auto it = inB.find(r.name);
        if (it == inB.end()) note(r.name, " (only in a)");
        else if (it->second->size != r.size || std::memcmp(it->second->data, r.data, r.size) != 0) note(r.name, "");
    }
    for (const auto& r : rb)
        if (!inA.contains(r.name)) note(r.name, " (only in b)");
    return true;
}

}  // namespace bro::dynamics
