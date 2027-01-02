// Advanced differentiable compute primitives for DiffTape:
//   - customVjp(inputs, fwdFn, bwdFn)
//   - checkpoint(inputs, fn)
//   - fixedPoint(init, stepFn, opts)          (Implicit Function Theorem AD)
//   - trace(inputs, ops) + lastTraceVerification()  (Verified fused TraceDAG AD)
//   - hvp(params, lossFn, tangents, opts)     (2nd-order Hessian-vector products)
//   - vmap(fn, batchedInputs)                 (auto-batched tape execution)
//   - setLossScale / unscaleGrads / gradNorm / clipGradNorm (AMP & grad utils)
//   - captureStep(stepFn)                     (Vulkan/CUDA GPU graph capture)

#include "bronze_host/host_diff_tape_internal.h"
#include "embed/embed_object_builder.h"

#include <brotensor/jit/trace.h>

#include <cmath>
#include <memory>
#include <sstream>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct RecordingGuard {
    DiffTapeState& st;
    bool prev;
    explicit RecordingGuard(DiffTapeState& s, bool next) : st(s), prev(s.recording) { st.recording = next; }
    ~RecordingGuard() { st.recording = prev; }
};

std::vector<ev::Persistent> readValueArray(Value arrVal, const char* fnName, bool& ok) {
    ok = false;
    std::vector<ev::Persistent> out;
    if (!ev::isObject(arrVal)) {
        ev::throwTypeError(std::string(fnName) + ": expected an array");
        return out;
    }
    ev::Persistent arr(arrVal);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) {
        ev::throwTypeError(std::string(fnName) + ": expected an array");
        return out;
    }
    const uint32_t n = static_cast<uint32_t>(ev::toDouble(lenV));
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) out.emplace_back(ev::getElement(arr.get(), i));
    ok = true;
    return out;
}

std::vector<Value> snapshotPersistents(const std::vector<ev::Persistent>& ps) {
    std::vector<Value> vals;
    vals.reserve(ps.size());
    for (const auto& p : ps) vals.push_back(p.get());
    return vals;
}

// ---- customVjp(inputs, fwdFn, bwdFn) ---------------------------------------
Value js_tapeCustomVjp(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.customVjp");
    if (args.size() < 3 || !ev::isFunction(args[1]) || !ev::isFunction(args[2])) {
        return ev::throwTypeError("DiffTape.customVjp: expects (inputsArray, fwdFn, bwdFn)");
    }
    ev::Persistent fwdFn(args[1]);
    ev::Persistent bwdFn(args[2]);
    bool ok = false;
    std::vector<ev::Persistent> inVals = readValueArray(args[0], "DiffTape.customVjp", ok);
    if (!ok) return ev::undefined();

    std::vector<int> inSlots;
    inSlots.reserve(inVals.size());
    bool anyReq = false;
    for (const auto& pv : inVals) {
        Value v = pv.get();
        brotensor::Tensor* t = requireTapeTensor(v, "DiffTape.customVjp");
        int sl = st->ensureSlot(v, t);
        if (st->slots[sl].requiresGrad) anyReq = true;
        inSlots.push_back(sl);
    }

    ev::CallResult fwdRes;
    {
        RecordingGuard guard(*st, false);
        std::vector<Value> callArgs = snapshotPersistents(inVals);
        fwdRes = ev::call(fwdFn.get(), ev::undefined(), std::span<const Value>(callArgs));
    }
    if (fwdRes.thrown) return ev::throwValue(fwdRes.value);

    ev::Persistent outVal(fwdRes.value);
    Value savedVal = ev::undefined();
    brotensor::Tensor* outPtr = brotensor::api::getTensorFromHandle(outVal.get());
    if (!outPtr && ev::isObject(outVal.get())) {
        ev::Persistent obj(outVal.get());
        outVal.set(ev::getProperty(obj.get(), "out"));
        savedVal = ev::getProperty(obj.get(), "saved");
        outPtr = requireTapeTensor(outVal.get(), "DiffTape.customVjp");
    } else if (!outPtr) {
        return ev::throwTypeError("DiffTape.customVjp: fwdFn must return a GpuTensor or { out, saved }");
    }

    const int outSlot = st->ensureSlot(outVal.get(), outPtr, anyReq);
    if (st->recording && anyReq) {
        auto bwdHold = std::make_shared<ev::Persistent>(bwdFn.get());
        auto savedHold = std::make_shared<ev::Persistent>(savedVal);
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = outSlot;
        op.customBackward = [inSlots, bwdHold, savedHold](DiffTapeState& s, const TapeOp& o, std::string* err) -> bool {
            if (!s.slots[o.outSlot].hasGrad) return true;
            ev::Persistent dOutJs(brotensor::api::createGpuTensorValue(s.slots[o.outSlot].grad.clone()));
            Value argv[2] = {dOutJs.get(), savedHold->get()};
            ev::CallResult r = ev::call(bwdHold->get(), ev::undefined(), std::span<const Value>(argv, 2));
            if (r.thrown) {
                if (err) *err = "customVjp bwdFn threw";
                return false;
            }
            if (brotensor::Tensor* single = brotensor::api::getTensorFromHandle(r.value)) {
                if (!inSlots.empty()) s.accumulateGrad(inSlots[0], *single);
                return true;
            }
            if (ev::isObject(r.value)) {
                ev::Persistent arr(r.value);
                const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(arr.get(), "length")));
                for (uint32_t i = 0; i < n && i < inSlots.size(); ++i) {
                    Value gi = ev::getElement(arr.get(), i);
                    if (ev::isNull(gi) || ev::isUndefined(gi)) continue;
                    if (brotensor::Tensor* gt = brotensor::api::getTensorFromHandle(gi)) {
                        s.accumulateGrad(inSlots[i], *gt);
                    }
                }
            }
            return true;
        };
        st->ops.push_back(std::move(op));
    }
    return outVal.get();
}

// ---- checkpoint(inputs, fn) ------------------------------------------------
Value js_tapeCheckpoint(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.checkpoint");
    if (args.size() < 2 || !ev::isFunction(args[1])) {
        return ev::throwTypeError("DiffTape.checkpoint: expects (inputsArray, fn)");
    }
    ev::Persistent fnP(args[1]);
    bool ok = false;
    std::vector<ev::Persistent> inVals = readValueArray(args[0], "DiffTape.checkpoint", ok);
    if (!ok) return ev::undefined();

    std::vector<int> inSlots;
    std::vector<brotensor::Tensor> savedInputClones;
    inSlots.reserve(inVals.size());
    savedInputClones.reserve(inVals.size());
    bool anyReq = false;
    for (const auto& pv : inVals) {
        Value v = pv.get();
        brotensor::Tensor* t = requireTapeTensor(v, "DiffTape.checkpoint");
        int sl = st->ensureSlot(v, t);
        if (st->slots[sl].requiresGrad) anyReq = true;
        inSlots.push_back(sl);
        savedInputClones.push_back(t->clone());
    }
    // Even if inputs don't requireGrad, params/knobs used inside fn might.
    const bool trackOutput = anyReq || !st->params.empty() || !st->knobGroups.empty();

    const size_t savedArena = st->arenaCursor;
    ev::CallResult fwdRes;
    {
        RecordingGuard guard(*st, false);
        std::vector<Value> callArgs = snapshotPersistents(inVals);
        fwdRes = ev::call(fnP.get(), ev::undefined(), std::span<const Value>(callArgs));
    }
    if (fwdRes.thrown) return ev::throwValue(fwdRes.value);
    brotensor::Tensor* rawOut = requireTapeTensor(fwdRes.value, "DiffTape.checkpoint");
    // Clone final output into a clean arena slot and reclaim all intermediate arena slots!
    brotensor::Tensor outCopy = rawOut->clone();
    st->arenaCursor = savedArena;
    brotensor::Tensor* outPtr = nullptr;
    Value outVal = st->allocArenaOutput(outCopy.device, outCopy.rows, outCopy.cols, outCopy.dtype, outPtr);
    *outPtr = std::move(outCopy);
    const int outSlot = st->ensureSlot(outVal, outPtr, trackOutput);

    if (st->recording && trackOutput) {
        struct CkptState {
            ev::Persistent fn;
            std::vector<int> inSlots;
            std::vector<brotensor::Tensor> savedInputs;
        };
        auto ck = std::make_shared<CkptState>(CkptState{ev::Persistent(fnP.get()), std::move(inSlots), std::move(savedInputClones)});
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = outSlot;
        op.customBackward = [ck](DiffTapeState& s, const TapeOp& o, std::string* err) -> bool {
            if (!s.slots[o.outSlot].hasGrad) return true;
            const brotensor::Tensor dOut = s.slots[o.outSlot].grad.clone();
            const size_t baseOp = s.ops.size();
            const size_t savedCur = s.arenaCursor;
            s.arenaCursor = s.arena.size(); // fresh arena slots so replay never aliases outer forward slots

            std::vector<ev::Persistent> replayHold;
            std::vector<int> replayInSlots;
            replayHold.reserve(ck->savedInputs.size());
            replayInSlots.reserve(ck->savedInputs.size());
            for (size_t i = 0; i < ck->savedInputs.size(); ++i) {
                Value rv = brotensor::api::createGpuTensorValue(ck->savedInputs[i].clone());
                replayHold.emplace_back(rv);
                Value held = replayHold.back().get();
                brotensor::Tensor* rt = brotensor::api::getTensorFromHandle(held);
                replayInSlots.push_back(s.ensureSlot(held, rt, s.slots[ck->inSlots[i]].requiresGrad));
            }
            std::vector<Value> replayArgs = snapshotPersistents(replayHold);

            ev::CallResult rr;
            {
                RecordingGuard guard(s, true);
                rr = ev::call(ck->fn.get(), ev::undefined(), std::span<const Value>(replayArgs));
            }
            if (rr.thrown) {
                s.ops.resize(baseOp);
                s.arenaCursor = savedCur;
                if (err) *err = "checkpoint replay threw";
                return false;
            }
            brotensor::Tensor* rOutPtr = brotensor::api::getTensorFromHandle(rr.value);
            if (!rOutPtr) {
                s.ops.resize(baseOp);
                s.arenaCursor = savedCur;
                if (err) *err = "checkpoint replay did not return a GpuTensor";
                return false;
            }
            const int rOutSlot = s.ensureSlot(rr.value, rOutPtr, true);
            s.slots[rOutSlot].grad = dOut.clone();
            s.slots[rOutSlot].hasGrad = true;

            const int lastOp = static_cast<int>(s.ops.size()) - 1;
            const bool okBwd = (lastOp >= static_cast<int>(baseOp))
                                   ? s.runBackwardRange(lastOp, static_cast<int>(baseOp), err)
                                   : true;
            for (size_t i = 0; i < replayInSlots.size(); ++i) {
                if (s.slots[replayInSlots[i]].hasGrad) {
                    s.accumulateGrad(ck->inSlots[i], s.slots[replayInSlots[i]].grad);
                }
            }
            s.ops.resize(baseOp);
            s.arenaCursor = savedCur;
            return okBwd;
        };
        st->ops.push_back(std::move(op));
    }
    return outVal;
}

// ---- fixedPoint(init, stepFn, opts?) — Implicit Function Theorem AD --------
Value js_tapeFixedPoint(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.fixedPoint");
    if (args.size() < 2 || !ev::isFunction(args[1])) {
        return ev::throwTypeError("DiffTape.fixedPoint: expects (initTensor, stepFn, opts?)");
    }
    brotensor::Tensor* initT = requireTapeTensor(args[0], "DiffTape.fixedPoint");
    const ev::Options opts(args.size() >= 3 ? args[2] : ev::undefined(), "DiffTape.fixedPoint",
                           {"maxIters", "tol", "bwdMaxIters", "bwdTol"});
    const int maxIters = std::max(1, readOptInt(opts, "maxIters", 50));
    const double tol = readOptDouble(opts, "tol", 1e-5);
    const int bwdMaxIters = std::max(1, readOptInt(opts, "bwdMaxIters", 40));
    const double bwdTol = readOptDouble(opts, "bwdTol", 1e-5);

    ev::Persistent stepFn(args[1]);
    const size_t savedArena = st->arenaCursor;
    brotensor::Tensor cur = initT->clone();
    {
        RecordingGuard guard(*st, false);
        for (int it = 0; it < maxIters; ++it) {
            ev::Persistent curJs(brotensor::api::createGpuTensorValue(cur.clone()));
            Value a = curJs.get();
            ev::CallResult r = ev::call(stepFn.get(), ev::undefined(), std::span<const Value>(&a, 1));
            if (r.thrown) return ev::throwValue(r.value);
            brotensor::Tensor* nextT = requireTapeTensor(r.value, "DiffTape.fixedPoint");
            const std::vector<float> hCur = cur.to_host_vector();
            const std::vector<float> hNext = nextT->to_host_vector();
            double maxDiff = 0.0;
            for (size_t k = 0; k < hCur.size() && k < hNext.size(); ++k) {
                maxDiff = std::max(maxDiff, static_cast<double>(std::fabs(hNext[k] - hCur[k])));
            }
            cur = nextT->clone();
            if (maxDiff < tol) break;
        }
    }
    st->arenaCursor = savedArena;
    brotensor::Tensor* outPtr = nullptr;
    Value outVal = st->allocArenaOutput(cur.device, cur.rows, cur.cols, cur.dtype, outPtr);
    *outPtr = cur.clone();
    const int outSlot = st->ensureSlot(outVal, outPtr, true);

    if (st->recording) {
        struct FpState {
            ev::Persistent fn;
            brotensor::Tensor xStar;
            int bwdMaxIters;
            double bwdTol;
        };
        auto fp = std::make_shared<FpState>(FpState{ev::Persistent(stepFn.get()), cur.clone(), bwdMaxIters, bwdTol});
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = outSlot;
        op.customBackward = [fp](DiffTapeState& s, const TapeOp& o, std::string* err) -> bool {
            if (!s.slots[o.outSlot].hasGrad) return true;
            const brotensor::Tensor dXStar = s.slots[o.outSlot].grad.clone();
            const size_t baseOp = s.ops.size();
            const size_t baseSlotCount = s.slots.size();
            const size_t baseArena = s.arenaCursor;
            s.arenaCursor = s.arena.size(); // fresh arena slots so replay never aliases outer forward slots

            ev::Persistent xStarJs(brotensor::api::createGpuTensorValue(fp->xStar.clone()));
            brotensor::Tensor* xStarPtr = brotensor::api::getTensorFromHandle(xStarJs.get());
            const int xSlot = s.ensureSlot(xStarJs.get(), xStarPtr, true);

            Value a = xStarJs.get();
            ev::CallResult rr;
            {
                RecordingGuard guard(s, true);
                rr = ev::call(fp->fn.get(), ev::undefined(), std::span<const Value>(&a, 1));
            }
            if (rr.thrown) {
                s.ops.resize(baseOp);
                s.arenaCursor = baseArena;
                if (err) *err = "fixedPoint backward evaluation threw";
                return false;
            }
            brotensor::Tensor* yPtr = brotensor::api::getTensorFromHandle(rr.value);
            if (!yPtr) {
                s.ops.resize(baseOp);
                s.arenaCursor = baseArena;
                if (err) *err = "fixedPoint stepFn must return a GpuTensor";
                return false;
            }
            const int ySlot = s.ensureSlot(rr.value, yPtr, true);
            const int lastOp = static_cast<int>(s.ops.size()) - 1;

            // Snapshot outer slot grads & pendingKnobGrads so fixed-point iterations solving v* don't double-count!
            std::vector<bool> savedHasGrad(baseSlotCount);
            std::vector<brotensor::Tensor> savedGrads(baseSlotCount);
            for (size_t si = 0; si < baseSlotCount; ++si) {
                savedHasGrad[si] = s.slots[si].hasGrad;
                if (s.slots[si].hasGrad) savedGrads[si] = s.slots[si].grad.clone();
            }
            const size_t savedPendingKnobs = s.pendingKnobGrads.size();

            // Solve linear adjoint fixed point: v_{k+1} = dXStar + (df/dx)^T v_k
            brotensor::Tensor v = dXStar.clone();
            for (int it = 0; it < fp->bwdMaxIters; ++it) {
                for (size_t si = baseSlotCount; si < s.slots.size(); ++si) s.slots[si].hasGrad = false;
                s.slots[ySlot].grad = v.clone();
                s.slots[ySlot].hasGrad = true;
                if (lastOp >= static_cast<int>(baseOp)) {
                    if (!s.runBackwardRange(lastOp, static_cast<int>(baseOp), err)) {
                        s.ops.resize(baseOp);
                        s.arenaCursor = baseArena;
                        return false;
                    }
                }
                brotensor::Tensor vNext = dXStar.clone();
                if (s.slots[xSlot].hasGrad) brotensor::add_inplace(vNext, s.slots[xSlot].grad);

                const std::vector<float> hv = v.to_host_vector();
                const std::vector<float> hn = vNext.to_host_vector();
                double maxDiff = 0.0;
                for (size_t k = 0; k < hv.size() && k < hn.size(); ++k) {
                    maxDiff = std::max(maxDiff, static_cast<double>(std::fabs(hn[k] - hv[k])));
                }
                v = std::move(vNext);
                if (maxDiff < fp->bwdTol) break;
            }

            // Restore outer grads & pendingKnobGrads cleanly, then run ONE final VJP pass seeded with v*
            // so external params/knobs accumulate exactly (df/dtheta)^T v*!
            for (size_t si = 0; si < baseSlotCount; ++si) {
                s.slots[si].hasGrad = savedHasGrad[si];
                if (savedHasGrad[si]) s.slots[si].grad = std::move(savedGrads[si]);
            }
            s.pendingKnobGrads.resize(savedPendingKnobs);
            for (size_t si = baseSlotCount; si < s.slots.size(); ++si) s.slots[si].hasGrad = false;
            s.slots[ySlot].grad = v.clone();
            s.slots[ySlot].hasGrad = true;
            const bool okFinal = (lastOp >= static_cast<int>(baseOp))
                                     ? s.runBackwardRange(lastOp, static_cast<int>(baseOp), err)
                                     : true;
            s.ops.resize(baseOp);
            s.arenaCursor = baseArena;
            return okFinal;
        };
        st->ops.push_back(std::move(op));
    }
    return outVal;
}

// ---- trace(inputs, opsArray) — Verified fused TraceDAG forward + backward --
struct TraceStepDesc {
    std::string op;
    int a = -1;
    int b = -1;
    int c = -1;
    float s0 = 0.0f;
    float s1 = 0.0f;
};

Value js_tapeTrace(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.trace");
    if (args.size() < 2) return ev::throwTypeError("DiffTape.trace: expects (inputsArray, opsArray)");
    bool okIn = false, okOps = false;
    ev::Persistent opsArg(args[1]);
    std::vector<ev::Persistent> inVals = readValueArray(args[0], "DiffTape.trace", okIn);
    if (!okIn || inVals.empty()) return ev::throwRangeError("DiffTape.trace: inputsArray must be non-empty");
    std::vector<ev::Persistent> opVals = readValueArray(opsArg.get(), "DiffTape.trace", okOps);
    if (!okOps || opVals.empty()) return ev::throwRangeError("DiffTape.trace: opsArray must be non-empty");

    std::vector<int> inSlots;
    std::vector<brotensor::Tensor> exampleInputs;
    bool anyReq = false;
    std::ostringstream keySs;
    for (const auto& pv : inVals) {
        Value iv = pv.get();
        brotensor::Tensor* t = requireTapeTensor(iv, "DiffTape.trace");
        int sl = st->ensureSlot(iv, t);
        if (st->slots[sl].requiresGrad) anyReq = true;
        inSlots.push_back(sl);
        exampleInputs.push_back(*t);
        keySs << t->rows << "x" << t->cols << "@" << static_cast<int>(t->device.type) << ",";
    }

    std::vector<TraceStepDesc> steps;
    steps.reserve(opVals.size());
    keySs << "|";
    for (const auto& pov : opVals) {
        bool okS = false;
        std::vector<ev::Persistent> elems = readValueArray(pov.get(), "DiffTape.trace(op)", okS);
        if (!okS || elems.size() < 2 || !ev::isString(elems[0].get())) {
            return ev::throwTypeError("DiffTape.trace: each op must be [opName, ...args]");
        }
        TraceStepDesc d;
        d.op = ev::toUtf8(elems[0].get());
        if (d.op == "addScalar" || d.op == "mulScalar" || d.op == "subScalar") {
            d.a = static_cast<int>(ev::toDouble(elems[1].get()));
            d.s0 = elems.size() >= 3 ? static_cast<float>(ev::toDouble(elems[2].get())) : 0.0f;
            keySs << d.op << "(" << d.a << "," << d.s0 << ");";
        } else if (d.op == "clamp") {
            d.a = static_cast<int>(ev::toDouble(elems[1].get()));
            d.s0 = elems.size() >= 3 ? static_cast<float>(ev::toDouble(elems[2].get())) : -1.0f;
            d.s1 = elems.size() >= 4 ? static_cast<float>(ev::toDouble(elems[3].get())) : 1.0f;
            keySs << d.op << "(" << d.a << "," << d.s0 << "," << d.s1 << ");";
        } else {
            d.a = static_cast<int>(ev::toDouble(elems[1].get()));
            if (elems.size() >= 3) d.b = static_cast<int>(ev::toDouble(elems[2].get()));
            if (elems.size() >= 4) d.c = static_cast<int>(ev::toDouble(elems[3].get()));
            keySs << d.op << "(" << d.a << "," << d.b << "," << d.c << ");";
        }
        steps.push_back(std::move(d));
    }

    try {
        const std::string key = keySs.str();
        std::shared_ptr<brotensor::VerifiedBackwardTrace> trace;
        if (auto it = st->traceCache.find(key); it != st->traceCache.end()) {
            trace = it->second;
        } else {
            auto compiled = std::make_shared<brotensor::VerifiedBackwardTrace>(
                brotensor::trace_and_verify_backward(
                    exampleInputs,
                    [&steps](const std::vector<brotensor::Tensor>& ins) -> brotensor::Tensor {
                        using namespace brotensor::jit;
                        std::vector<brotensor::Tensor> temps;
                        temps.reserve(steps.size());
                        auto at = [&](int idx) -> const brotensor::Tensor& {
                            if (idx < 0) throw std::out_of_range("DiffTape.trace: negative node index");
                            const size_t u = static_cast<size_t>(idx);
                            if (u < ins.size()) return ins[u];
                            const size_t tu = u - ins.size();
                            if (tu < temps.size()) return temps[tu];
                            throw std::out_of_range("DiffTape.trace: node index out of range");
                        };
                        for (const auto& sd : steps) {
                            if (sd.op == "add") temps.push_back(at(sd.a) + at(sd.b));
                            else if (sd.op == "sub") temps.push_back(at(sd.a) - at(sd.b));
                            else if (sd.op == "mul") temps.push_back(at(sd.a) * at(sd.b));
                            else if (sd.op == "div") temps.push_back(at(sd.a) / at(sd.b));
                            else if (sd.op == "addScalar") temps.push_back(at(sd.a) + sd.s0);
                            else if (sd.op == "subScalar") temps.push_back(at(sd.a) - sd.s0);
                            else if (sd.op == "mulScalar") temps.push_back(at(sd.a) * sd.s0);
                            else if (sd.op == "neg") temps.push_back(neg(at(sd.a)));
                            else if (sd.op == "abs") temps.push_back(abs(at(sd.a)));
                            else if (sd.op == "exp") temps.push_back(exp(at(sd.a)));
                            else if (sd.op == "log") temps.push_back(log(at(sd.a)));
                            else if (sd.op == "sqrt") temps.push_back(sqrt(at(sd.a)));
                            else if (sd.op == "rsqrt") temps.push_back(rsqrt(at(sd.a)));
                            else if (sd.op == "relu") temps.push_back(relu(at(sd.a)));
                            else if (sd.op == "silu") temps.push_back(silu(at(sd.a)));
                            else if (sd.op == "gelu") temps.push_back(gelu(at(sd.a)));
                            else if (sd.op == "tanh") temps.push_back(tanh(at(sd.a)));
                            else if (sd.op == "sigmoid") temps.push_back(sigmoid(at(sd.a)));
                            else if (sd.op == "clamp") temps.push_back(clamp(at(sd.a), sd.s0, sd.s1));
                            else if (sd.op == "where") temps.push_back(where(at(sd.a), at(sd.b), at(sd.c)));
                            else throw std::invalid_argument("DiffTape.trace: unsupported op '" + sd.op + "'");
                        }
                        return std::move(temps.back());
                    }));
            st->traceCache.emplace(key, compiled);
            trace = compiled;
        }
        st->lastTraceReport = trace->verification;
        st->hasLastTraceReport = true;

        brotensor::Tensor fwdOut = trace->execute_forward(exampleInputs);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(fwdOut.device, fwdOut.rows, fwdOut.cols, fwdOut.dtype, outPtr);
        *outPtr = std::move(fwdOut);
        const int outSlot = st->ensureSlot(outVal, outPtr, anyReq);
        if (st->recording && anyReq) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.customBackward = [trace, inSlots](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                std::vector<brotensor::Tensor> primals;
                primals.reserve(inSlots.size());
                for (int sl : inSlots) primals.push_back(*s.slots[sl].value);
                std::vector<brotensor::Tensor> grads = trace->execute(primals, s.slots[o.outSlot].grad);
                for (size_t i = 0; i < inSlots.size() && i < grads.size(); ++i) {
                    s.accumulateGrad(inSlots[i], grads[i]);
                }
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.trace: ") + ex.what());
    }
}

Value js_tapeLastTraceVerification(Value self, std::span<const Value>) {
    DiffTapeState* st = tapeOf(self, "DiffTape.lastTraceVerification");
    if (!st->hasLastTraceReport) return ev::null();
    const auto& r = st->lastTraceReport;
    ev::ObjectBuilder out;
    out.set("mirEquivProven", r.mirEquivProven);
    out.set("spirvPtxEquivProven", r.spirvPtxEquivProven);
    out.set("nanSafeProven", r.nanSafeProven);
    out.set("allProven", r.all_proven());
    out.set("forwardNodeCount", static_cast<double>(r.forwardNodeCount));
    out.set("rawBackwardNodeCount", static_cast<double>(r.rawBackwardNodeCount));
    out.set("loweredBackwardNodeCount", static_cast<double>(r.loweredBackwardNodeCount));
    out.set("spirvWordCount", static_cast<double>(r.spirvWordCount));
    out.set("ptxByteCount", static_cast<double>(r.ptxByteCount));
    out.set("diagnostic", r.diagnostic);
    return out.get();
}

// ---- hvp(params, lossFn, tangents, opts?) — 2nd-order Hessian-vector product
Value js_tapeHvp(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.hvp");
    if (args.size() < 3 || !ev::isFunction(args[1])) {
        return ev::throwTypeError("DiffTape.hvp: expects (paramsArray, lossFn, tangentsArray, opts?)");
    }
    ev::Persistent selfP(self);
    ev::Persistent lossFn(args[1]);
    ev::Persistent tangentsArg(args[2]);
    ev::Persistent optsArg(args.size() >= 4 ? args[3] : ev::undefined());
    bool okP = false, okV = false;
    std::vector<ev::Persistent> pVals = readValueArray(args[0], "DiffTape.hvp", okP);
    std::vector<ev::Persistent> vVals = readValueArray(tangentsArg.get(), "DiffTape.hvp", okV);
    if (!okP || !okV || pVals.size() != vVals.size() || pVals.empty()) {
        return ev::throwRangeError("DiffTape.hvp: paramsArray and tangentsArray must be equal non-empty arrays");
    }
    const ev::Options opts(optsArg.get(), "DiffTape.hvp", {"eps"});
    const float eps = static_cast<float>(readOptDouble(opts, "eps", 1e-3));

    std::vector<brotensor::Tensor*> pPtrs;
    std::vector<brotensor::Tensor> origParams;
    std::vector<brotensor::Tensor> tangents;
    for (size_t i = 0; i < pVals.size(); ++i) {
        brotensor::Tensor* p = requireTapeTensor(pVals[i].get(), "DiffTape.hvp");
        brotensor::Tensor* v = requireTapeTensor(vVals[i].get(), "DiffTape.hvp");
        pPtrs.push_back(p);
        origParams.push_back(p->clone());
        tangents.push_back(v->clone());
    }

    auto evalGradAt = [&](float sign, std::vector<brotensor::Tensor>& outGrads) -> bool {
        for (size_t i = 0; i < pPtrs.size(); ++i) {
            *pPtrs[i] = origParams[i].clone();
            brotensor::axpby_inplace(*pPtrs[i], tangents[i], 1.0f, sign * eps);
        }
        st->resetForward();
        Value selfVal = selfP.get();
        ev::CallResult r = ev::call(lossFn.get(), ev::undefined(), std::span<const Value>(&selfVal, 1));
        if (r.thrown) { ev::throwValue(r.value); return false; }
        st->zeroGrads();
        for (auto& sl : st->slots) sl.hasGrad = false;
        std::string err;
        if (!st->ops.empty() && !st->runBackwardRange(static_cast<int>(st->ops.size()) - 1, 0, &err)) {
            ev::throwError("DiffTape.hvp: backward failed: " + err);
            return false;
        }
        st->syncParamGradsFromSlots();
        st->flushKnobGrads();
        outGrads.clear();
        outGrads.reserve(pPtrs.size());
        for (size_t i = 0; i < pPtrs.size(); ++i) {
            if (auto pit = st->paramIndexByPtr.find(pPtrs[i]); pit != st->paramIndexByPtr.end() && st->params[pit->second].grad) {
                outGrads.push_back(st->params[pit->second].grad->clone());
            } else if (auto sit = st->slotByPtr.find(pPtrs[i]); sit != st->slotByPtr.end() && st->slots[sit->second].hasGrad) {
                outGrads.push_back(st->slots[sit->second].grad.clone());
            } else {
                outGrads.push_back(brotensor::Tensor::zeros_on(pPtrs[i]->device, pPtrs[i]->rows, pPtrs[i]->cols, pPtrs[i]->dtype));
            }
        }
        return true;
    };

    std::vector<brotensor::Tensor> gPlus, gMinus;
    const bool ok1 = evalGradAt(+1.0f, gPlus);
    const bool ok2 = ok1 && evalGradAt(-1.0f, gMinus);
    for (size_t i = 0; i < pPtrs.size(); ++i) *pPtrs[i] = origParams[i].clone();
    if (!ok2) return ev::undefined();

    ev::Persistent outArr(ev::makeArray(static_cast<uint32_t>(pPtrs.size())));
    const float inv2Eps = 1.0f / (2.0f * eps);
    for (size_t i = 0; i < pPtrs.size(); ++i) {
        brotensor::Tensor hv = gPlus[i].clone();
        brotensor::axpby_inplace(hv, gMinus[i], inv2Eps, -inv2Eps);
        ev::Persistent hvJs(brotensor::api::createGpuTensorValue(std::move(hv)));
        outArr.set(ev::setElement(outArr.get(), static_cast<uint32_t>(i), hvJs.get()));
    }
    return outArr.get();
}

// ---- vmap(fn, batchedInputs) -----------------------------------------------
Value js_tapeVmap(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.vmap");
    if (args.size() < 2 || !ev::isFunction(args[0])) {
        return ev::throwTypeError("DiffTape.vmap: expects (fn, batchedInputsArray)");
    }
    ev::Persistent fnP(args[0]);
    bool ok = false;
    std::vector<ev::Persistent> inVals = readValueArray(args[1], "DiffTape.vmap", ok);
    if (!ok || inVals.empty()) return ev::throwRangeError("DiffTape.vmap: batchedInputsArray must be non-empty");

    std::vector<int> inSlots;
    std::vector<brotensor::Tensor*> inPtrs;
    int batchSize = -1;
    for (const auto& pv : inVals) {
        Value iv = pv.get();
        brotensor::Tensor* t = requireTapeTensor(iv, "DiffTape.vmap");
        if (batchSize < 0) batchSize = t->rows;
        else if (t->rows != batchSize) return ev::throwRangeError("DiffTape.vmap: all batched inputs must share rows (batchSize)");
        inSlots.push_back(st->ensureSlot(iv, t));
        inPtrs.push_back(t);
    }

    std::vector<ev::Persistent> outRowHold;
    std::vector<const brotensor::Tensor*> outRowPtrs;
    std::vector<int> outRowSlots;
    bool anyOutReq = false;

    for (int r = 0; r < batchSize; ++r) {
        std::vector<ev::Persistent> sliceHold;
        for (size_t i = 0; i < inPtrs.size(); ++i) {
            brotensor::Tensor* t = inPtrs[i];
            brotensor::Tensor* sPtr = nullptr;
            Value sv = st->allocArenaOutput(t->device, 1, t->cols, t->dtype, sPtr);
            sliceHold.emplace_back(sv);
            brotensor::copy_d2d(*t, r * t->cols, *sPtr, 0, t->cols);
            const int sSlot = st->ensureSlot(sliceHold.back().get(), sPtr, st->slots[inSlots[i]].requiresGrad);
            if (st->recording && st->slots[inSlots[i]].requiresGrad) {
                const int parentSlot = inSlots[i];
                const int cols = t->cols;
                TapeOp sliceOp;
                sliceOp.kind = OpKind::CustomBackward;
                sliceOp.outSlot = sSlot;
                sliceOp.in0 = parentSlot;
                sliceOp.customBackward = [r, cols](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                    if (!s.slots[o.outSlot].hasGrad) return true;
                    const auto& pT = *s.slots[o.in0].value;
                    auto dParent = brotensor::Tensor::zeros_on(pT.device, pT.rows, pT.cols, pT.dtype);
                    brotensor::copy_d2d(s.slots[o.outSlot].grad, 0, dParent, r * cols, cols);
                    s.accumulateGrad(o.in0, dParent);
                    return true;
                };
                st->ops.push_back(std::move(sliceOp));
            }
        }
        std::vector<Value> sliceArgs = snapshotPersistents(sliceHold);
        ev::CallResult rr = ev::call(fnP.get(), ev::undefined(), std::span<const Value>(sliceArgs));
        if (rr.thrown) return ev::throwValue(rr.value);
        brotensor::Tensor* rOut = requireTapeTensor(rr.value, "DiffTape.vmap");
        int rOutSlot = st->ensureSlot(rr.value, rOut);
        if (st->slots[rOutSlot].requiresGrad) anyOutReq = true;
        outRowHold.emplace_back(rr.value);
        outRowPtrs.push_back(rOut);
        outRowSlots.push_back(rOutSlot);
    }

    int totalRows = 0, outCols = outRowPtrs[0]->cols;
    for (const auto* rp : outRowPtrs) {
        if (rp->cols != outCols) {
            return ev::throwRangeError("DiffTape.vmap: per-row outputs must share cols");
        }
        totalRows += rp->rows;
    }
    brotensor::Tensor* stackedPtr = nullptr;
    Value stackedVal = st->allocArenaOutput(outRowPtrs[0]->device, totalRows, outCols, outRowPtrs[0]->dtype, stackedPtr);
    int off = 0;
    for (const auto* rp : outRowPtrs) {
        const int cnt = rp->size();
        if (cnt > 0) brotensor::copy_d2d(*rp, 0, *stackedPtr, off, cnt);
        off += cnt;
    }
    const int stackedSlot = st->ensureSlot(stackedVal, stackedPtr, anyOutReq);
    if (st->recording && anyOutReq) {
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = stackedSlot;
        op.customBackward = [outRowSlots](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
            if (!s.slots[o.outSlot].hasGrad) return true;
            std::vector<brotensor::Tensor> dParts;
            std::vector<brotensor::Tensor*> dPartPtrs;
            dParts.reserve(outRowSlots.size());
            for (int sl : outRowSlots) {
                const auto& t = *s.slots[sl].value;
                dParts.push_back(brotensor::Tensor::empty_on(t.device, t.rows, t.cols, t.dtype));
            }
            for (auto& dp : dParts) dPartPtrs.push_back(&dp);
            brotensor::split_rows(s.slots[o.outSlot].grad, dPartPtrs);
            for (size_t i = 0; i < outRowSlots.size(); ++i) s.accumulateGrad(outRowSlots[i], dParts[i]);
            return true;
        };
        st->ops.push_back(std::move(op));
    }
    return stackedVal;
}

// ---- AMP Loss Scaling & Global Gradient Norm / Clipping --------------------
Value js_tapeSetLossScale(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.setLossScale");
    if (args.empty() || !ev::isNumber(args[0])) return ev::throwTypeError("DiffTape.setLossScale: expects (scale)");
    const float sc = static_cast<float>(ev::toDouble(args[0]));
    if (!(sc > 0.0f) || !std::isfinite(sc)) return ev::throwRangeError("DiffTape.setLossScale: scale must be finite > 0");
    st->lossScale = sc;
    return self;
}

Value js_tapeUnscaleGrads(Value self, std::span<const Value>) {
    DiffTapeState* st = tapeOf(self, "DiffTape.unscaleGrads");
    const float inv = (st->lossScale > 0.0f) ? (1.0f / st->lossScale) : 1.0f;
    bool allFinite = true;
    for (auto& p : st->params) {
        if (!p.grad) continue;
        if (inv != 1.0f) brotensor::scale_inplace(*p.grad, inv);
        for (float v : p.grad->to_host_vector()) {
            if (!std::isfinite(v)) { allFinite = false; break; }
        }
    }
    for (auto& kg : st->knobGroups) {
        for (float& g : kg.grads) {
            g *= inv;
            if (!std::isfinite(g)) allFinite = false;
        }
    }
    ev::ObjectBuilder out;
    out.set("finite", allFinite);
    out.set("lossScale", static_cast<double>(st->lossScale));
    return out.get();
}

double computeGlobalGradNorm(DiffTapeState& st) {
    double sumSq = 0.0;
    for (auto& p : st.params) {
        if (!p.grad) continue;
        for (float v : p.grad->to_host_vector()) sumSq += static_cast<double>(v) * static_cast<double>(v);
    }
    for (auto& kg : st.knobGroups) {
        for (float g : kg.grads) sumSq += static_cast<double>(g) * static_cast<double>(g);
    }
    return std::sqrt(sumSq);
}

Value js_tapeGradNorm(Value self, std::span<const Value>) {
    DiffTapeState* st = tapeOf(self, "DiffTape.gradNorm");
    return ev::fromDouble(computeGlobalGradNorm(*st));
}

Value js_tapeClipGradNorm(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.clipGradNorm");
    if (args.empty() || !ev::isNumber(args[0])) return ev::throwTypeError("DiffTape.clipGradNorm: expects (maxNorm)");
    const double maxNorm = ev::toDouble(args[0]);
    if (maxNorm <= 0.0 || !std::isfinite(maxNorm)) return ev::throwRangeError("DiffTape.clipGradNorm: maxNorm must be > 0");
    const double norm = computeGlobalGradNorm(*st);
    if (norm > maxNorm && norm > 0.0) {
        const float coeff = static_cast<float>(maxNorm / (norm + 1e-12));
        for (auto& p : st->params) {
            if (p.grad) brotensor::scale_inplace(*p.grad, coeff);
        }
        for (auto& kg : st->knobGroups) {
            for (float& g : kg.grads) g *= coeff;
        }
    }
    return ev::fromDouble(norm);
}

// ---- captureStep(stepFn) — GPU Graph Capture / Replay ----------------------
struct CapturedStepState {
    ev::Persistent stepFn;
    std::unique_ptr<brotensor::CudaGraph> graph;
    brotensor::Device device = brotensor::Device::CPU;
    bool isCaptured = false;
};

ev::HostClass g_capturedStepClass;

Value js_capturedStepLaunch(Value self, std::span<const Value>) {
    auto* cs = static_cast<CapturedStepState*>(g_capturedStepClass.unwrap(self));
    if (!cs) return ev::throwTypeError("CapturedStep.launch: invalid receiver");
    try {
        if (cs->isCaptured && cs->graph && cs->graph->valid()) {
            cs->graph->launch();
            return ev::undefined();
        }
        ev::call(cs->stepFn.get(), ev::undefined(), {});
        return ev::undefined();
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("CapturedStep.launch: ") + ex.what());
    }
}

Value js_capturedStepReset(Value self, std::span<const Value>) {
    auto* cs = static_cast<CapturedStepState*>(g_capturedStepClass.unwrap(self));
    if (!cs) return ev::throwTypeError("CapturedStep.reset: invalid receiver");
    if (cs->graph) cs->graph->reset();
    cs->isCaptured = false;
    return ev::undefined();
}

Value js_tapeCaptureStep(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.captureStep");
    if (args.empty() || !ev::isFunction(args[0])) {
        return ev::throwTypeError("DiffTape.captureStep: expects (stepFn)");
    }
    auto cs = std::make_unique<CapturedStepState>();
    cs->stepFn.set(args[0]);
    cs->device = st->lastDevice;

    // Warmup run so all arena buffers and pipelines exist before graph capture.
    ev::CallResult warm = ev::call(cs->stepFn.get(), ev::undefined(), {});
    if (warm.thrown) return ev::throwValue(warm.value);
    cs->device = st->lastDevice;
    brotensor::sync(cs->device);

    if (brotensor::graph_capture_available(cs->device)) {
        try {
            brotensor::CudaGraphCapture cap(cs->device);
            ev::CallResult rec = ev::call(cs->stepFn.get(), ev::undefined(), {});
            if (!rec.thrown) {
                cs->graph = std::make_unique<brotensor::CudaGraph>(cap.finish());
                cs->isCaptured = cs->graph->valid();
            }
        } catch (...) {
            // Steps that sync/download to host (e.g. scalar JS loss readouts) fall back gracefully to eager replay.
            cs->isCaptured = false;
            cs->graph.reset();
        }
    }

    const bool captured = cs->isCaptured;
    const std::string devStr = brotensor::to_string(cs->device);
    Value inst = g_capturedStepClass.createInstance(std::move(cs));
    ev::Persistent hold(inst);
    ev::setProperty(hold.get(), "isCaptured", ev::fromBool(captured));
    ev::setProperty(hold.get(), "device", ev::fromUtf8(devStr));
    return hold.get();
}

} // namespace

void registerDiffTapeAdvancedMethods(ev::ObjectBuilder& b) {
    g_capturedStepClass.install("CapturedStep", 0, nullptr, [](ev::ObjectBuilder& cb) {
        cb.def("launch", 0, js_capturedStepLaunch);
        cb.def("reset", 0, js_capturedStepReset);
    }, /*global=*/false);

    b.def("customVjp", 3, js_tapeCustomVjp);
    b.def("checkpoint", 2, js_tapeCheckpoint);
    b.def("fixedPoint", 3, js_tapeFixedPoint);
    b.def("trace", 2, js_tapeTrace);
    b.def("lastTraceVerification", 0, js_tapeLastTraceVerification);
    b.def("hvp", 4, js_tapeHvp);
    b.def("vmap", 2, js_tapeVmap);
    b.def("setLossScale", 1, js_tapeSetLossScale);
    b.def("unscaleGrads", 0, js_tapeUnscaleGrads);
    b.def("gradNorm", 0, js_tapeGradNorm);
    b.def("clipGradNorm", 1, js_tapeClipGradNorm);
    b.def("captureStep", 1, js_tapeCaptureStep);
}

} // namespace bro::bronze_host::diff_tape_detail
