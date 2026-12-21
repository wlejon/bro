#include "dynamics/world_internal.h"
#include "box3d/diff.h"

#include <cstring>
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
    if (!bodies || bodyCount == 0) return rec;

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

bool World::takeWorldSnapshot(std::vector<std::uint8_t>& out) {
    join();
    out.clear();
    if (!b3World_IsValid(impl_->world)) return false;
    b3WorldSnapshot snap = b3World_TakeSnapshot(impl_->world);
    if (!snap.data || snap.size <= 0) return false;
    out.assign(snap.data, snap.data + snap.size);
    b3FreeSnapshot(snap);
    return true;
}

bool World::restoreWorldSnapshot(const std::uint8_t* data, std::size_t size) {
    join();
    if (!data || size == 0 || !b3World_IsValid(impl_->world)) return false;
    if (!b3World_RestoreSnapshot(impl_->world, data, static_cast<int>(size))) return false;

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

}  // namespace bro::dynamics
