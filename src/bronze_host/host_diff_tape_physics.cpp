// Differentiable XPBD particle solver with smooth SDF contact (`DiffTape.physicsRollout`).
// The reverse pass keeps a checkpoint every ~sqrt(T) substeps and replays each segment
// forward from its checkpoint, so memory grows as O(sqrt(T)).
#include "bronze_host/host_diff_tape_internal.h"
#include "bronze_host/host_diff_tape_physics_kernels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct XpbdKernelSet {
    std::shared_ptr<const brokernel::CompileResult> mod;
    const brokernel::CompiledKernel* predictFwd = nullptr;
    const brokernel::CompiledKernel* predictBwd = nullptr;
    const brokernel::CompiledKernel* distFwd = nullptr;
    const brokernel::CompiledKernel* applyDx = nullptr;
    const brokernel::CompiledKernel* distBwd = nullptr;
    const brokernel::CompiledKernel* contactFwd = nullptr;
    const brokernel::CompiledKernel* contactBwd = nullptr;
    const brokernel::CompiledKernel* velFwd = nullptr;
    const brokernel::CompiledKernel* velBwd = nullptr;
};

const XpbdKernelSet* getXpbdKernels(std::string* err) {
    static std::mutex s_mu;
    static XpbdKernelSet s_ks;
    static bool s_ready = false;
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_ready) return &s_ks;

    brokernel::Compiler compiler;
    brokernel::CompileOptions copts;
    copts.compile_cpu = true;
    copts.compile_all_functions = true;

    auto m = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kXpbdPhysicsBkSrc, "diff_tape_xpbd_physics.bk", copts));
    if (!m->ok) {
        if (err) *err = "xpbd physics compile failed: " + m->diagnostics.format_all();
        return nullptr;
    }
    s_ks.predictFwd = m->find_kernel("xpbd_predict_fwd");
    s_ks.predictBwd = m->find_kernel("xpbd_predict_bwd");
    s_ks.distFwd = m->find_kernel("xpbd_dist_jacobi_fwd");
    s_ks.applyDx = m->find_kernel("xpbd_apply_dx");
    s_ks.distBwd = m->find_kernel("xpbd_dist_jacobi_bwd");
    s_ks.contactFwd = m->find_kernel("xpbd_contact_fwd");
    s_ks.contactBwd = m->find_kernel("xpbd_contact_bwd");
    s_ks.velFwd = m->find_kernel("xpbd_vel_update_fwd");
    s_ks.velBwd = m->find_kernel("xpbd_vel_update_bwd");
    if (!s_ks.predictFwd || !s_ks.predictBwd || !s_ks.distFwd || !s_ks.applyDx ||
        !s_ks.distBwd || !s_ks.contactFwd || !s_ks.contactBwd || !s_ks.velFwd || !s_ks.velBwd) {
        if (err) *err = "missing compiled xpbd physics kernel";
        return nullptr;
    }
    s_ks.mod = std::move(m);
    s_ready = true;
    return &s_ks;
}

struct XpbdCfg {
    int steps = 1;
    int substeps = 2;
    int xpbdIters = 4;
    int checkpointStride = 0; // 0 = auto sqrt(totalSubsteps)
    float dt = 0.02f;
    float damping = 0.05f;
    float groundY = -1e5f;
    bool hasGround = false;
    float contactBeta = 40.0f;
    float friction = 0.2f;
    float omega = 1.0f; // Jacobi relaxation (auto 0.7 when C > 1 else 1.0)
    float gx = 0.0f, gy = -9.81f, gz = 0.0f;
};

struct GpuCheckpoint {
    int substepIdx = 0;
    brotensor::Tensor x;
    brotensor::Tensor v;
};

struct SubstepIntermediates {
    brotensor::Tensor xStart;
    brotensor::Tensor xPred;
    std::vector<brotensor::Tensor> xBeforeIter;
    brotensor::Tensor xBeforeContact;
};

struct GpuPhysicsState {
    brotensor::Device dev = brotensor::Device::CPU;
    XpbdCfg cfg;
    int N = 0, C = 0, O = 0;
    int posSlot = -1, velSlot = -1, invMassSlot = -1;
    int forcesSlot = -1, consSlot = -1, obsSlot = -1;
    int outPosSlot = -1, outVelSlot = -1;
    brotensor::Tensor dummyForces, dummyCons, dummyObs;
    std::vector<GpuCheckpoint> checkpoints;
};

bool runOneSubstepForward(
    const XpbdKernelSet& ks, const GpuPhysicsState& ps,
    brotensor::Tensor& xCur, brotensor::Tensor& vCur,
    brotensor::Tensor* invMT, brotensor::Tensor* forcesT,
    brotensor::Tensor* consT, brotensor::Tensor* obsT,
    SubstepIntermediates* recordOut, std::string* err) {
    const brotensor::Device dev = ps.dev;
    const int N = ps.N;
    const float h = ps.cfg.dt / static_cast<float>(ps.cfg.substeps);
    const float invH = 1.0f / h;
    const float invH2 = invH * invH;
    const float dampFac = std::max(0.0f, 1.0f - ps.cfg.damping * h);

    auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
    auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    auto fItem = [](float v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    const brokernel::GridShape gN(static_cast<uint32_t>(std::max(N, 1)));
    const brokernel::GridShape gN3(static_cast<uint32_t>(std::max(N * 3, 1)));
    const brokernel::GridShape gC(static_cast<uint32_t>(std::max(ps.C, 1)));

    brotensor::Tensor xStart = xCur.clone();
    if (recordOut) recordOut->xStart = xStart.clone();

    // 1. Symplectic predict
    brotensor::Tensor xPred = brotensor::Tensor::empty_on(dev, N, 3, brotensor::Dtype::FP32);
    {
        const std::array<KernelDispatchItem, 12> items = {
            tItem(&xStart), tItem(&vCur), tItem(invMT), tItem(forcesT), tItem(&xPred),
            iItem(N), iItem(ps.forcesSlot >= 0 ? 1 : 0),
            fItem(h), fItem(dampFac), fItem(ps.cfg.gx), fItem(ps.cfg.gy), fItem(ps.cfg.gz),
        };
        if (!dispatchCompiledKernelOnTensors(*ks.predictFwd, gN, items, false, err)) return false;
    }
    if (recordOut) {
        recordOut->xPred = xPred.clone();
        recordOut->xBeforeIter.clear();
        recordOut->xBeforeIter.reserve(static_cast<size_t>(ps.cfg.xpbdIters));
    }

    // 2. Parallel Jacobi XPBD distance constraint iterations
    brotensor::Tensor xWork = std::move(xPred);
    if (ps.C > 0) {
        for (int it = 0; it < ps.cfg.xpbdIters; ++it) {
            if (recordOut) recordOut->xBeforeIter.push_back(xWork.clone());
            brotensor::Tensor dxAcc = brotensor::Tensor::zeros_on(dev, N, 3, brotensor::Dtype::FP32);
            const std::array<KernelDispatchItem, 7> distItems = {
                tItem(&xWork), tItem(invMT), tItem(consT), tItem(&dxAcc),
                iItem(ps.C), fItem(invH2), fItem(ps.cfg.omega),
            };
            if (!dispatchCompiledKernelOnTensors(*ks.distFwd, gC, distItems, false, err)) return false;
            brotensor::Tensor xNext = brotensor::Tensor::empty_on(dev, N, 3, brotensor::Dtype::FP32);
            const std::array<KernelDispatchItem, 4> applyItems = {
                tItem(&xWork), tItem(&dxAcc), tItem(&xNext), iItem(N * 3),
            };
            if (!dispatchCompiledKernelOnTensors(*ks.applyDx, gN3, applyItems, false, err)) return false;
            xWork = std::move(xNext);
        }
    }
    if (recordOut) recordOut->xBeforeContact = xWork.clone();

    // 3. Smooth ground + spherical SDF contacts + Coulomb friction
    brotensor::Tensor xAfter = brotensor::Tensor::empty_on(dev, N, 3, brotensor::Dtype::FP32);
    if (ps.cfg.hasGround || ps.O > 0) {
        const std::array<KernelDispatchItem, 11> cItems = {
            tItem(&xWork), tItem(&xStart), tItem(invMT), tItem(obsT), tItem(&xAfter),
            iItem(N), iItem(ps.O), iItem(ps.cfg.hasGround ? 1 : 0),
            fItem(ps.cfg.groundY), fItem(ps.cfg.contactBeta), fItem(ps.cfg.friction),
        };
        if (!dispatchCompiledKernelOnTensors(*ks.contactFwd, gN, cItems, false, err)) return false;
    } else {
        xAfter = std::move(xWork);
    }

    // 4. Velocity update v = (x_new - x_start) / h
    brotensor::Tensor vNext = brotensor::Tensor::empty_on(dev, N, 3, brotensor::Dtype::FP32);
    {
        const std::array<KernelDispatchItem, 6> vItems = {
            tItem(&xAfter), tItem(&xStart), tItem(invMT), tItem(&vNext), iItem(N), fItem(invH),
        };
        if (!dispatchCompiledKernelOnTensors(*ks.velFwd, gN, vItems, false, err)) return false;
    }

    xCur = std::move(xAfter);
    vCur = std::move(vNext);
    return true;
}

bool runOneSubstepBackward(
    const XpbdKernelSet& ks, const GpuPhysicsState& ps,
    const SubstepIntermediates& rec,
    brotensor::Tensor* invMT, brotensor::Tensor* consT, brotensor::Tensor* obsT,
    brotensor::Tensor& dxCur, brotensor::Tensor& dvCur,
    brotensor::Tensor& dForces, brotensor::Tensor& dCons, brotensor::Tensor& dObs,
    std::string* err) {
    const brotensor::Device dev = ps.dev;
    const int N = ps.N;
    const float h = ps.cfg.dt / static_cast<float>(ps.cfg.substeps);
    const float invH = 1.0f / h;
    const float invH2 = invH * invH;
    const float dampFac = std::max(0.0f, 1.0f - ps.cfg.damping * h);

    auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
    auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    auto fItem = [](float v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    const brokernel::GridShape gN(static_cast<uint32_t>(std::max(N, 1)));
    const brokernel::GridShape gC(static_cast<uint32_t>(std::max(ps.C, 1)));

    brotensor::Tensor dxStartAcc = brotensor::Tensor::zeros_on(dev, N, 3, brotensor::Dtype::FP32);

    // 4. Reverse velocity update: v_new = (x_new - x_start) / h
    {
        const std::array<KernelDispatchItem, 6> items = {
            tItem(invMT), tItem(&dvCur), tItem(&dxCur), tItem(&dxStartAcc), iItem(N), fItem(invH),
        };
        if (!dispatchCompiledKernelOnTensors(*ks.velBwd, gN, items, false, err)) return false;
    }
    dvCur = brotensor::Tensor::zeros_on(dev, N, 3, brotensor::Dtype::FP32);

    // 3. Reverse smooth contacts + friction
    brotensor::Tensor dxWork = brotensor::Tensor::zeros_on(dev, N, 3, brotensor::Dtype::FP32);
    if (ps.cfg.hasGround || ps.O > 0) {
        auto xBC = rec.xBeforeContact;
        auto xSt = rec.xStart;
        const std::array<KernelDispatchItem, 14> items = {
            tItem(&xBC), tItem(&xSt), tItem(invMT), tItem(obsT),
            tItem(&dxCur), tItem(&dxWork), tItem(&dxStartAcc), tItem(&dObs),
            iItem(N), iItem(ps.O), iItem(ps.cfg.hasGround ? 1 : 0),
            fItem(ps.cfg.groundY), fItem(ps.cfg.contactBeta), fItem(ps.cfg.friction),
        };
        if (!dispatchCompiledKernelOnTensors(*ks.contactBwd, gN, items, false, err)) return false;
    } else {
        dxWork = std::move(dxCur);
    }

    // 2. Reverse Jacobi XPBD iterations
    if (ps.C > 0) {
        for (int it = static_cast<int>(rec.xBeforeIter.size()) - 1; it >= 0; --it) {
            brotensor::Tensor dxPrev = dxWork.clone();
            auto xBef = rec.xBeforeIter[static_cast<size_t>(it)];
            const std::array<KernelDispatchItem, 9> items = {
                tItem(&xBef), tItem(invMT), tItem(consT),
                tItem(&dxWork), tItem(&dxPrev), tItem(&dCons),
                iItem(ps.C), fItem(invH2), fItem(ps.cfg.omega),
            };
            if (!dispatchCompiledKernelOnTensors(*ks.distBwd, gC, items, false, err)) return false;
            dxWork = std::move(dxPrev);
        }
    }

    // 1. Reverse predict: x_pred = x_start + h * (v_start * dampFac + h * (g + w * f))
    {
        const std::array<KernelDispatchItem, 9> items = {
            tItem(invMT), tItem(&dxWork), tItem(&dxStartAcc), tItem(&dvCur), tItem(&dForces),
            iItem(N), iItem(ps.forcesSlot >= 0 ? 1 : 0), fItem(h), fItem(dampFac),
        };
        if (!dispatchCompiledKernelOnTensors(*ks.predictBwd, gN, items, false, err)) return false;
    }

    dxCur = std::move(dxStartAcc);
    return true;
}

Value js_tapePhysicsRollout(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.physicsRollout");
    if (!st) return ev::throwTypeError("DiffTape.physicsRollout: invalid tape");
    if (args.size() < 3) {
        return ev::throwTypeError("DiffTape.physicsRollout: expects (pos0, vel0, invMass, forces?, constraints?, obstacles?, opts?)");
    }
    brotensor::Tensor* pos0T = brotensor::api::getTensorFromHandle(args[0]);
    brotensor::Tensor* vel0T = brotensor::api::getTensorFromHandle(args[1]);
    brotensor::Tensor* invMT = brotensor::api::getTensorFromHandle(args[2]);
    if (!pos0T || !vel0T || !invMT || pos0T->cols != 3 || vel0T->cols != 3 || pos0T->rows != vel0T->rows || invMT->rows != pos0T->rows) {
        return ev::throwRangeError("DiffTape.physicsRollout: expected pos0(N,3), vel0(N,3), invMass(N,1)");
    }
    brotensor::Tensor* forcesT = (args.size() >= 4 && !ev::isNull(args[3]) && !ev::isUndefined(args[3]))
                                     ? brotensor::api::getTensorFromHandle(args[3]) : nullptr;
    brotensor::Tensor* consT = (args.size() >= 5 && !ev::isNull(args[4]) && !ev::isUndefined(args[4]))
                                   ? brotensor::api::getTensorFromHandle(args[4]) : nullptr;
    brotensor::Tensor* obsT = (args.size() >= 6 && !ev::isNull(args[5]) && !ev::isUndefined(args[5]))
                                  ? brotensor::api::getTensorFromHandle(args[5]) : nullptr;

    if (consT && consT->cols != 4) {
        return ev::throwRangeError("DiffTape.physicsRollout: constraints must be (C, 4) [i, j, restLen, compliance]");
    }
    if (obsT && obsT->cols != 4) {
        return ev::throwRangeError("DiffTape.physicsRollout: obstacles must be (O, 4) [cx, cy, cz, radius]");
    }
    if (obsT && st->recording && obsT->rows > 16) {
        // xpbd_contact_bwd keeps the state before each obstacle in a fixed array of 16.
        return ev::throwRangeError("DiffTape.physicsRollout: a recording tape takes at most 16 obstacles");
    }

    std::string kerr;
    const XpbdKernelSet* ks = getXpbdKernels(&kerr);
    if (!ks) return ev::throwError("DiffTape.physicsRollout: " + kerr);

    auto ps = std::make_shared<GpuPhysicsState>();
    ps->dev = pos0T->device;
    ps->N = pos0T->rows;
    ps->C = consT ? consT->rows : 0;
    ps->O = obsT ? obsT->rows : 0;
    ps->cfg.omega = (ps->C > 1) ? 0.65f : 1.0f;

    if (args.size() >= 7 && ev::isObject(args[6])) {
        const ev::Options oP(args[6], "DiffTape.physicsRollout",
                             {"steps", "substeps", "xpbdIters", "checkpointStride", "dt", "damping", "contactBeta",
                              "friction", "omega", "groundY", "gravity"});
        auto ri = [&](const char* k, int def, int lo) {
            Value v = oP.get(k);
            return ev::isNumber(v) ? std::max(lo, static_cast<int>(ev::toDouble(v))) : def;
        };
        auto rf = [&](const char* k, float def) {
            Value v = oP.get(k);
            return ev::isNumber(v) ? static_cast<float>(ev::toDouble(v)) : def;
        };
        ps->cfg.steps = ri("steps", 1, 1);
        ps->cfg.substeps = ri("substeps", 2, 1);
        ps->cfg.xpbdIters = ri("xpbdIters", 4, 0);
        ps->cfg.checkpointStride = ri("checkpointStride", 0, 0);
        ps->cfg.dt = std::max(1e-5f, rf("dt", 0.02f));
        ps->cfg.damping = std::max(0.0f, rf("damping", 0.05f));
        ps->cfg.contactBeta = std::max(1.0f, rf("contactBeta", 40.0f));
        ps->cfg.friction = std::clamp(rf("friction", 0.2f), 0.0f, 1.0f);
        Value omV = oP.get("omega");
        if (ev::isNumber(omV)) ps->cfg.omega = std::clamp(static_cast<float>(ev::toDouble(omV)), 0.05f, 1.0f);
        Value gyV = oP.get("groundY");
        if (ev::isNumber(gyV)) { ps->cfg.hasGround = true; ps->cfg.groundY = static_cast<float>(ev::toDouble(gyV)); }
        Value grV = oP.get("gravity");
        if (ev::isObject(grV)) {
            ev::Persistent gP(grV);
            ps->cfg.gx = static_cast<float>(ev::toDouble(ev::getElement(gP.get(), 0)));
            ps->cfg.gy = static_cast<float>(ev::toDouble(ev::getElement(gP.get(), 1)));
            ps->cfg.gz = static_cast<float>(ev::toDouble(ev::getElement(gP.get(), 2)));
        }
    }

    ps->posSlot = st->ensureSlot(args[0], pos0T);
    ps->velSlot = st->ensureSlot(args[1], vel0T);
    ps->invMassSlot = st->ensureSlot(args[2], invMT);
    if (forcesT) ps->forcesSlot = st->ensureSlot(args[3], forcesT);
    if (consT) ps->consSlot = st->ensureSlot(args[4], consT);
    if (obsT) ps->obsSlot = st->ensureSlot(args[5], obsT);

    if (!forcesT) ps->dummyForces = brotensor::Tensor::zeros_on(ps->dev, 1, 3, brotensor::Dtype::FP32);
    if (!consT) ps->dummyCons = brotensor::Tensor::zeros_on(ps->dev, 1, 4, brotensor::Dtype::FP32);
    if (!obsT) ps->dummyObs = brotensor::Tensor::zeros_on(ps->dev, 1, 4, brotensor::Dtype::FP32);

    brotensor::Tensor* actForces = forcesT ? forcesT : &ps->dummyForces;
    brotensor::Tensor* actCons = consT ? consT : &ps->dummyCons;
    brotensor::Tensor* actObs = obsT ? obsT : &ps->dummyObs;

    const int totalSub = ps->cfg.steps * ps->cfg.substeps;
    const int stride = (ps->cfg.checkpointStride > 0)
                           ? ps->cfg.checkpointStride
                           : std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(totalSub)))));

    brotensor::Tensor xCur = pos0T->clone();
    brotensor::Tensor vCur = vel0T->clone();
    for (int s = 0; s < totalSub; ++s) {
        if ((s % stride) == 0) {
            ps->checkpoints.push_back({s, xCur.clone(), vCur.clone()});
        }
        if (!runOneSubstepForward(*ks, *ps, xCur, vCur, invMT, actForces, actCons, actObs, nullptr, &kerr)) {
            return ev::throwError("DiffTape.physicsRollout: forward failed: " + kerr);
        }
    }

    brotensor::Tensor* outPosPtr = nullptr;
    brotensor::Tensor* outVelPtr = nullptr;
    Value outPosJs = st->allocArenaOutput(ps->dev, ps->N, 3, brotensor::Dtype::FP32, outPosPtr);
    Value outVelJs = st->allocArenaOutput(ps->dev, ps->N, 3, brotensor::Dtype::FP32, outVelPtr);
    *outPosPtr = std::move(xCur);
    *outVelPtr = std::move(vCur);

    const bool req = st->slots[ps->posSlot].requiresGrad || st->slots[ps->velSlot].requiresGrad ||
                     (ps->forcesSlot >= 0 && st->slots[ps->forcesSlot].requiresGrad) ||
                     (ps->consSlot >= 0 && st->slots[ps->consSlot].requiresGrad) ||
                     (ps->obsSlot >= 0 && st->slots[ps->obsSlot].requiresGrad);
    ps->outPosSlot = st->ensureSlot(outPosJs, outPosPtr, req);
    ps->outVelSlot = st->ensureSlot(outVelJs, outVelPtr, req);

    if (req && st->recording) {
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = ps->outPosSlot;
        op.customBackward = [ps, ks, totalSub](DiffTapeState& tape, const TapeOp&, std::string* err) -> bool {
            const bool hasP = tape.slots[ps->outPosSlot].hasGrad;
            const bool hasV = tape.slots[ps->outVelSlot].hasGrad;
            if (!hasP && !hasV) return true;

            brotensor::Tensor* invM = tape.slots[ps->invMassSlot].value;
            brotensor::Tensor* forces = (ps->forcesSlot >= 0) ? tape.slots[ps->forcesSlot].value : &ps->dummyForces;
            brotensor::Tensor* cons = (ps->consSlot >= 0) ? tape.slots[ps->consSlot].value : &ps->dummyCons;
            brotensor::Tensor* obs = (ps->obsSlot >= 0) ? tape.slots[ps->obsSlot].value : &ps->dummyObs;

            brotensor::Tensor dxCur = hasP ? tape.slots[ps->outPosSlot].grad.clone()
                                           : brotensor::Tensor::zeros_on(ps->dev, ps->N, 3, brotensor::Dtype::FP32);
            brotensor::Tensor dvCur = hasV ? tape.slots[ps->outVelSlot].grad.clone()
                                           : brotensor::Tensor::zeros_on(ps->dev, ps->N, 3, brotensor::Dtype::FP32);
            brotensor::Tensor dForces = brotensor::Tensor::zeros_on(ps->dev, forces->rows, forces->cols, brotensor::Dtype::FP32);
            brotensor::Tensor dCons = brotensor::Tensor::zeros_on(ps->dev, cons->rows, cons->cols, brotensor::Dtype::FP32);
            brotensor::Tensor dObs = brotensor::Tensor::zeros_on(ps->dev, obs->rows, obs->cols, brotensor::Dtype::FP32);

            // Reverse across O(sqrt(T)) GPU checkpoints: replay each segment forward then backward!
            const int numCk = static_cast<int>(ps->checkpoints.size());
            for (int cIdx = numCk - 1; cIdx >= 0; --cIdx) {
                const int segStart = ps->checkpoints[static_cast<size_t>(cIdx)].substepIdx;
                const int segEnd = (cIdx + 1 < numCk) ? ps->checkpoints[static_cast<size_t>(cIdx + 1)].substepIdx : totalSub;
                const int segLen = segEnd - segStart;

                brotensor::Tensor xR = ps->checkpoints[static_cast<size_t>(cIdx)].x.clone();
                brotensor::Tensor vR = ps->checkpoints[static_cast<size_t>(cIdx)].v.clone();
                std::vector<SubstepIntermediates> segRecs(static_cast<size_t>(segLen));
                for (int k = 0; k < segLen; ++k) {
                    if (!runOneSubstepForward(*ks, *ps, xR, vR, invM, forces, cons, obs, &segRecs[static_cast<size_t>(k)], err)) {
                        return false;
                    }
                }
                for (int k = segLen - 1; k >= 0; --k) {
                    if (!runOneSubstepBackward(*ks, *ps, segRecs[static_cast<size_t>(k)], invM, cons, obs,
                                               dxCur, dvCur, dForces, dCons, dObs, err)) {
                        return false;
                    }
                }
            }

            if (tape.slots[ps->posSlot].requiresGrad) tape.accumulateGrad(ps->posSlot, dxCur);
            if (tape.slots[ps->velSlot].requiresGrad) tape.accumulateGrad(ps->velSlot, dvCur);
            if (ps->forcesSlot >= 0 && tape.slots[ps->forcesSlot].requiresGrad) tape.accumulateGrad(ps->forcesSlot, dForces);
            if (ps->consSlot >= 0 && tape.slots[ps->consSlot].requiresGrad) tape.accumulateGrad(ps->consSlot, dCons);
            if (ps->obsSlot >= 0 && tape.slots[ps->obsSlot].requiresGrad) tape.accumulateGrad(ps->obsSlot, dObs);
            return true;
        };
        st->ops.push_back(std::move(op));
    }

    ev::ObjectBuilder out;
    out.set("pos", outPosJs);
    out.set("vel", outVelJs);
    out.set("checkpoints", ev::fromDouble(static_cast<double>(ps->checkpoints.size())));
    return out.get();
}

}  // namespace

void registerDiffTapePhysicsMethods(ev::ObjectBuilder& b) {
    b.def("physicsRollout", 3, js_tapePhysicsRollout);
}

}  // namespace bro::bronze_host::diff_tape_detail
