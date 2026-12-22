// Gradients through a live `bro.dynamics` world:
//   - `tape.bindDynamicsBody(world, bodyId, ['position', 'velocity', 'angular'])`
//   - `tape.stepDynamics(world, bodyIds, opts?) -> { positions, quaternions, velocities, angulars, ... }`
//
// The forward pass is the real Box3D step. The reverse pass is box3d's linear model of
// each step (box3d/diff.h): sub-stepped integration with the step's active contacts,
// sticking/sliding friction and rigid joints held fixed. Bound parameters are written back
// into the world through `LiveBinding`.
#include "bronze_host/host_diff_tape_internal.h"
#include "bronze_host/native_dynamics_internal.h"
#include "dynamics/world.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

using bro::dynamics::World;

bool readBodyIdList(Value v, std::vector<uint32_t>& out) {
    out.clear();
    if (ev::isNumber(v)) {
        int32_t id = static_cast<int32_t>(ev::toDouble(v));
        if (id >= 0) out.push_back(dynamics_detail::rawId(id));
        return !out.empty();
    }
    if (!ev::isObject(v)) return false;
    ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return false;
    const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV)));
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        int32_t id = static_cast<int32_t>(ev::toDouble(ev::getElement(arr.get(), i)));
        if (id < 0) return false;
        out.push_back(dynamics_detail::rawId(id));
    }
    return !out.empty();
}

DynamicsPropBinding* findDynBinding(DiffTapeState& st, int32_t worldId, uint32_t bodyRawId, const std::string& prop) {
    for (auto& b : st.dynamicsBindings) {
        if (b.worldId == worldId && b.bodyId == bodyRawId && b.prop == prop) return &b;
    }
    return nullptr;
}

void readF3(const brotensor::Tensor* t, float dst[3]) {
    std::vector<float> tmp = t->to_host_vector();
    for (int i = 0; i < 3 && i < static_cast<int>(tmp.size()); ++i) dst[i] = tmp[static_cast<size_t>(i)];
}

void writeF3(brotensor::Tensor* t, const float src[3]) {
    t->copy_from_host_raw(src, 3 * sizeof(float));
}

Value js_tapeBindDynamicsBody(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.bindDynamicsBody");
    if (!st) return ev::throwTypeError("DiffTape.bindDynamicsBody: invalid tape");
    if (args.size() < 3) {
        return ev::throwTypeError("DiffTape.bindDynamicsBody: expects (world, bodyId, props)");
    }
    auto* hw = static_cast<dynamics_detail::HostDynamicsWorld*>(dynamics_detail::g_dynamicsWorldClass.unwrap(args[0]));
    World* world = hw ? dynamics_detail::worldOf(hw->worldId) : nullptr;
    if (!world) return ev::throwTypeError("DiffTape.bindDynamicsBody: invalid dynamics world");

    const int32_t jsBodyId = static_cast<int32_t>(ev::toDouble(args[1]));
    const uint32_t bodyRaw = dynamics_detail::rawId(jsBodyId);
    if (!world->hasBody(bodyRaw)) return ev::throwRangeError("DiffTape.bindDynamicsBody: invalid bodyId");

    std::vector<std::string> props;
    if (!readStringArray(args[2], props, "DiffTape.bindDynamicsBody")) return ev::undefined();

    const int32_t worldId = hw->worldId;
    const brotensor::Device dev = brotensor::default_device();
    ev::ObjectBuilder out;

    for (const std::string& prop : props) {
        if (auto* ex = findDynBinding(*st, worldId, bodyRaw, prop)) {
            out.set(prop, ex->paramJs.get());
            continue;
        }
        float init[3] = {0, 0, 0};
        std::function<void(brotensor::Tensor*)> pullImpl;
        std::function<void(brotensor::Tensor*)> pushImpl;

        if (prop == "position") {
            auto p = world->pose(bodyRaw);
            init[0] = p.p[0]; init[1] = p.p[1]; init[2] = p.p[2];
            pullImpl = [worldId, bodyRaw](brotensor::Tensor* t) {
                if (auto* w = dynamics_detail::worldOf(worldId); w && w->hasBody(bodyRaw)) {
                    auto p = w->pose(bodyRaw);
                    writeF3(t, p.p);
                }
            };
            pushImpl = [worldId, bodyRaw](brotensor::Tensor* t) {
                if (auto* w = dynamics_detail::worldOf(worldId); w && w->hasBody(bodyRaw)) {
                    auto p = w->pose(bodyRaw);
                    readF3(t, p.p);
                    w->setPose(bodyRaw, p);
                }
            };
        } else if (prop == "velocity") {
            float lin[3] = {}, ang[3] = {};
            world->velocity(bodyRaw, lin, ang);
            std::memcpy(init, lin, sizeof(init));
            pullImpl = [worldId, bodyRaw](brotensor::Tensor* t) {
                if (auto* w = dynamics_detail::worldOf(worldId); w && w->hasBody(bodyRaw)) {
                    float l[3] = {}, a[3] = {};
                    w->velocity(bodyRaw, l, a);
                    writeF3(t, l);
                }
            };
            pushImpl = [worldId, bodyRaw](brotensor::Tensor* t) {
                if (auto* w = dynamics_detail::worldOf(worldId); w && w->hasBody(bodyRaw)) {
                    float l[3] = {}, a[3] = {};
                    w->velocity(bodyRaw, l, a);
                    readF3(t, l);
                    w->setVelocity(bodyRaw, l, a);
                }
            };
        } else if (prop == "angular") {
            float lin[3] = {}, ang[3] = {};
            world->velocity(bodyRaw, lin, ang);
            std::memcpy(init, ang, sizeof(init));
            pullImpl = [worldId, bodyRaw](brotensor::Tensor* t) {
                if (auto* w = dynamics_detail::worldOf(worldId); w && w->hasBody(bodyRaw)) {
                    float l[3] = {}, a[3] = {};
                    w->velocity(bodyRaw, l, a);
                    writeF3(t, a);
                }
            };
            pushImpl = [worldId, bodyRaw](brotensor::Tensor* t) {
                if (auto* w = dynamics_detail::worldOf(worldId); w && w->hasBody(bodyRaw)) {
                    float l[3] = {}, a[3] = {};
                    w->velocity(bodyRaw, l, a);
                    readF3(t, a);
                    w->setVelocity(bodyRaw, l, a);
                }
            };
        } else {
            return ev::throwTypeError("DiffTape.bindDynamicsBody: prop must be 'position', 'velocity', or 'angular'");
        }

        brotensor::Tensor initT = brotensor::Tensor::from_host_on(dev, init, 1, 3);
        brotensor::Tensor* pPtr = nullptr;
        Value pJs = st->registerLiveParam(
            "dyn:" + std::to_string(worldId) + ":" + std::to_string(bodyRaw) + ":" + prop,
            std::move(initT), nullptr, nullptr, pPtr);
        st->liveBindings.back().pullFromLive = [pullImpl, pPtr]() { if (pullImpl) pullImpl(pPtr); };
        st->liveBindings.back().pushToLive = [pushImpl, pPtr]() { if (pushImpl) pushImpl(pPtr); };

        DynamicsPropBinding db;
        db.worldId = worldId;
        db.bodyId = bodyRaw;
        db.prop = prop;
        db.paramJs.set(pJs);
        db.paramTensor = pPtr;
        st->dynamicsBindings.push_back(std::move(db));
        out.set(prop, pJs);
    }
    return out.get();
}

struct SavedDynRollout {
    brotensor::Device dev = brotensor::Device::CPU;
    int B = 0, steps = 1;
    float reg = 1e-6f;
    std::vector<World::DiffStepPtr> records;
    std::vector<int> posSlots, velSlots, angSlots;
    int forcesSlot = -1, torquesSlot = -1;
    int outPosSlot = -1, outQuatSlot = -1, outVelSlot = -1, outAngSlot = -1;
};

Value js_tapeStepDynamics(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.stepDynamics");
    if (!st) return ev::throwTypeError("DiffTape.stepDynamics: invalid tape");
    if (args.size() < 2) {
        return ev::throwTypeError("DiffTape.stepDynamics: expects (world, bodyIds, opts?)");
    }
    auto* hw = static_cast<dynamics_detail::HostDynamicsWorld*>(dynamics_detail::g_dynamicsWorldClass.unwrap(args[0]));
    World* world = hw ? dynamics_detail::worldOf(hw->worldId) : nullptr;
    if (!world) return ev::throwTypeError("DiffTape.stepDynamics: invalid dynamics world");

    std::vector<uint32_t> bodyIds;
    if (!readBodyIdList(args[1], bodyIds)) {
        return ev::throwTypeError("DiffTape.stepDynamics: bodyIds must be a body id or non-empty array of body ids");
    }
    const int B = static_cast<int>(bodyIds.size());
    for (uint32_t bid : bodyIds) {
        if (!world->hasBody(bid)) return ev::throwRangeError("DiffTape.stepDynamics: unknown bodyId");
    }

    int steps = 1, substeps = 4;
    float dt = 1.0f / 60.0f, reg = 1e-6f;
    bool restoreAfter = false;
    Value forcesJs = ev::undefined(), torquesJs = ev::undefined();
    brotensor::Tensor* forcesT = nullptr;
    brotensor::Tensor* torquesT = nullptr;

    if (args.size() >= 3 && ev::isObject(args[2])) {
        const ev::Options oP(args[2], "DiffTape.stepDynamics",
                             {"steps", "substeps", "dt", "reg", "restoreAfter", "forces", "torques"});
        steps = std::max(1, readOptInt(oP, "steps", 1));
        substeps = std::max(1, readOptInt(oP, "substeps", 4));
        dt = std::max(1e-5f, static_cast<float>(readOptDouble(oP, "dt", 1.0 / 60.0)));
        reg = std::max(1e-8f, static_cast<float>(readOptDouble(oP, "reg", 1e-6)));
        restoreAfter = readOptBool(oP, "restoreAfter", false);
        forcesJs = oP.get("forces");
        torquesJs = oP.get("torques");
        if (!ev::isUndefined(forcesJs) && !ev::isNull(forcesJs)) forcesT = brotensor::api::getTensorFromHandle(forcesJs);
        if (!ev::isUndefined(torquesJs) && !ev::isNull(torquesJs)) torquesT = brotensor::api::getTensorFromHandle(torquesJs);
    }

    const brotensor::Device dev = forcesT ? forcesT->device : (torquesT ? torquesT->device : brotensor::default_device());
    auto saved = std::make_shared<SavedDynRollout>();
    saved->dev = dev;
    saved->B = B;
    saved->steps = steps;
    saved->reg = reg;
    saved->posSlots.assign(static_cast<size_t>(B), -1);
    saved->velSlots.assign(static_cast<size_t>(B), -1);
    saved->angSlots.assign(static_cast<size_t>(B), -1);

    // Save initial body poses/velocities if caller wants rollout to restore state after stepping
    struct InitBodySnap { bro::dynamics::Pose p; float lin[3]; float ang[3]; };
    std::vector<InitBodySnap> initSnaps(static_cast<size_t>(B));
    for (int i = 0; i < B; ++i) {
        initSnaps[i].p = world->pose(bodyIds[i]);
        world->velocity(bodyIds[i], initSnaps[i].lin, initSnaps[i].ang);
    }

    // Apply any LiveBinding-bound initial position/velocity/angular values to the live world before rollout!
    bool anyReq = false;
    for (int i = 0; i < B; ++i) {
        const uint32_t bid = bodyIds[i];
        if (auto* b = findDynBinding(*st, hw->worldId, bid, "position")) {
            auto p = world->pose(bid);
            readF3(b->paramTensor, p.p);
            world->setPose(bid, p);
            saved->posSlots[i] = st->ensureSlot(b->paramJs.get(), b->paramTensor);
            anyReq = anyReq || st->slots[saved->posSlots[i]].requiresGrad;
        }
        float lin[3] = {}, ang[3] = {};
        world->velocity(bid, lin, ang);
        bool velChanged = false;
        if (auto* b = findDynBinding(*st, hw->worldId, bid, "velocity")) {
            readF3(b->paramTensor, lin);
            velChanged = true;
            saved->velSlots[i] = st->ensureSlot(b->paramJs.get(), b->paramTensor);
            anyReq = anyReq || st->slots[saved->velSlots[i]].requiresGrad;
        }
        if (auto* b = findDynBinding(*st, hw->worldId, bid, "angular")) {
            readF3(b->paramTensor, ang);
            velChanged = true;
            saved->angSlots[i] = st->ensureSlot(b->paramJs.get(), b->paramTensor);
            anyReq = anyReq || st->slots[saved->angSlots[i]].requiresGrad;
        }
        if (velChanged) world->setVelocity(bid, lin, ang);
    }

    std::vector<float> forcesH, torquesH;
    if (forcesT) {
        forcesH = forcesT->to_host_vector();
        saved->forcesSlot = st->ensureSlot(forcesJs, forcesT);
        anyReq = anyReq || st->slots[saved->forcesSlot].requiresGrad;
    }
    if (torquesT) {
        torquesH = torquesT->to_host_vector();
        saved->torquesSlot = st->ensureSlot(torquesJs, torquesT);
        anyReq = anyReq || st->slots[saved->torquesSlot].requiresGrad;
    }

    std::vector<float> outPosH(static_cast<size_t>(B * 3), 0.0f);
    std::vector<float> outQuatH(static_cast<size_t>(B * 4), 0.0f);
    std::vector<float> outVelH(static_cast<size_t>(B * 3), 0.0f);
    std::vector<float> outAngH(static_cast<size_t>(B * 3), 0.0f);
    // Summed over steps.
    World::DiffStepStats total;

    saved->records.reserve(static_cast<size_t>(steps));
    for (int s = 0; s < steps; ++s) {
        World::DiffStepStats stats;
        const float* fPtr = (forcesH.size() >= static_cast<size_t>(B * 3)) ? forcesH.data() : nullptr;
        const float* tPtr = (torquesH.size() >= static_cast<size_t>(B * 3)) ? torquesH.data() : nullptr;
        auto rec = world->diffCaptureStep(bodyIds.data(), static_cast<size_t>(B), dt, substeps,
                                          fPtr, tPtr,
                                          outPosH.data(), outQuatH.data(), outVelH.data(), outAngH.data(),
                                          &stats);
        total.contactPoints += stats.contactPoints;
        total.stickingManifolds += stats.stickingManifolds;
        total.slidingManifolds += stats.slidingManifolds;
        total.joints += stats.joints;
        total.unmodeledJoints += stats.unmodeledJoints;
        saved->records.push_back(std::move(rec));
    }

    if (restoreAfter) {
        for (int i = 0; i < B; ++i) {
            world->setPose(bodyIds[i], initSnaps[i].p);
            world->setVelocity(bodyIds[i], initSnaps[i].lin, initSnaps[i].ang);
        }
    }

    brotensor::Tensor* pPtr = nullptr;
    brotensor::Tensor* qPtr = nullptr;
    brotensor::Tensor* vPtr = nullptr;
    brotensor::Tensor* aPtr = nullptr;
    Value pJs = st->allocArenaOutput(dev, B, 3, brotensor::Dtype::FP32, pPtr);
    Value qJs = st->allocArenaOutput(dev, B, 4, brotensor::Dtype::FP32, qPtr);
    Value vJs = st->allocArenaOutput(dev, B, 3, brotensor::Dtype::FP32, vPtr);
    Value aJs = st->allocArenaOutput(dev, B, 3, brotensor::Dtype::FP32, aPtr);
    pPtr->copy_from_host_raw(outPosH.data(), outPosH.size() * sizeof(float));
    qPtr->copy_from_host_raw(outQuatH.data(), outQuatH.size() * sizeof(float));
    vPtr->copy_from_host_raw(outVelH.data(), outVelH.size() * sizeof(float));
    aPtr->copy_from_host_raw(outAngH.data(), outAngH.size() * sizeof(float));

    saved->outPosSlot = st->ensureSlot(pJs, pPtr, anyReq);
    saved->outQuatSlot = st->ensureSlot(qJs, qPtr, anyReq);
    saved->outVelSlot = st->ensureSlot(vJs, vPtr, anyReq);
    saved->outAngSlot = st->ensureSlot(aJs, aPtr, anyReq);

    if (anyReq && st->recording) {
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = saved->outPosSlot;
        op.customBackward = [saved](DiffTapeState& tape, const TapeOp&, std::string*) -> bool {
            const bool hP = tape.slots[saved->outPosSlot].hasGrad;
            const bool hQ = tape.slots[saved->outQuatSlot].hasGrad;
            const bool hV = tape.slots[saved->outVelSlot].hasGrad;
            const bool hA = tape.slots[saved->outAngSlot].hasGrad;
            if (!hP && !hQ && !hV && !hA) return true;

            const int B = saved->B;
            std::vector<World::DiffBodyGrad> grads(static_cast<size_t>(B));
            if (hP) {
                auto g = tape.slots[saved->outPosSlot].grad.to_host_vector();
                for (int i = 0; i < B; ++i) std::memcpy(grads[i].dPos, g.data() + i * 3, 3 * sizeof(float));
            }
            if (hQ) {
                auto g = tape.slots[saved->outQuatSlot].grad.to_host_vector();
                for (int i = 0; i < B; ++i) std::memcpy(grads[i].dQuat, g.data() + i * 4, 4 * sizeof(float));
            }
            if (hV) {
                auto g = tape.slots[saved->outVelSlot].grad.to_host_vector();
                for (int i = 0; i < B; ++i) std::memcpy(grads[i].dLinVel, g.data() + i * 3, 3 * sizeof(float));
            }
            if (hA) {
                auto g = tape.slots[saved->outAngSlot].grad.to_host_vector();
                for (int i = 0; i < B; ++i) std::memcpy(grads[i].dAngVel, g.data() + i * 3, 3 * sizeof(float));
            }

            std::vector<float> dF(static_cast<size_t>(B * 3), 0.0f);
            std::vector<float> dT(static_cast<size_t>(B * 3), 0.0f);
            std::vector<const World::DiffStepRecord*> recs(static_cast<size_t>(saved->steps));
            for (int s = 0; s < saved->steps; ++s) recs[static_cast<size_t>(s)] = saved->records[static_cast<size_t>(s)].get();
            World::diffBackwardRollout(recs.data(), recs.size(), saved->reg, grads.data(),
                                       saved->forcesSlot >= 0 ? dF.data() : nullptr,
                                       saved->torquesSlot >= 0 ? dT.data() : nullptr);

            for (int i = 0; i < B; ++i) {
                if (saved->posSlots[i] >= 0 && tape.slots[saved->posSlots[i]].requiresGrad)
                    tape.accumulateGrad(saved->posSlots[i], brotensor::Tensor::from_host_on(saved->dev, grads[i].dPos, 1, 3));
                if (saved->velSlots[i] >= 0 && tape.slots[saved->velSlots[i]].requiresGrad)
                    tape.accumulateGrad(saved->velSlots[i], brotensor::Tensor::from_host_on(saved->dev, grads[i].dLinVel, 1, 3));
                if (saved->angSlots[i] >= 0 && tape.slots[saved->angSlots[i]].requiresGrad)
                    tape.accumulateGrad(saved->angSlots[i], brotensor::Tensor::from_host_on(saved->dev, grads[i].dAngVel, 1, 3));
            }
            if (saved->forcesSlot >= 0 && tape.slots[saved->forcesSlot].requiresGrad) {
                tape.accumulateGrad(saved->forcesSlot, brotensor::Tensor::from_host_on(saved->dev, dF.data(), B, 3));
            }
            if (saved->torquesSlot >= 0 && tape.slots[saved->torquesSlot].requiresGrad) {
                tape.accumulateGrad(saved->torquesSlot, brotensor::Tensor::from_host_on(saved->dev, dT.data(), B, 3));
            }
            return true;
        };
        st->ops.push_back(std::move(op));
    }

    ev::ObjectBuilder out;
    out.set("positions", pJs);
    out.set("quaternions", qJs);
    out.set("velocities", vJs);
    out.set("angulars", aJs);
    out.set("activeContacts", ev::fromDouble(static_cast<double>(total.contactPoints)));
    out.set("stickingContacts", ev::fromDouble(static_cast<double>(total.stickingManifolds)));
    out.set("slidingContacts", ev::fromDouble(static_cast<double>(total.slidingManifolds)));
    out.set("activeJoints", ev::fromDouble(static_cast<double>(total.joints)));
    out.set("unmodeledJoints", ev::fromDouble(static_cast<double>(total.unmodeledJoints)));
    return out.get();
}

}  // namespace

void registerDiffTapeDynamicsMethods(ev::ObjectBuilder& b) {
    b.def("bindDynamicsBody", 3, js_tapeBindDynamicsBody);
    b.def("stepDynamics", 2, js_tapeStepDynamics);
}

}  // namespace bro::bronze_host::diff_tape_detail
