// Whole-tape graph compiler & auto-fuser (`tape.compile(stepFn, opts)`):
//
// Records one trace of `stepFn(tape, ...exampleInputs)`, partitions runs of
// two or more contiguous elementwise ops (`relu`, `tanh`, `sigmoid`, `silu`,
// `gelu`, `add`, `sub`, `mul`, `scale`) into fused forward + backward traces
// via `brotensor::trace_and_verify_backward` (which reports per-subgraph MIR
// equivalence, SPIR-V/PTX equivalence and NaN-safety proofs), pre-allocates
// per-slot buffers, and returns a `CompiledTapeStep` whose `step(...inputs)`
// and `runSteps(n, ...inputs)` replay forward, backward and the optimizer in
// C++ without calling back into JS. The executor lives in
// host_diff_tape_compile_exec.cpp.

#include "bronze_host/host_diff_tape_compile_plan.h"

#include <brotensor/jit/trace.h>
#include <brotensor/ops.h>
#include <brotensor/trace_autodiff.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

bool isFusibleElemOp(OpKind k) {
    switch (k) {
        case OpKind::Relu:
        case OpKind::Tanh:
        case OpKind::Sigmoid:
        case OpKind::Silu:
        case OpKind::Gelu:
        case OpKind::Add:
        case OpKind::Sub:
        case OpKind::Mul:
        case OpKind::Scale:
            return true;
        default:
            return false;
    }
}

bool isUnaryElemOp(OpKind k) {
    return k == OpKind::Relu || k == OpKind::Tanh || k == OpKind::Sigmoid ||
           k == OpKind::Silu || k == OpKind::Gelu || k == OpKind::Scale;
}

ev::HostClass g_compiledPlanClass;

CompiledTapePlan* unwrapPlan(Value self, const char* fn) {
    auto* p = static_cast<CompiledTapePlan*>(g_compiledPlanClass.unwrap(self));
    if (!p || p->tag != kCompiledTapeTag || !p->tape) {
        ev::throwTypeError(std::string(fn) + ": invalid CompiledTapeStep");
        return nullptr;
    }
    return p;
}

bool readInputPtrs(CompiledTapePlan& plan, std::span<const Value> args, size_t offset,
                   std::vector<brotensor::Tensor*>& out, const char* fn) {
    if (args.size() < offset + plan.numInputs) {
        ev::throwTypeError(std::string(fn) + ": expected " + std::to_string(plan.numInputs) + " input tensor(s)");
        return false;
    }
    out.resize(plan.numInputs);
    for (size_t i = 0; i < plan.numInputs; ++i) {
        auto* t = brotensor::api::getTensorFromHandle(args[offset + i]);
        if (!t) {
            ev::throwTypeError(std::string(fn) + ": input " + std::to_string(i) + " must be a GpuTensor");
            return false;
        }
        const TensorShapeMeta got = shapeOf(*t);
        if (!sameShape(got, plan.inputMeta[i])) {
            ev::throwRangeError(std::string(fn) + ": input " + std::to_string(i) + " is " + describeShape(got) +
                                " but the plan was compiled for " + describeShape(plan.inputMeta[i]));
            return false;
        }
        out[i] = t;
    }
    return true;
}

Value js_planStep(Value self, std::span<const Value> args) {
    auto* plan = unwrapPlan(self, "CompiledTapeStep.step");
    if (!plan) return ev::undefined();
    std::vector<brotensor::Tensor*> ins;
    if (!readInputPtrs(*plan, args, 0, ins, "CompiledTapeStep.step")) return ev::undefined();
    double loss = 0.0;
    std::string err;
    if (!executeCompiledStep(*plan, ins, loss, err)) {
        return ev::throwError("CompiledTapeStep.step: " + err);
    }
    return ev::fromDouble(loss);
}

Value js_planRunSteps(Value self, std::span<const Value> args) {
    auto* plan = unwrapPlan(self, "CompiledTapeStep.runSteps");
    if (!plan) return ev::undefined();
    if (args.empty() || !ev::isNumber(args[0])) {
        return ev::throwTypeError("CompiledTapeStep.runSteps: expects (numSteps, ...inputs)");
    }
    const int n = std::clamp(static_cast<int>(ev::toDouble(args[0])), 1, 100000);
    std::vector<brotensor::Tensor*> ins;
    if (!readInputPtrs(*plan, args, 1, ins, "CompiledTapeStep.runSteps")) return ev::undefined();

    const auto t0 = std::chrono::steady_clock::now();
    double initLoss = 0.0, finalLoss = 0.0;
    std::string err;
    for (int i = 0; i < n; ++i) {
        double l = 0.0;
        if (!executeCompiledStep(*plan, ins, l, err)) {
            return ev::throwError("CompiledTapeStep.runSteps: " + err);
        }
        if (i == 0) initLoss = l;
        finalLoss = l;
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    ev::ObjectBuilder out;
    out.set("initialLoss", ev::fromDouble(initLoss));
    out.set("finalLoss", ev::fromDouble(finalLoss));
    out.set("steps", ev::fromDouble(n));
    out.set("totalMs", ev::fromDouble(ms));
    return out.get();
}

Value js_planReport(Value self, std::span<const Value>) {
    auto* plan = unwrapPlan(self, "CompiledTapeStep.report");
    if (!plan) return ev::undefined();
    const size_t fused = plan->fusedSubgraphs;
    // A proof flag is true only when at least one fused subgraph was verified
    // and every fused subgraph carries that proof.
    auto allOf = [fused](size_t count) { return fused > 0 && count == fused; };
    ev::ObjectBuilder out;
    out.set("rawOps", ev::fromDouble(static_cast<double>(plan->rawOps)));
    out.set("planSteps", ev::fromDouble(static_cast<double>(plan->steps.size())));
    out.set("fusedSubgraphs", ev::fromDouble(static_cast<double>(fused)));
    out.set("provenSubgraphs", ev::fromDouble(static_cast<double>(plan->provenSubgraphs)));
    out.set("opsFused", ev::fromDouble(static_cast<double>(plan->opsFused)));
    out.set("launchesSaved", ev::fromDouble(static_cast<double>(plan->launchesSaved)));
    out.set("mirEquivProven", ev::fromBool(allOf(plan->mirEquivCount)));
    out.set("spirvPtxEquivProven", ev::fromBool(allOf(plan->spirvPtxEquivCount)));
    out.set("nanSafeProven", ev::fromBool(allOf(plan->nanSafeCount)));
    out.set("allProven", ev::fromBool(allOf(plan->provenSubgraphs)));
    out.set("fusionFallbacks", ev::fromDouble(static_cast<double>(plan->fusionFallbacks)));
    ev::Persistent reasons(ev::makeArray(static_cast<uint32_t>(plan->fusionFallbackReasons.size())));
    for (size_t i = 0; i < plan->fusionFallbackReasons.size(); ++i) {
        reasons.set(ev::setElement(reasons.get(), static_cast<uint32_t>(i),
                                   ev::fromUtf8(plan->fusionFallbackReasons[i])));
    }
    out.set("fusionFallbackReasons", reasons.get());
    out.set("totalSpirvWords", ev::fromDouble(static_cast<double>(plan->totalSpirvWords)));
    out.set("bufferReallocs", ev::fromDouble(static_cast<double>(plan->bufferReallocs)));
    out.set("optimizer", ev::fromUtf8(plan->optimizer));
    out.set("paramCount", ev::fromDouble(static_cast<double>(plan->tape->params.size())));
    return out.get();
}

// Holds the tape's eager recording (ops, slots, pending knob grads, recording
// flag) aside while compile() records its own trace, and puts it back on every
// exit so the compile trace never reaches a later eager backward().
struct CompileTraceScope {
    DiffTapeState& st;
    std::vector<TapeOp> ops;
    std::vector<Slot> slots;
    std::unordered_map<const brotensor::Tensor*, int> slotByPtr;
    std::vector<PendingKnobGrad> pendingKnobGrads;
    bool recording;
    size_t arenaStart;

    explicit CompileTraceScope(DiffTapeState& s)
        : st(s), ops(std::move(s.ops)), slots(std::move(s.slots)), slotByPtr(std::move(s.slotByPtr)),
          pendingKnobGrads(std::move(s.pendingKnobGrads)), recording(s.recording), arenaStart(s.arenaCursor) {
        st.ops.clear();
        st.slots.clear();
        st.slotByPtr.clear();
        st.pendingKnobGrads.clear();
        st.recording = true;
        st.compiling = true;
    }
    ~CompileTraceScope() {
        st.ops = std::move(ops);
        st.slots = std::move(slots);
        st.slotByPtr = std::move(slotByPtr);
        st.pendingKnobGrads = std::move(pendingKnobGrads);
        st.recording = recording;
        st.arenaCursor = arenaStart;
        st.compiling = false;
    }
    CompileTraceScope(const CompileTraceScope&) = delete;
    CompileTraceScope& operator=(const CompileTraceScope&) = delete;
};

const char* opKindName(OpKind k) {
    switch (k) {
        case OpKind::KernelStep: return "kernel";
        case OpKind::KernelLoss: return "kernelLoss";
        case OpKind::CachedGradLoss: return "cached-gradient loss";
        case OpKind::AsymmetricGradLoss: return "asymmetric-gradient loss";
        case OpKind::SplatRender: return "splatRender";
        case OpKind::ModalSynth: return "modalSynth";
        case OpKind::CustomBackward: return "custom-backward op";
        default: return "op";
    }
}

// Tries to fuse ops [idx, end) into one verified trace. Returns false (and
// records why) when the backend refuses, so the caller emits native steps.
bool tryFuseRun(CompiledTapePlan& plan, DiffTapeState& st, size_t idx, size_t end) {
    std::unordered_set<int> internalOut;
    for (size_t k = idx; k < end; ++k) internalOut.insert(st.ops[k].outSlot);

    std::vector<int> extInputs;
    std::unordered_map<int, size_t> extIdxMap;
    auto addExt = [&](int sl) {
        if (sl < 0 || internalOut.count(sl) || extIdxMap.count(sl)) return;
        extIdxMap[sl] = extInputs.size();
        extInputs.push_back(sl);
    };
    for (size_t k = idx; k < end; ++k) {
        addExt(st.ops[k].in0);
        if (!isUnaryElemOp(st.ops[k].kind)) addExt(st.ops[k].in1);
    }

    std::vector<brotensor::Tensor> exIn;
    exIn.reserve(extInputs.size());
    for (int sl : extInputs) exIn.push_back(*st.slots[sl].value);

    std::string reason;
    try {
        auto trace = std::make_shared<brotensor::VerifiedBackwardTrace>(brotensor::trace_and_verify_backward(
            exIn, [&](const std::vector<brotensor::Tensor>& ins) -> brotensor::Tensor {
                using namespace brotensor::jit;
                std::unordered_map<int, brotensor::Tensor> local;
                auto get = [&](int sl) -> const brotensor::Tensor& {
                    if (auto it = extIdxMap.find(sl); it != extIdxMap.end()) return ins[it->second];
                    return local.at(sl);
                };
                for (size_t k = idx; k < end; ++k) {
                    const auto& o = st.ops[k];
                    brotensor::Tensor res;
                    switch (o.kind) {
                        case OpKind::Relu: res = relu(get(o.in0)); break;
                        case OpKind::Tanh: res = tanh(get(o.in0)); break;
                        case OpKind::Sigmoid: res = sigmoid(get(o.in0)); break;
                        case OpKind::Silu: res = silu(get(o.in0)); break;
                        case OpKind::Gelu: res = gelu(get(o.in0)); break;
                        case OpKind::Add: res = get(o.in0) + get(o.in1); break;
                        case OpKind::Sub: res = get(o.in0) - get(o.in1); break;
                        case OpKind::Mul: res = get(o.in0) * get(o.in1); break;
                        case OpKind::Scale: res = get(o.in0) * o.scalar; break;
                        default: break;
                    }
                    if (k + 1 == end) return res;
                    local.emplace(o.outSlot, std::move(res));
                }
                return ins[0];
            }));

        for (size_t k = idx; k + 1 < end; ++k) plan.slots[st.ops[k].outSlot].isInternalFusedOnly = true;
        PlanStep ps;
        ps.kind = PlanStepKind::FusedElem;
        ps.outSlot = st.ops[end - 1].outSlot;
        ps.fusedInputs = std::move(extInputs);
        ps.verifiedTrace = trace;
        plan.steps.push_back(std::move(ps));

        const size_t runLen = end - idx;
        const auto& v = trace->verification;
        plan.fusedSubgraphs += 1;
        plan.opsFused += runLen;
        plan.launchesSaved += (runLen - 1) * 2; // forward + backward launch reduction
        plan.mirEquivCount += v.mirEquivProven ? 1 : 0;
        plan.spirvPtxEquivCount += v.spirvPtxEquivProven ? 1 : 0;
        plan.nanSafeCount += v.nanSafeProven ? 1 : 0;
        plan.provenSubgraphs += v.all_proven() ? 1 : 0;
        plan.totalSpirvWords += v.spirvWordCount;
        return true;
    } catch (const std::exception& ex) {
        reason = ex.what();
    } catch (...) {
        reason = "unknown exception from trace_and_verify_backward";
    }
    ++plan.fusionFallbacks;
    if (std::find(plan.fusionFallbackReasons.begin(), plan.fusionFallbackReasons.end(), reason) ==
        plan.fusionFallbackReasons.end()) {
        plan.fusionFallbackReasons.push_back(reason);
    }
    return false;
}

Value js_tapeCompile(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.compile");
    if (!st) return ev::throwTypeError("DiffTape.compile: invalid tape");
    if (st->compiling) return ev::throwError("DiffTape.compile: cannot be called inside a compile stepFn");
    if (args.empty() || !ev::isFunction(args[0])) {
        return ev::throwTypeError("DiffTape.compile: expects (stepFn, opts?)");
    }

    ev::Persistent selfP(self);
    ev::Persistent stepFnP(args[0]);
    std::vector<ev::Persistent> exampleVals;
    std::vector<brotensor::Tensor*> examplePtrs;
    std::string optimizer = "adam";
    float lr = 1e-3f, beta1 = 0.9f, beta2 = 0.999f, eps = 1e-8f, momentum = 0.0f;
    bool enableFuse = true;

    if (args.size() >= 2 && ev::isObject(args[1])) {
        const ev::Options o(args[1], "DiffTape.compile",
                            {"exampleInputs", "optimizer", "lr", "beta1", "beta2", "eps", "momentum", "fuse"});
        ev::Persistent exP(o.get("exampleInputs"));
        if (ev::isArray(exP.get())) {
            const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(exP.get(), "length")));
            for (uint32_t i = 0; i < n; ++i) {
                Value item = ev::getElement(exP.get(), i);
                auto* t = brotensor::api::getTensorFromHandle(item);
                if (!t) return ev::throwTypeError("DiffTape.compile: exampleInputs elements must be GpuTensors");
                exampleVals.emplace_back(item);
                examplePtrs.push_back(t);
            }
        }
        Value optV = o.get("optimizer");
        if (ev::isString(optV)) optimizer = ev::toUtf8(optV);
        if (optimizer != "adam" && optimizer != "sgd" && optimizer != "none") {
            return ev::throwRangeError("DiffTape.compile: optimizer must be 'adam', 'sgd' or 'none'");
        }
        lr = static_cast<float>(readOptDouble(o, "lr", 1e-3));
        beta1 = static_cast<float>(readOptDouble(o, "beta1", 0.9));
        beta2 = static_cast<float>(readOptDouble(o, "beta2", 0.999));
        eps = static_cast<float>(readOptDouble(o, "eps", 1e-8));
        momentum = static_cast<float>(readOptDouble(o, "momentum", 0.0));
        Value fv = o.get("fuse");
        if (ev::isBool(fv)) enableFuse = ev::toBool(fv);
    }

    // 1. Record one trace of stepFn(tape, ...exampleInputs); the scope restores
    //    the tape's own recording on every exit.
    CompileTraceScope scope(*st);

    std::vector<Value> callArgs;
    callArgs.reserve(1 + exampleVals.size());
    callArgs.push_back(selfP.get());
    for (const auto& pv : exampleVals) callArgs.push_back(pv.get());
    auto r = ev::call(stepFnP.get(), selfP.get(), std::span<const Value>(callArgs.data(), callArgs.size()));
    if (r.thrown) return ev::throwValue(r.value);

    std::unordered_map<brotensor::Tensor*, int> inputIdxByPtr;
    for (size_t i = 0; i < examplePtrs.size(); ++i) {
        inputIdxByPtr[examplePtrs[i]] = static_cast<int>(i);
        st->ensureSlot(exampleVals[i].get(), examplePtrs[i], false);
    }

    auto plan = std::make_unique<CompiledTapePlan>();
    plan->tapeJs.set(selfP.get());
    plan->tape = st;
    plan->optimizer = optimizer;
    plan->lr = lr;
    plan->beta1 = beta1;
    plan->beta2 = beta2;
    plan->eps = eps;
    plan->momentum = momentum;
    plan->rawOps = st->ops.size();
    plan->numInputs = examplePtrs.size();
    for (auto* t : examplePtrs) plan->inputMeta.push_back(shapeOf(*t));

    // Loss targets need slots so the plan can resolve them per step.
    std::vector<int> opTargetSlots(st->ops.size(), -1);
    for (size_t i = 0; i < st->ops.size(); ++i) {
        const auto& op = st->ops[i];
        if ((op.kind == OpKind::MseLoss || op.kind == OpKind::SoftmaxXentLoss) && op.targetPtr) {
            opTargetSlots[i] = st->ensureSlot(op.targetJs.get(), op.targetPtr, false);
        }
    }

    // Arena outputs created during the trace: a leaf slot pointing at one came
    // from an op the tape did not record, which the plan cannot replay.
    std::unordered_set<const brotensor::Tensor*> traceArena;
    for (size_t a = scope.arenaStart; a < st->arenaCursor && a < st->arena.size(); ++a) {
        traceArena.insert(brotensor::api::getTensorFromHandle(st->arena[a].get()));
    }

    const size_t nSlots = st->slots.size();
    plan->slots.resize(nSlots);
    std::unordered_set<int> producedSlots;
    for (const auto& op : st->ops) {
        if (op.kind == OpKind::KernelStep) {
            for (const auto& sp : op.kernelArgs) {
                if (sp.isTensor && sp.isWriteStore && sp.slot >= 0 &&
                    traceArena.count(st->slots[static_cast<size_t>(sp.slot)].value)) {
                    producedSlots.insert(sp.slot);
                }
            }
        } else if (op.outSlot >= 0) {
            producedSlots.insert(op.outSlot);
        }
    }
    for (size_t i = 0; i < nSlots; ++i) {
        const auto& s = st->slots[i];
        auto& m = plan->slots[i];
        m.shape = shapeOf(*s.value);
        m.requiresGrad = s.requiresGrad;
        if (auto it = inputIdxByPtr.find(s.value); it != inputIdxByPtr.end()) {
            m.isExternalInput = true;
            m.externalInputIdx = it->second;
        } else if (auto pit = st->paramIndexByPtr.find(s.value); pit != st->paramIndexByPtr.end()) {
            m.paramIdx = pit->second;
        } else if (!producedSlots.count(static_cast<int>(i))) {
            if (traceArena.count(s.value)) {
                return ev::throwError("DiffTape.compile: stepFn used the output of a tape op that was not "
                                      "recorded (no gradient path); it cannot be replayed by a compiled step");
            }
            m.isLive = true;
            m.liveJs.set(s.valueJs.get());
        }
    }

    // Count uses of each slot across all ops to identify single-exit fusible chains
    std::vector<int> totalUses(nSlots, 0);
    auto bump = [&](int sl) { if (sl >= 0 && sl < static_cast<int>(nSlots)) totalUses[sl]++; };
    for (size_t i = 0; i < st->ops.size(); ++i) {
        const auto& op = st->ops[i];
        bump(op.in0); bump(op.in1); bump(op.in2); bump(op.in3); bump(op.in4); bump(opTargetSlots[i]);
        if (op.kind == OpKind::KernelStep || op.kind == OpKind::KernelLoss) {
            for (const auto& sp : op.kernelArgs) {
                if (sp.isTensor && !sp.isWriteStore) bump(sp.slot);
            }
        }
    }

    // 2. Partition ops into fused elementwise subgraphs + native steps
    const size_t nOps = st->ops.size();
    size_t idx = 0;
    while (idx < nOps) {
        const auto& op0 = st->ops[idx];
        if (enableFuse && isFusibleElemOp(op0.kind) && op0.outSlot >= 0) {
            const TensorShapeMeta& head = plan->slots[op0.outSlot].shape;

            // Extend a contiguous fusible run of the same shape/device/dtype whose
            // intermediate outputs are only consumed inside the run.
            size_t end = idx + 1;
            while (end < nOps) {
                const auto& cand = st->ops[end];
                if (!isFusibleElemOp(cand.kind) || cand.outSlot < 0) break;
                if (!sameShape(plan->slots[cand.outSlot].shape, head)) break;
                bool okChain = true;
                for (size_t k = idx; k < end; ++k) {
                    const int mid = st->ops[k].outSlot;
                    int inGroupUses = 0;
                    for (size_t u = k + 1; u <= end; ++u) {
                        if (st->ops[u].in0 == mid) inGroupUses++;
                        if (!isUnaryElemOp(st->ops[u].kind) && st->ops[u].in1 == mid) inGroupUses++;
                    }
                    if (inGroupUses < totalUses[mid]) {
                        okChain = false;
                        break;
                    }
                }
                if (!okChain) break;
                ++end;
            }

            if (end - idx >= 2 && tryFuseRun(*plan, *st, idx, end)) {
                idx = end;
                continue;
            }
        }

        // Emit single native C++ step
        PlanStep ps;
        if (op0.kind == OpKind::Linear) {
            ps.kind = PlanStepKind::Linear;
            ps.in0 = op0.in0; ps.in1 = op0.in1; ps.in2 = op0.in2; ps.outSlot = op0.outSlot;
            ps.linearBatched = op0.linearBatched; ps.hasBias = op0.hasBias;
        } else if (op0.kind == OpKind::RmsNorm) {
            ps.kind = PlanStepKind::RmsNorm;
            ps.in0 = op0.in0; ps.in1 = op0.in1; ps.outSlot = op0.outSlot;
            ps.scalar = op0.scalar;
        } else if (op0.kind == OpKind::LayerNorm) {
            ps.kind = PlanStepKind::LayerNorm;
            ps.in0 = op0.in0; ps.in1 = op0.in1; ps.in2 = op0.in2; ps.outSlot = op0.outSlot;
            ps.scalar = op0.scalar;
        } else if (op0.kind == OpKind::LoraLinear) {
            ps.kind = PlanStepKind::LoraLinear;
            ps.in0 = op0.in0; ps.in1 = op0.in1; ps.in2 = op0.in2;
            ps.in3 = op0.in3; ps.in4 = op0.in4; ps.outSlot = op0.outSlot;
            ps.hasBias = op0.hasBias; ps.scalar = op0.scalar;
        } else if (op0.kind == OpKind::KernelStep || op0.kind == OpKind::KernelLoss) {
            ps.kind = (op0.kind == OpKind::KernelStep) ? PlanStepKind::KernelStep : PlanStepKind::KernelLoss;
            ps.outSlot = op0.outSlot;
            auto kd = std::make_shared<KernelPlanData>();
            kd->gridShape = op0.gridShape;
            kd->fwdRes = op0.fwdRes;
            kd->fwdKernel = op0.fwdKernel;
            kd->vjpRes = op0.vjpRes;
            kd->vjpKernel = op0.vjpKernel;
            kd->kernelArgs = op0.kernelArgs;
            kd->diffStoreSlots = op0.diffStoreSlots;
            kd->knobGroupIndex = op0.knobGroupIndex;
            kd->knobLocalIndices = op0.knobLocalIndices;
            kd->knobDims = op0.knobDims;
            ps.kernelData = std::move(kd);
        } else if (op0.kind == OpKind::MseLoss) {
            ps.kind = PlanStepKind::MseLoss;
            ps.in0 = op0.in0; ps.in1 = opTargetSlots[idx];
            if (ps.in1 < 0) return ev::throwError("DiffTape.compile: mseLoss missing target tensor");
        } else if (op0.kind == OpKind::SoftmaxXentLoss) {
            ps.kind = PlanStepKind::SoftmaxXentLoss;
            ps.in0 = op0.in0; ps.in1 = opTargetSlots[idx];
            if (ps.in1 < 0) return ev::throwError("DiffTape.compile: softmaxXentLoss missing target tensor");
        } else if (op0.kind == OpKind::CharbonnierLoss) {
            ps.kind = PlanStepKind::CharbonnierLoss;
            ps.in0 = op0.in0; ps.in1 = op0.in1; ps.scalar = op0.scalar;
        } else if (op0.kind == OpKind::MaskedMseLoss) {
            ps.kind = PlanStepKind::MaskedMseLoss;
            ps.in0 = op0.in0; ps.in1 = op0.in1; ps.in2 = op0.in2; ps.intParam = op0.intParam;
        } else if (isFusibleElemOp(op0.kind)) {
            ps.kind = PlanStepKind::SingleElem;
            ps.elemOp = op0.kind;
            ps.in0 = op0.in0; ps.in1 = op0.in1; ps.outSlot = op0.outSlot; ps.scalar = op0.scalar;
        } else {
            return ev::throwError(std::string("DiffTape.compile: ") + opKindName(op0.kind) +
                                  " cannot be compiled; supported ops are linear, rmsnorm, layernorm, loraLinear, "
                                  "kernel, kernelLoss, relu, tanh, sigmoid, silu, gelu, add, sub, mul, scale, "
                                  "mseLoss, softmaxXentLoss, charbonnierLoss and maskedMseLoss");
        }
        plan->steps.push_back(std::move(ps));
        ++idx;
    }

    // 3. Pre-allocate per-slot and per-step scratch buffers (skipping fused-internal slots)
    plan->workVals.resize(nSlots);
    plan->workGrads.resize(nSlots);
    plan->hasGrad.assign(nSlots, false);
    for (size_t i = 0; i < nSlots; ++i) {
        const auto& m = plan->slots[i];
        if (!m.isExternalInput && m.paramIdx < 0 && !m.isLive && !m.isInternalFusedOnly) {
            plan->workVals[i] = brotensor::Tensor::empty_on(m.shape.device, m.shape.rows, m.shape.cols, m.shape.dtype);
        }
        if (m.requiresGrad && !m.isInternalFusedOnly) {
            plan->workGrads[i] = brotensor::Tensor::empty_on(m.shape.device, m.shape.rows, m.shape.cols, m.shape.dtype);
        }
    }
    plan->expectedFusedGradPtrs.resize(plan->steps.size());
    for (size_t si = 0; si < plan->steps.size(); ++si) {
        auto& ps = plan->steps[si];
        auto allocLike = [&](int slot) {
            const auto& sh = plan->slots[static_cast<size_t>(slot)].shape;
            return brotensor::Tensor::empty_on(sh.device, sh.rows, sh.cols, sh.dtype);
        };
        if (ps.kind == PlanStepKind::FusedElem) {
            ps.fusedPrimalsScratch.resize(ps.fusedInputs.size(), nullptr);
            ps.fusedGradScratch.reserve(ps.fusedInputs.size());
            plan->expectedFusedGradPtrs[si].reserve(ps.fusedInputs.size());
            for (int sl : ps.fusedInputs) {
                const auto& sh = plan->slots[static_cast<size_t>(sl)].shape;
                ps.fusedGradScratch.push_back(
                    brotensor::Tensor::empty_on(sh.device, sh.rows, sh.cols, brotensor::Dtype::FP32));
                plan->expectedFusedGradPtrs[si].push_back(ps.fusedGradScratch.back().data);
            }
        } else if (ps.kind == PlanStepKind::Linear) {
            const auto& wSh = plan->slots[static_cast<size_t>(ps.in0)].shape;
            const auto& xSh = plan->slots[static_cast<size_t>(ps.in2)].shape;
            ps.scratch0 = allocLike(ps.in2); // dX
            ps.scratch1 = allocLike(ps.in0); // dW
            ps.scratch2 = brotensor::Tensor::empty_on(wSh.device, wSh.rows, 1, xSh.dtype); // dB
            if (!ps.hasBias) {
                ps.scratch3 = brotensor::Tensor::zeros_on(wSh.device, wSh.rows, 1, xSh.dtype); // zeroB
            }
        } else if (ps.kind == PlanStepKind::RmsNorm) {
            ps.scratch0 = allocLike(ps.in0); // dX
            ps.scratch1 = allocLike(ps.in1); // dG
        } else if (ps.kind == PlanStepKind::LayerNorm) {
            const auto& xSh = plan->slots[static_cast<size_t>(ps.in0)].shape;
            ps.scratch0 = allocLike(ps.in0); // xhat
            ps.scratch1 = brotensor::Tensor::empty_on(xSh.device, xSh.rows, 1, brotensor::Dtype::FP32); // mean
            ps.scratch2 = brotensor::Tensor::empty_on(xSh.device, xSh.rows, 1, brotensor::Dtype::FP32); // rstd
            ps.scratch3 = allocLike(ps.in0); // dX
            ps.extraScratch.push_back(allocLike(ps.in1)); // [0] dG
            ps.extraScratch.push_back(allocLike(ps.in2)); // [1] dB
        } else if (ps.kind == PlanStepKind::LoraLinear) {
            const auto& wSh = plan->slots[static_cast<size_t>(ps.in0)].shape;
            const auto& xSh = plan->slots[static_cast<size_t>(ps.in2)].shape;
            const auto& aSh = plan->slots[static_cast<size_t>(ps.in3)].shape;
            const auto& bSh = plan->slots[static_cast<size_t>(ps.in4)].shape;
            const brotensor::Device dev = xSh.device;
            const int M = xSh.rows;
            const int inDim = xSh.cols;
            const int outDim = wSh.rows;
            const int rank = aSh.rows;
            ps.scratch0 = brotensor::Tensor::empty_on(dev, M, rank, brotensor::Dtype::FP32); // H
            ps.scratch1 = brotensor::Tensor::empty_on(dev, M, outDim, brotensor::Dtype::FP32); // Delta
            ps.scratch2 = brotensor::Tensor::empty_on(dev, M, inDim, brotensor::Dtype::FP32); // dX
            ps.scratch3 = brotensor::Tensor::empty_on(dev, M, rank, brotensor::Dtype::FP32); // dH
            ps.extraScratch.resize(14);
            ps.extraScratch[0] = brotensor::Tensor::zeros_on(dev, rank, 1, brotensor::Dtype::FP32); // zeroR
            ps.extraScratch[1] = brotensor::Tensor::zeros_on(dev, outDim, 1, brotensor::Dtype::FP32); // zeroO
            ps.extraScratch[2] = brotensor::Tensor::empty_on(dev, M, outDim, brotensor::Dtype::FP32); // dYs
            ps.extraScratch[3] = brotensor::Tensor::empty_on(dev, aSh.rows, aSh.cols, brotensor::Dtype::FP32); // dA
            ps.extraScratch[4] = brotensor::Tensor::empty_on(dev, bSh.rows, bSh.cols, brotensor::Dtype::FP32); // dB
            ps.extraScratch[5] = brotensor::Tensor::empty_on(dev, M, inDim, brotensor::Dtype::FP32); // dXlora
            if (plan->slots[static_cast<size_t>(ps.in0)].requiresGrad) {
                ps.extraScratch[6] = brotensor::Tensor::empty_on(dev, outDim, inDim, brotensor::Dtype::FP32); // dW
            }
            if (ps.hasBias && ps.in1 >= 0 && plan->slots[static_cast<size_t>(ps.in1)].requiresGrad) {
                ps.extraScratch[7] = brotensor::Tensor::empty_on(dev, outDim, 1, brotensor::Dtype::FP32); // dBias
                if (!plan->slots[static_cast<size_t>(ps.in0)].requiresGrad) {
                    std::vector<float> onesHost(static_cast<size_t>(M), 1.0f);
                    ps.extraScratch[8] = brotensor::Tensor::from_host_on(dev, onesHost.data(), 1, M); // ones
                    ps.extraScratch[9] = brotensor::Tensor::empty_on(dev, 1, outDim, brotensor::Dtype::FP32); // sumRow
                }
            }
            if (wSh.dtype != brotensor::Dtype::FP32) {
                ps.extraScratch[10] = brotensor::Tensor::empty_on(wSh.device, wSh.rows, wSh.cols, brotensor::Dtype::FP32);
                if (static_cast<int>(wSh.dtype) >= 10) {
                    ps.extraScratch[11] = brotensor::Tensor::empty_on(wSh.device, wSh.rows, wSh.cols, brotensor::Dtype::FP16);
                }
            }
            ps.extraScratch[12] = brotensor::Tensor::zeros_on(dev, rank, 1, brotensor::Dtype::FP32); // dummyBR
            ps.extraScratch[13] = brotensor::Tensor::zeros_on(dev, outDim, 1, brotensor::Dtype::FP32); // dummyBO
        } else if (ps.kind == PlanStepKind::KernelStep || ps.kind == PlanStepKind::KernelLoss) {
            auto& kd = *ps.kernelData;
            brotensor::Device kdev = st->lastDevice;
            for (const auto& sp : kd.kernelArgs) {
                if (sp.isTensor && sp.slot >= 0) kdev = plan->slots[static_cast<size_t>(sp.slot)].shape.device;
            }
            if (ps.kind == PlanStepKind::KernelLoss) {
                kd.lossSumBuf = brotensor::Tensor::zeros_on(kdev, 1, 1, brotensor::Dtype::FP32);
                kd.fwdItems.resize(kd.kernelArgs.size() + 1);
            } else {
                kd.fwdItems.resize(kd.kernelArgs.size());
            }
            if (kd.vjpKernel) {
                kd.zeroCotangents.reserve(kd.kernelArgs.size());
                for (const auto& sp : kd.kernelArgs) {
                    if (ps.kind == PlanStepKind::KernelStep && sp.isTensor && sp.isWriteStore && sp.slot >= 0) {
                        const auto& sh = plan->slots[static_cast<size_t>(sp.slot)].shape;
                        kd.zeroCotangents.push_back(
                            brotensor::Tensor::zeros_on(sh.device, sh.rows, sh.cols, sh.dtype));
                    }
                }
                kd.dStoreBufs.reserve(kd.diffStoreSlots.size());
                for (int sl : kd.diffStoreSlots) {
                    const auto& sh = plan->slots[static_cast<size_t>(sl)].shape;
                    kd.dStoreBufs.push_back(brotensor::Tensor::zeros_on(sh.device, sh.rows, sh.cols, sh.dtype));
                }
                if (!kd.knobLocalIndices.empty()) {
                    uint32_t totalFloats = 0;
                    for (size_t ki = 0; ki < kd.knobLocalIndices.size(); ++ki) {
                        totalFloats += (ki < kd.knobDims.size() && kd.knobDims[ki] >= 1u) ? kd.knobDims[ki] : 1u;
                    }
                    kd.dKnobsBuf = brotensor::Tensor::zeros_on(
                        kdev, static_cast<int>(totalFloats), 1, brotensor::Dtype::FP32);
                    kd.hostKnobsScratch.resize(totalFloats, 0.0f);
                }
                const size_t vjpCount = kd.kernelArgs.size() + (ps.kind == PlanStepKind::KernelLoss ? 1 : 0) +
                                        kd.dStoreBufs.size() + (!kd.knobLocalIndices.empty() ? 1 : 0);
                kd.vjpItems.resize(vjpCount);
            }
        } else if (ps.kind == PlanStepKind::MseLoss) {
            if (ps.in0 >= 0 && plan->slots[static_cast<size_t>(ps.in0)].requiresGrad) {
                ps.scratch0 = allocLike(ps.in0); // dP
            }
        } else if (ps.kind == PlanStepKind::SoftmaxXentLoss) {
            const auto& lSh = plan->slots[static_cast<size_t>(ps.in0)].shape;
            ps.scratch0 = brotensor::Tensor::empty_on(lSh.device, lSh.rows, lSh.cols, brotensor::Dtype::FP32); // dLogits
            ps.scratch1 = brotensor::Tensor::empty_on(lSh.device, lSh.rows, lSh.cols, brotensor::Dtype::FP32); // probs
            if (lSh.rows > 1 && lSh.cols > 1) {
                const int32_t offsHost[2] = {0, lSh.cols};
                ps.scratch2 = brotensor::Tensor::empty_on(lSh.device, 2, 1, brotensor::Dtype::INT32);
                ps.scratch2.copy_from_host_raw(offsHost, sizeof(offsHost));
                ps.scratch3 = brotensor::Tensor::empty_on(lSh.device, lSh.rows, 1, brotensor::Dtype::FP32); // lossPer
                ps.hostLossScratch.resize(static_cast<size_t>(lSh.rows), 0.0f);
            }
        } else if (ps.kind == PlanStepKind::CharbonnierLoss) {
            const auto& pSh = plan->slots[static_cast<size_t>(ps.in0)].shape;
            ps.scratch0 = brotensor::Tensor::empty_on(pSh.device, pSh.rows, pSh.cols, brotensor::Dtype::FP32); // dPred
            ps.scratch1 = brotensor::Tensor::zeros_on(pSh.device, 1, 1, brotensor::Dtype::FP32); // sumBuf
        } else if (ps.kind == PlanStepKind::MaskedMseLoss) {
            const auto& pSh = plan->slots[static_cast<size_t>(ps.in0)].shape;
            ps.scratch0 = brotensor::Tensor::empty_on(pSh.device, pSh.rows, pSh.cols, brotensor::Dtype::FP32); // dPred
            ps.scratch1 = brotensor::Tensor::zeros_on(pSh.device, 2, 1, brotensor::Dtype::FP32); // statsBuf
        } else if (ps.kind == PlanStepKind::SingleElem) {
            if (ps.elemOp == OpKind::Mul) {
                if (ps.in0 >= 0 && plan->slots[static_cast<size_t>(ps.in0)].requiresGrad) ps.scratch0 = allocLike(ps.in0);
                if (ps.in1 >= 0 && plan->slots[static_cast<size_t>(ps.in1)].requiresGrad) ps.scratch1 = allocLike(ps.in1);
            } else if (ps.elemOp == OpKind::Relu || ps.elemOp == OpKind::Tanh ||
                       ps.elemOp == OpKind::Sigmoid || ps.elemOp == OpKind::Silu || ps.elemOp == OpKind::Gelu) {
                if (ps.in0 >= 0 && plan->slots[static_cast<size_t>(ps.in0)].requiresGrad) ps.scratch0 = allocLike(ps.in0);
            }
        }
    }
    plan->expectedWorkValPtrs.resize(nSlots, nullptr);
    plan->expectedWorkGradPtrs.resize(nSlots, nullptr);
    for (size_t i = 0; i < nSlots; ++i) {
        plan->expectedWorkValPtrs[i] = plan->workVals[i].data;
        plan->expectedWorkGradPtrs[i] = plan->workGrads[i].data;
    }
    plan->expectedStepScratchPtrs.resize(plan->steps.size());
    for (size_t si = 0; si < plan->steps.size(); ++si) {
        const auto& ps = plan->steps[si];
        auto& ptrs = plan->expectedStepScratchPtrs[si];
        ptrs.push_back(ps.scratch0.data);
        ptrs.push_back(ps.scratch1.data);
        ptrs.push_back(ps.scratch2.data);
        ptrs.push_back(ps.scratch3.data);
        for (const auto& ex : ps.extraScratch) ptrs.push_back(ex.data);
        if (ps.kernelData) {
            const auto& kd = *ps.kernelData;
            ptrs.push_back(kd.lossSumBuf.data);
            ptrs.push_back(kd.dKnobsBuf.data);
            for (const auto& db : kd.dStoreBufs) ptrs.push_back(db.data);
            for (const auto& zc : kd.zeroCotangents) ptrs.push_back(zc.data);
        }
    }

    return g_compiledPlanClass.createInstance(std::move(plan));
}

}  // namespace

void registerDiffTapeCompileMethods(ev::ObjectBuilder& b) {
    g_compiledPlanClass.install("CompiledTapeStep", 0, nullptr, [](ev::ObjectBuilder& pb) {
        pb.def("step", 0, js_planStep);
        pb.def("runSteps", 1, js_planRunSteps);
        pb.def("report", 0, js_planReport);
    }, /*global=*/false);
    b.def("compile", 2, js_tapeCompile);
}

}  // namespace bro::bronze_host::diff_tape_detail
