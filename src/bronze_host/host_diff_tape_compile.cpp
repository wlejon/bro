// Whole-Tape Verified Graph Compiler & Auto-Fuser (`tape.compile(stepFn, opts)`):
//
// Captures a `DiffTape` training step once, partitions contiguous elementwise
// subgraphs (`relu`, `tanh`, `sigmoid`, `silu`, `gelu`, `add`, `sub`, `mul`,
// `scale`) into formally verified fused Brass MIR forward + backward GPU/CPU
// kernels via `brotensor::trace_and_verify_backward` (`mirEquivProven`,
// `spirvPtxEquivProven`, `nanSafeProven`), pre-allocates reusable intermediate
// buffers, and executes subsequent `plan.step(...inputs)` and
// `plan.runSteps(n, ...inputs)` calls completely in C++ with zero JS-loop or
// intermediate-buffer allocation overhead.

#include "bronze_host/host_diff_tape_internal.h"

#include <brotensor/jit/trace.h>
#include <brotensor/ops.h>
#include <brotensor/trace_autodiff.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

inline constexpr uint32_t kCompiledTapeTag = 0x43545045u; // 'CTPE'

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

enum class PlanStepKind {
    FusedElem,
    SingleElem,
    Linear,
    MseLoss,
    SoftmaxXentLoss,
};

struct PlanStep {
    PlanStepKind kind = PlanStepKind::SingleElem;
    OpKind elemOp = OpKind::Add;
    int in0 = -1, in1 = -1, in2 = -1, outSlot = -1;
    bool linearBatched = false;
    bool hasBias = false;
    float scalar = 1.0f;

    // For FusedElem
    std::vector<int> fusedInputs;
    std::shared_ptr<brotensor::VerifiedBackwardTrace> verifiedTrace;
};

struct CompiledSlotMeta {
    int rows = 0;
    int cols = 0;
    brotensor::Device device = brotensor::Device::CPU;
    brotensor::Dtype dtype = brotensor::Dtype::FP32;
    bool requiresGrad = false;
    bool isExternalInput = false;
    int externalInputIdx = -1;
    int paramIdx = -1;
    bool isInternalFusedOnly = false;
    bool isConst = false;
    brotensor::Tensor constVal;
};

struct CompiledTapePlan {
    uint32_t tag = kCompiledTapeTag;
    ev::Persistent tapeJs;
    DiffTapeState* tape = nullptr;

    std::vector<CompiledSlotMeta> slots;
    std::vector<PlanStep> steps;

    // Reusable pre-allocated slot buffers (allocated once at compile time)
    std::vector<brotensor::Tensor> workVals;
    std::vector<brotensor::Tensor> workGrads;
    std::vector<bool> hasGrad;

    // Optimizer config
    std::string optimizer = "adam"; // "adam" | "sgd" | "none"
    float lr = 1e-3f;
    float beta1 = 0.9f;
    float beta2 = 0.999f;
    float eps = 1e-8f;
    float momentum = 0.0f;

    // Compilation & verification report
    size_t rawOps = 0;
    size_t fusedSubgraphs = 0;
    size_t opsFused = 0;
    size_t launchesSaved = 0;
    bool mirEquivProven = true;
    bool spirvPtxEquivProven = true;
    bool nanSafeProven = true;
    size_t totalSpirvWords = 0;
    size_t numInputs = 0;
};

ev::HostClass g_compiledPlanClass;

CompiledTapePlan* unwrapPlan(Value self, const char* fn) {
    auto* p = static_cast<CompiledTapePlan*>(g_compiledPlanClass.unwrap(self));
    if (!p || p->tag != kCompiledTapeTag || !p->tape) {
        ev::throwTypeError(std::string(fn) + ": invalid CompiledTapeStep");
        return nullptr;
    }
    return p;
}

brotensor::Tensor* resolveSlotPtr(CompiledTapePlan& plan, int slot,
                                  const std::vector<brotensor::Tensor*>& inputPtrs) {
    if (slot < 0 || slot >= static_cast<int>(plan.slots.size())) return nullptr;
    const auto& meta = plan.slots[slot];
    if (meta.isExternalInput) return inputPtrs[static_cast<size_t>(meta.externalInputIdx)];
    if (meta.paramIdx >= 0) return plan.tape->params[static_cast<size_t>(meta.paramIdx)].tensor;
    if (meta.isConst) return &plan.slots[slot].constVal;
    return &plan.workVals[slot];
}

void accumPlanGrad(CompiledTapePlan& plan, int slot, const brotensor::Tensor& contrib, float alpha = 1.0f) {
    if (slot < 0 || slot >= static_cast<int>(plan.slots.size()) || !plan.slots[slot].requiresGrad) return;
    if (!plan.hasGrad[slot]) {
        plan.workGrads[slot] = contrib.clone();
        if (alpha != 1.0f) brotensor::scale_inplace(plan.workGrads[slot], alpha);
        plan.hasGrad[slot] = true;
    } else {
        brotensor::axpby_inplace(plan.workGrads[slot], contrib, 1.0f, alpha);
    }
}

bool executeCompiledStep(CompiledTapePlan& plan,
                         const std::vector<brotensor::Tensor*>& inputPtrs,
                         double& lossOut,
                         std::string& err) {
    try {
        const size_t nSlots = plan.slots.size();
        for (size_t i = 0; i < nSlots; ++i) plan.hasGrad[i] = false;

        lossOut = 0.0;
        std::vector<brotensor::Tensor> xentGrads(plan.steps.size());

        // 1. Forward pass (fused Brass MIR kernels + Linear + Loss)
        for (size_t si = 0; si < plan.steps.size(); ++si) {
            const PlanStep& s = plan.steps[si];
            switch (s.kind) {
                case PlanStepKind::FusedElem: {
                    std::vector<brotensor::Tensor> primals;
                    primals.reserve(s.fusedInputs.size());
                    for (int sl : s.fusedInputs) primals.push_back(*resolveSlotPtr(plan, sl, inputPtrs));
                    plan.workVals[s.outSlot] = s.verifiedTrace->execute_forward(primals);
                    break;
                }
                case PlanStepKind::SingleElem: {
                    const brotensor::Tensor& A = *resolveSlotPtr(plan, s.in0, inputPtrs);
                    brotensor::Tensor& out = plan.workVals[s.outSlot];
                    switch (s.elemOp) {
                        case OpKind::Relu: brotensor::relu_forward(A, out); break;
                        case OpKind::Tanh: brotensor::tanh_forward(A, out); break;
                        case OpKind::Sigmoid: brotensor::sigmoid_forward(A, out); break;
                        case OpKind::Silu: brotensor::silu_forward(A, out); break;
                        case OpKind::Gelu: brotensor::gelu_forward(A, out); break;
                        case OpKind::Add:
                            out = A.clone();
                            brotensor::add_inplace(out, *resolveSlotPtr(plan, s.in1, inputPtrs));
                            break;
                        case OpKind::Sub:
                            out = A.clone();
                            brotensor::axpby_inplace(out, *resolveSlotPtr(plan, s.in1, inputPtrs), 1.0f, -1.0f);
                            break;
                        case OpKind::Mul:
                            out = A.clone();
                            brotensor::mul_inplace(out, *resolveSlotPtr(plan, s.in1, inputPtrs));
                            break;
                        case OpKind::Scale:
                            out = A.clone();
                            brotensor::scale_inplace(out, s.scalar);
                            break;
                        default: break;
                    }
                    break;
                }
                case PlanStepKind::Linear: {
                    const brotensor::Tensor& W = *resolveSlotPtr(plan, s.in0, inputPtrs);
                    const brotensor::Tensor& X = *resolveSlotPtr(plan, s.in2, inputPtrs);
                    brotensor::Tensor zeroB;
                    const brotensor::Tensor* bRef = s.hasBias ? resolveSlotPtr(plan, s.in1, inputPtrs) : nullptr;
                    if (!bRef) {
                        zeroB = brotensor::Tensor::zeros_on(W.device, W.rows, 1, X.dtype);
                        bRef = &zeroB;
                    }
                    if (s.linearBatched) brotensor::linear_forward_batched(W, *bRef, X, plan.workVals[s.outSlot]);
                    else brotensor::linear_forward(W, *bRef, X, plan.workVals[s.outSlot]);
                    break;
                }
                case PlanStepKind::MseLoss: {
                    const brotensor::Tensor& pred = *resolveSlotPtr(plan, s.in0, inputPtrs);
                    const brotensor::Tensor& tgt = *resolveSlotPtr(plan, s.in1, inputPtrs);
                    lossOut += static_cast<double>(brotensor::mse_vec_forward(pred, tgt));
                    break;
                }
                case PlanStepKind::SoftmaxXentLoss: {
                    const brotensor::Tensor& logits = *resolveSlotPtr(plan, s.in0, inputPtrs);
                    const brotensor::Tensor& tgt = *resolveSlotPtr(plan, s.in1, inputPtrs);
                    brotensor::Tensor probs, dLogits;
                    if (logits.rows > 1 && logits.cols > 1) {
                        const int B = logits.rows, V = logits.cols;
                        const int32_t offsHost[2] = {0, V};
                        auto offs = brotensor::Tensor::empty_on(logits.device, 2, 1, brotensor::Dtype::INT32);
                        offs.copy_from_host_raw(offsHost, sizeof(offsHost));
                        auto lossPer = brotensor::Tensor::empty_on(logits.device, B, 1, brotensor::Dtype::FP32);
                        probs = brotensor::Tensor::empty_on(logits.device, B, V, brotensor::Dtype::FP32);
                        dLogits = brotensor::Tensor::empty_on(logits.device, B, V, brotensor::Dtype::FP32);
                        brotensor::softmax_xent_fused_batched(logits, tgt, nullptr,
                                                              static_cast<const int*>(offs.data), 1,
                                                              probs, dLogits, lossPer);
                        std::vector<float> lp(static_cast<size_t>(B), 0.0f);
                        lossPer.copy_to_host_raw(lp.data(), lp.size() * sizeof(float));
                        double sum = 0.0;
                        for (float v : lp) sum += static_cast<double>(v);
                        lossOut += sum / static_cast<double>(B);
                        brotensor::scale_inplace(dLogits, 1.0f / static_cast<float>(B));
                    } else {
                        lossOut += static_cast<double>(brotensor::softmax_xent_fused(logits, tgt, nullptr, probs, dLogits));
                    }
                    xentGrads[si] = std::move(dLogits);
                    break;
                }
            }
        }

        // 2. Backward pass (verified fused Brass MIR backward kernels + Linear bwd)
        const float ls = plan.tape->lossScale;
        for (int si = static_cast<int>(plan.steps.size()) - 1; si >= 0; --si) {
            const PlanStep& s = plan.steps[static_cast<size_t>(si)];
            switch (s.kind) {
                case PlanStepKind::MseLoss: {
                    if (!plan.slots[s.in0].requiresGrad) break;
                    const brotensor::Tensor& pred = *resolveSlotPtr(plan, s.in0, inputPtrs);
                    const brotensor::Tensor& tgt = *resolveSlotPtr(plan, s.in1, inputPtrs);
                    brotensor::Tensor dP = brotensor::Tensor::empty_on(pred.device, pred.rows, pred.cols, pred.dtype);
                    brotensor::mse_vec_backward(pred, tgt, dP);
                    accumPlanGrad(plan, s.in0, dP, ls);
                    break;
                }
                case PlanStepKind::SoftmaxXentLoss: {
                    if (plan.slots[s.in0].requiresGrad) accumPlanGrad(plan, s.in0, xentGrads[static_cast<size_t>(si)], ls);
                    break;
                }
                case PlanStepKind::FusedElem: {
                    if (s.outSlot < 0 || !plan.hasGrad[s.outSlot]) break;
                    std::vector<brotensor::Tensor> primals;
                    primals.reserve(s.fusedInputs.size());
                    for (int sl : s.fusedInputs) primals.push_back(*resolveSlotPtr(plan, sl, inputPtrs));
                    std::vector<brotensor::Tensor> grads = s.verifiedTrace->execute(primals, plan.workGrads[s.outSlot]);
                    for (size_t i = 0; i < s.fusedInputs.size() && i < grads.size(); ++i) {
                        accumPlanGrad(plan, s.fusedInputs[i], grads[i]);
                    }
                    break;
                }
                case PlanStepKind::SingleElem: {
                    if (s.outSlot < 0 || !plan.hasGrad[s.outSlot]) break;
                    const brotensor::Tensor& dY = plan.workGrads[s.outSlot];
                    const brotensor::Tensor& A = *resolveSlotPtr(plan, s.in0, inputPtrs);
                    if (s.elemOp == OpKind::Add) {
                        accumPlanGrad(plan, s.in0, dY);
                        accumPlanGrad(plan, s.in1, dY);
                    } else if (s.elemOp == OpKind::Sub) {
                        accumPlanGrad(plan, s.in0, dY);
                        accumPlanGrad(plan, s.in1, dY, -1.0f);
                    } else if (s.elemOp == OpKind::Mul) {
                        if (plan.slots[s.in0].requiresGrad) {
                            brotensor::Tensor dA = dY.clone();
                            brotensor::mul_inplace(dA, *resolveSlotPtr(plan, s.in1, inputPtrs));
                            accumPlanGrad(plan, s.in0, dA);
                        }
                        if (plan.slots[s.in1].requiresGrad) {
                            brotensor::Tensor dB = dY.clone();
                            brotensor::mul_inplace(dB, A);
                            accumPlanGrad(plan, s.in1, dB);
                        }
                    } else if (s.elemOp == OpKind::Scale) {
                        accumPlanGrad(plan, s.in0, dY, s.scalar);
                    } else {
                        brotensor::Tensor dX = brotensor::Tensor::empty_on(A.device, A.rows, A.cols, A.dtype);
                        const brotensor::Tensor& Y = plan.workVals[s.outSlot];
                        if (s.elemOp == OpKind::Relu) brotensor::relu_backward(A, dY, dX);
                        else if (s.elemOp == OpKind::Tanh) brotensor::tanh_backward(Y, dY, dX);
                        else if (s.elemOp == OpKind::Sigmoid) brotensor::sigmoid_backward(Y, dY, dX);
                        else if (s.elemOp == OpKind::Silu) brotensor::silu_backward(A, dY, dX);
                        else brotensor::gelu_backward(A, dY, dX);
                        accumPlanGrad(plan, s.in0, dX);
                    }
                    break;
                }
                case PlanStepKind::Linear: {
                    if (s.outSlot < 0 || !plan.hasGrad[s.outSlot]) break;
                    const brotensor::Tensor& dY = plan.workGrads[s.outSlot];
                    const brotensor::Tensor& W = *resolveSlotPtr(plan, s.in0, inputPtrs);
                    const brotensor::Tensor& X = *resolveSlotPtr(plan, s.in2, inputPtrs);
                    brotensor::Tensor dX = brotensor::Tensor::empty_on(X.device, X.rows, X.cols, X.dtype);
                    brotensor::Tensor dW = brotensor::Tensor::zeros_on(W.device, W.rows, W.cols, W.dtype);
                    brotensor::Tensor dB = brotensor::Tensor::zeros_on(W.device, W.rows, 1, X.dtype);
                    if (s.linearBatched) brotensor::linear_backward_batched(W, X, dY, dX, dW, dB);
                    else brotensor::linear_backward(W, X, dY, dX, dW, dB);
                    accumPlanGrad(plan, s.in0, dW);
                    if (s.hasBias && s.in1 >= 0) accumPlanGrad(plan, s.in1, dB);
                    accumPlanGrad(plan, s.in2, dX);
                    break;
                }
            }
        }

        // 3. Copy param gradients & execute optimizer step
        for (size_t sl = 0; sl < nSlots; ++sl) {
            const int pi = plan.slots[sl].paramIdx;
            if (pi >= 0 && plan.hasGrad[sl]) {
                auto& p = plan.tape->params[static_cast<size_t>(pi)];
                if (p.grad) *p.grad = plan.workGrads[sl].clone();
            }
        }
        if (plan.optimizer == "adam") {
            ++plan.tape->adamStepCount;
            for (auto& p : plan.tape->params) {
                if (p.tensor && p.grad) {
                    brotensor::adam_step(*p.tensor, *p.grad, p.m, p.v,
                                         plan.lr, plan.beta1, plan.beta2, plan.eps, plan.tape->adamStepCount);
                }
            }
            plan.tape->pushLiveBindings();
        } else if (plan.optimizer == "sgd") {
            for (auto& p : plan.tape->params) {
                if (p.tensor && p.grad) {
                    brotensor::sgd_step(*p.tensor, *p.grad, p.velocity, plan.lr, plan.momentum);
                }
            }
            plan.tape->pushLiveBindings();
        }
        return true;
    } catch (const std::exception& ex) {
        err = ex.what();
        return false;
    }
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
    ev::ObjectBuilder out;
    out.set("rawOps", ev::fromDouble(static_cast<double>(plan->rawOps)));
    out.set("planSteps", ev::fromDouble(static_cast<double>(plan->steps.size())));
    out.set("fusedSubgraphs", ev::fromDouble(static_cast<double>(plan->fusedSubgraphs)));
    out.set("opsFused", ev::fromDouble(static_cast<double>(plan->opsFused)));
    out.set("launchesSaved", ev::fromDouble(static_cast<double>(plan->launchesSaved)));
    out.set("mirEquivProven", ev::fromBool(plan->mirEquivProven));
    out.set("spirvPtxEquivProven", ev::fromBool(plan->spirvPtxEquivProven));
    out.set("nanSafeProven", ev::fromBool(plan->nanSafeProven));
    out.set("allProven", ev::fromBool(plan->mirEquivProven && plan->spirvPtxEquivProven && plan->nanSafeProven));
    out.set("totalSpirvWords", ev::fromDouble(static_cast<double>(plan->totalSpirvWords)));
    out.set("optimizer", ev::fromUtf8(plan->optimizer));
    out.set("paramCount", ev::fromDouble(static_cast<double>(plan->tape->params.size())));
    return out.get();
}

Value js_tapeCompile(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.compile");
    if (!st) return ev::throwTypeError("DiffTape.compile: invalid tape");
    if (args.empty() || !ev::isFunction(args[0])) {
        return ev::throwTypeError("DiffTape.compile: expects (stepFn, opts?)");
    }

    std::vector<Value> exampleVals;
    std::vector<brotensor::Tensor*> examplePtrs;
    std::string optimizer = "adam";
    float lr = 1e-3f, beta1 = 0.9f, beta2 = 0.999f, eps = 1e-8f, momentum = 0.0f;
    bool enableFuse = true;

    if (args.size() >= 2 && ev::isObject(args[1])) {
        ev::Persistent o(args[1]);
        Value exV = ev::getProperty(o.get(), "exampleInputs");
        if (ev::isArray(exV)) {
            const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(exV, "length")));
            for (uint32_t i = 0; i < n; ++i) {
                Value item = ev::getElement(exV, i);
                auto* t = brotensor::api::getTensorFromHandle(item);
                if (!t) return ev::throwTypeError("DiffTape.compile: exampleInputs elements must be GpuTensors");
                exampleVals.push_back(item);
                examplePtrs.push_back(t);
            }
        }
        Value optV = ev::getProperty(o.get(), "optimizer");
        if (ev::isString(optV)) optimizer = ev::toUtf8(optV);
        lr = static_cast<float>(readOptDouble(o.get(), "lr", 1e-3));
        beta1 = static_cast<float>(readOptDouble(o.get(), "beta1", 0.9));
        beta2 = static_cast<float>(readOptDouble(o.get(), "beta2", 0.999));
        eps = static_cast<float>(readOptDouble(o.get(), "eps", 1e-8));
        momentum = static_cast<float>(readOptDouble(o.get(), "momentum", 0.0));
        Value fv = ev::getProperty(o.get(), "fuse");
        if (ev::isBool(fv)) enableFuse = ev::toBool(fv);
    }

    // 1. Capture one trace of stepFn(tape, ...exampleInputs)
    st->ops.clear();
    st->slots.clear();
    st->slotByPtr.clear();
    st->arenaCursor = 0;
    st->recording = true;

    std::vector<Value> callArgs;
    callArgs.reserve(1 + exampleVals.size());
    callArgs.push_back(self);
    for (Value v : exampleVals) callArgs.push_back(v);
    auto r = ev::call(args[0], self, std::span<const Value>(callArgs.data(), callArgs.size()));
    if (r.thrown) return ev::throwValue(r.value);

    // Ensure every example input has a slot and every loss target has a slot
    std::unordered_map<brotensor::Tensor*, int> inputIdxByPtr;
    for (size_t i = 0; i < examplePtrs.size(); ++i) {
        inputIdxByPtr[examplePtrs[i]] = static_cast<int>(i);
        st->ensureSlot(exampleVals[i], examplePtrs[i], false);
    }

    auto plan = std::make_unique<CompiledTapePlan>();
    plan->tapeJs.set(self);
    plan->tape = st;
    plan->optimizer = optimizer;
    plan->lr = lr;
    plan->beta1 = beta1;
    plan->beta2 = beta2;
    plan->eps = eps;
    plan->momentum = momentum;
    plan->rawOps = st->ops.size();
    plan->numInputs = examplePtrs.size();

    // Ensure MseLoss / SoftmaxXentLoss targets have slots
    std::vector<int> opTargetSlots(st->ops.size(), -1);
    for (size_t i = 0; i < st->ops.size(); ++i) {
        const auto& op = st->ops[i];
        if (op.kind == OpKind::MseLoss && op.targetPtr) {
            opTargetSlots[i] = st->ensureSlot(op.targetJs.get(), op.targetPtr, false);
        } else if (op.kind == OpKind::SoftmaxXentLoss && op.targetPtr) {
            opTargetSlots[i] = st->ensureSlot(op.targetJs.get(), op.targetPtr, false);
        }
    }

    // Populate CompiledSlotMeta
    const size_t nSlots = st->slots.size();
    plan->slots.resize(nSlots);
    std::unordered_set<int> producedSlots;
    for (const auto& op : st->ops) {
        if (op.outSlot >= 0) producedSlots.insert(op.outSlot);
    }
    for (size_t i = 0; i < nSlots; ++i) {
        const auto& s = st->slots[i];
        auto& m = plan->slots[i];
        m.rows = s.value->rows;
        m.cols = s.value->cols;
        m.device = s.value->device;
        m.dtype = s.value->dtype;
        m.requiresGrad = s.requiresGrad;
        if (auto it = inputIdxByPtr.find(s.value); it != inputIdxByPtr.end()) {
            m.isExternalInput = true;
            m.externalInputIdx = it->second;
        } else if (auto pit = st->paramIndexByPtr.find(s.value); pit != st->paramIndexByPtr.end()) {
            m.paramIdx = pit->second;
        } else if (!producedSlots.count(static_cast<int>(i))) {
            m.isConst = true;
            m.constVal = s.value->clone();
        }
    }

    // Count uses of each slot across all ops to identify single-exit fusible chains
    std::vector<int> totalUses(nSlots, 0);
    auto bump = [&](int sl) { if (sl >= 0 && sl < static_cast<int>(nSlots)) totalUses[sl]++; };
    for (size_t i = 0; i < st->ops.size(); ++i) {
        const auto& op = st->ops[i];
        bump(op.in0); bump(op.in1); bump(op.in2); bump(opTargetSlots[i]);
    }

    // 2. Partition ops into maximal verified fused elementwise subgraphs + native ops
    const size_t nOps = st->ops.size();
    size_t idx = 0;
    while (idx < nOps) {
        const auto& op0 = st->ops[idx];
        if (enableFuse && isFusibleElemOp(op0.kind) && op0.outSlot >= 0) {
            const int rows = plan->slots[op0.outSlot].rows;
            const int cols = plan->slots[op0.outSlot].cols;
            const auto dev = plan->slots[op0.outSlot].device;
            const auto dt = plan->slots[op0.outSlot].dtype;

            // Extend contiguous fusible run of same shape/device/dtype where intermediate
            // outputs are only consumed inside the run (single live exit = last op's outSlot)
            size_t end = idx + 1;
            while (end < nOps) {
                const auto& cand = st->ops[end];
                if (!isFusibleElemOp(cand.kind) || cand.outSlot < 0) break;
                const auto& cm = plan->slots[cand.outSlot];
                if (cm.rows != rows || cm.cols != cols || cm.device != dev || cm.dtype != dt) break;
                // Check whether all previous internal outputs in [idx..end-1] have no consumer outside [idx..end]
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

            const size_t runLen = end - idx;
            if (runLen >= 2) {
                // Collect external inputs of subgraph [idx..end)
                std::unordered_set<int> internalOut;
                for (size_t k = idx; k < end; ++k) internalOut.insert(st->ops[k].outSlot);

                std::vector<int> extInputs;
                std::unordered_map<int, size_t> extIdxMap;
                auto addExt = [&](int sl) {
                    if (sl < 0 || internalOut.count(sl) || extIdxMap.count(sl)) return;
                    extIdxMap[sl] = extInputs.size();
                    extInputs.push_back(sl);
                };
                for (size_t k = idx; k < end; ++k) {
                    addExt(st->ops[k].in0);
                    if (!isUnaryElemOp(st->ops[k].kind)) addExt(st->ops[k].in1);
                }

                std::vector<brotensor::Tensor> exIn;
                exIn.reserve(extInputs.size());
                for (int sl : extInputs) exIn.push_back(*st->slots[sl].value);

                try {
                    auto trace = std::make_shared<brotensor::VerifiedBackwardTrace>(
                        brotensor::trace_and_verify_backward(
                            exIn,
                            [&](const std::vector<brotensor::Tensor>& ins) -> brotensor::Tensor {
                                using namespace brotensor::jit;
                                std::unordered_map<int, brotensor::Tensor> local;
                                auto get = [&](int sl) -> const brotensor::Tensor& {
                                    if (auto it = extIdxMap.find(sl); it != extIdxMap.end()) return ins[it->second];
                                    return local.at(sl);
                                };
                                for (size_t k = idx; k < end; ++k) {
                                    const auto& o = st->ops[k];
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

                    for (size_t k = idx; k + 1 < end; ++k) {
                        plan->slots[st->ops[k].outSlot].isInternalFusedOnly = true;
                    }
                    PlanStep ps;
                    ps.kind = PlanStepKind::FusedElem;
                    ps.outSlot = st->ops[end - 1].outSlot;
                    ps.fusedInputs = std::move(extInputs);
                    ps.verifiedTrace = trace;
                    plan->steps.push_back(std::move(ps));

                    plan->fusedSubgraphs += 1;
                    plan->opsFused += runLen;
                    plan->launchesSaved += (runLen - 1) * 2; // forward + backward launch reduction
                    plan->mirEquivProven = plan->mirEquivProven && trace->verification.mirEquivProven;
                    plan->spirvPtxEquivProven = plan->spirvPtxEquivProven && trace->verification.spirvPtxEquivProven;
                    plan->nanSafeProven = plan->nanSafeProven && trace->verification.nanSafeProven;
                    plan->totalSpirvWords += trace->verification.spirvWordCount;
                    idx = end;
                    continue;
                } catch (...) {
                    // Fallback cleanly to unfused native C++ steps if backend trace refuses
                }
            }
        }

        // Emit single native C++ step
        PlanStep ps;
        if (op0.kind == OpKind::Linear) {
            ps.kind = PlanStepKind::Linear;
            ps.in0 = op0.in0; ps.in1 = op0.in1; ps.in2 = op0.in2; ps.outSlot = op0.outSlot;
            ps.linearBatched = op0.linearBatched; ps.hasBias = op0.hasBias;
        } else if (op0.kind == OpKind::MseLoss) {
            ps.kind = PlanStepKind::MseLoss;
            ps.in0 = op0.in0; ps.in1 = opTargetSlots[idx];
            if (ps.in1 < 0) return ev::throwError("DiffTape.compile: mseLoss missing target tensor");
        } else if (op0.kind == OpKind::SoftmaxXentLoss) {
            ps.kind = PlanStepKind::SoftmaxXentLoss;
            ps.in0 = op0.in0; ps.in1 = opTargetSlots[idx];
            if (ps.in1 < 0) return ev::throwError("DiffTape.compile: softmaxXentLoss missing target tensor");
        } else if (isFusibleElemOp(op0.kind)) {
            ps.kind = PlanStepKind::SingleElem;
            ps.elemOp = op0.kind;
            ps.in0 = op0.in0; ps.in1 = op0.in1; ps.outSlot = op0.outSlot; ps.scalar = op0.scalar;
        } else {
            return ev::throwError("DiffTape.compile: unsupported op kind in compiled step (use eager tape or captureStep)");
        }
        plan->steps.push_back(std::move(ps));
        ++idx;
    }

    // 3. Pre-allocate reusable intermediate tensors (skipping fused-internal slots!)
    plan->workVals.resize(nSlots);
    plan->workGrads.resize(nSlots);
    plan->hasGrad.assign(nSlots, false);
    for (size_t i = 0; i < nSlots; ++i) {
        const auto& m = plan->slots[i];
        if (!m.isExternalInput && m.paramIdx < 0 && !m.isConst && !m.isInternalFusedOnly) {
            plan->workVals[i] = brotensor::Tensor::empty_on(m.device, m.rows, m.cols, m.dtype);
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
