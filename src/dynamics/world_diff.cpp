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

}  // namespace bro::dynamics
