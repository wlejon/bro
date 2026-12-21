// Executor for `CompiledTapeStep` plans built by `DiffTape.compile`
// (host_diff_tape_compile.cpp): resolves slot tensors, runs the forward pass
// (fused verified elementwise traces, native linear/elementwise/loss ops), the
// reverse pass, then writes param gradients and applies the plan's optimizer.

#include "bronze_host/host_diff_tape_compile_plan.h"

#include <brotensor/ops.h>

#include <exception>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

std::string describeShape(const TensorShapeMeta& m) {
    return "(" + std::to_string(m.rows) + "x" + std::to_string(m.cols) + " " +
           brotensor::dtype_name(m.dtype) + " on " + brotensor::device_name(m.device) + ")";
}

TensorShapeMeta shapeOf(const brotensor::Tensor& t) {
    TensorShapeMeta m;
    m.rows = t.rows;
    m.cols = t.cols;
    m.device = t.device;
    m.dtype = t.dtype;
    return m;
}

bool sameShape(const TensorShapeMeta& a, const TensorShapeMeta& b) {
    return a.rows == b.rows && a.cols == b.cols && a.device == b.device && a.dtype == b.dtype;
}

namespace {

// Fills plan.slotPtrs for this step; live tensors are re-read from their JS
// handles and must still match the shape they had at compile time.
bool resolveSlots(CompiledTapePlan& plan, const std::vector<brotensor::Tensor*>& inputPtrs, std::string& err) {
    const size_t n = plan.slots.size();
    plan.slotPtrs.assign(n, nullptr);
    for (size_t i = 0; i < n; ++i) {
        const auto& meta = plan.slots[i];
        if (meta.isExternalInput) {
            plan.slotPtrs[i] = inputPtrs[static_cast<size_t>(meta.externalInputIdx)];
        } else if (meta.paramIdx >= 0) {
            plan.slotPtrs[i] = plan.tape->params[static_cast<size_t>(meta.paramIdx)].tensor;
        } else if (meta.isLive) {
            brotensor::Tensor* t = brotensor::api::getTensorFromHandle(meta.liveJs.get());
            if (!t) {
                err = "captured tensor for slot " + std::to_string(i) + " is no longer a GpuTensor";
                return false;
            }
            if (!sameShape(shapeOf(*t), meta.shape)) {
                err = "captured tensor changed shape since compile: expected " + describeShape(meta.shape) +
                      ", got " + describeShape(shapeOf(*t));
                return false;
            }
            plan.slotPtrs[i] = t;
        } else {
            plan.slotPtrs[i] = &plan.workVals[i];
        }
    }
    return true;
}

void copyInto(brotensor::Tensor& dst, const brotensor::Tensor& src) {
    if (!dst.data || dst.device != src.device || dst.rows != src.rows || dst.cols != src.cols ||
        dst.dtype != src.dtype) {
        dst = src.clone();
    } else {
        brotensor::cast(src, dst, src.dtype);
    }
}

void accumPlanGrad(CompiledTapePlan& plan, int slot, const brotensor::Tensor& contrib, float alpha = 1.0f) {
    if (slot < 0 || slot >= static_cast<int>(plan.slots.size()) || !plan.slots[slot].requiresGrad) return;
    if (!plan.hasGrad[slot]) {
        copyInto(plan.workGrads[slot], contrib);
        if (alpha != 1.0f) brotensor::scale_inplace(plan.workGrads[slot], alpha);
        plan.hasGrad[slot] = true;
    } else {
        brotensor::axpby_inplace(plan.workGrads[slot], contrib, 1.0f, alpha);
    }
}

void runForward(CompiledTapePlan& plan, double& lossOut) {
    auto at = [&](int sl) -> brotensor::Tensor& { return *plan.slotPtrs[static_cast<size_t>(sl)]; };
    for (size_t si = 0; si < plan.steps.size(); ++si) {
        PlanStep& s = plan.steps[si];
        switch (s.kind) {
            case PlanStepKind::FusedElem: {
                std::vector<brotensor::Tensor> primals;
                primals.reserve(s.fusedInputs.size());
                for (int sl : s.fusedInputs) primals.push_back(at(sl));
                plan.workVals[s.outSlot] = s.verifiedTrace->execute_forward(primals);
                break;
            }
            case PlanStepKind::SingleElem: {
                const brotensor::Tensor& A = at(s.in0);
                brotensor::Tensor& out = plan.workVals[s.outSlot];
                switch (s.elemOp) {
                    case OpKind::Relu: brotensor::relu_forward(A, out); break;
                    case OpKind::Tanh: brotensor::tanh_forward(A, out); break;
                    case OpKind::Sigmoid: brotensor::sigmoid_forward(A, out); break;
                    case OpKind::Silu: brotensor::silu_forward(A, out); break;
                    case OpKind::Gelu: brotensor::gelu_forward(A, out); break;
                    case OpKind::Add:
                        copyInto(out, A);
                        brotensor::add_inplace(out, at(s.in1));
                        break;
                    case OpKind::Sub:
                        copyInto(out, A);
                        brotensor::axpby_inplace(out, at(s.in1), 1.0f, -1.0f);
                        break;
                    case OpKind::Mul:
                        copyInto(out, A);
                        brotensor::mul_inplace(out, at(s.in1));
                        break;
                    case OpKind::Scale:
                        copyInto(out, A);
                        brotensor::scale_inplace(out, s.scalar);
                        break;
                    default: break;
                }
                break;
            }
            case PlanStepKind::Linear: {
                const brotensor::Tensor& W = at(s.in0);
                const brotensor::Tensor& X = at(s.in2);
                const brotensor::Tensor& bRef = s.hasBias ? at(s.in1) : s.scratch3;
                if (s.linearBatched) brotensor::linear_forward_batched(W, bRef, X, plan.workVals[s.outSlot]);
                else brotensor::linear_forward(W, bRef, X, plan.workVals[s.outSlot]);
                break;
            }
            case PlanStepKind::MseLoss: {
                lossOut += static_cast<double>(brotensor::mse_vec_forward(at(s.in0), at(s.in1)));
                break;
            }
            case PlanStepKind::SoftmaxXentLoss: {
                const brotensor::Tensor& logits = at(s.in0);
                const brotensor::Tensor& tgt = at(s.in1);
                if (logits.rows > 1 && logits.cols > 1) {
                    const int B = logits.rows;
                    brotensor::softmax_xent_fused_batched(logits, tgt, nullptr,
                                                          static_cast<const int*>(s.scratch2.data), 1,
                                                          s.scratch1, s.scratch0, s.scratch3);
                    s.scratch3.copy_to_host_raw(s.hostLossScratch.data(),
                                                s.hostLossScratch.size() * sizeof(float));
                    double sum = 0.0;
                    for (float v : s.hostLossScratch) sum += static_cast<double>(v);
                    lossOut += static_cast<double>(static_cast<float>(sum / static_cast<double>(B)));
                    brotensor::scale_inplace(s.scratch0, 1.0f / static_cast<float>(B));
                } else {
                    lossOut += static_cast<double>(brotensor::softmax_xent_fused(logits, tgt, nullptr,
                                                                                 s.scratch1, s.scratch0));
                }
                break;
            }
        }
    }
}

void runBackward(CompiledTapePlan& plan) {
    auto at = [&](int sl) -> brotensor::Tensor& { return *plan.slotPtrs[static_cast<size_t>(sl)]; };
    const float ls = plan.tape->lossScale;
    for (int si = static_cast<int>(plan.steps.size()) - 1; si >= 0; --si) {
        PlanStep& s = plan.steps[static_cast<size_t>(si)];
        switch (s.kind) {
            case PlanStepKind::MseLoss: {
                if (!plan.slots[s.in0].requiresGrad) break;
                brotensor::mse_vec_backward(at(s.in0), at(s.in1), s.scratch0);
                accumPlanGrad(plan, s.in0, s.scratch0, ls);
                break;
            }
            case PlanStepKind::SoftmaxXentLoss: {
                if (plan.slots[s.in0].requiresGrad) accumPlanGrad(plan, s.in0, s.scratch0, ls);
                break;
            }
            case PlanStepKind::FusedElem: {
                if (s.outSlot < 0 || !plan.hasGrad[s.outSlot]) break;
                std::vector<brotensor::Tensor> primals;
                primals.reserve(s.fusedInputs.size());
                for (int sl : s.fusedInputs) primals.push_back(at(sl));
                std::vector<brotensor::Tensor> grads = s.verifiedTrace->execute(primals, plan.workGrads[s.outSlot]);
                for (size_t i = 0; i < s.fusedInputs.size() && i < grads.size(); ++i) {
                    accumPlanGrad(plan, s.fusedInputs[i], grads[i]);
                }
                break;
            }
            case PlanStepKind::SingleElem: {
                if (s.outSlot < 0 || !plan.hasGrad[s.outSlot]) break;
                const brotensor::Tensor& dY = plan.workGrads[s.outSlot];
                const brotensor::Tensor& A = at(s.in0);
                if (s.elemOp == OpKind::Add) {
                    accumPlanGrad(plan, s.in0, dY);
                    accumPlanGrad(plan, s.in1, dY);
                } else if (s.elemOp == OpKind::Sub) {
                    accumPlanGrad(plan, s.in0, dY);
                    accumPlanGrad(plan, s.in1, dY, -1.0f);
                } else if (s.elemOp == OpKind::Mul) {
                    if (plan.slots[s.in0].requiresGrad) {
                        copyInto(s.scratch0, dY);
                        brotensor::mul_inplace(s.scratch0, at(s.in1));
                        accumPlanGrad(plan, s.in0, s.scratch0);
                    }
                    if (plan.slots[s.in1].requiresGrad) {
                        copyInto(s.scratch1, dY);
                        brotensor::mul_inplace(s.scratch1, A);
                        accumPlanGrad(plan, s.in1, s.scratch1);
                    }
                } else if (s.elemOp == OpKind::Scale) {
                    accumPlanGrad(plan, s.in0, dY, s.scalar);
                } else {
                    const brotensor::Tensor& Y = plan.workVals[s.outSlot];
                    if (s.elemOp == OpKind::Relu) brotensor::relu_backward(A, dY, s.scratch0);
                    else if (s.elemOp == OpKind::Tanh) brotensor::tanh_backward(Y, dY, s.scratch0);
                    else if (s.elemOp == OpKind::Sigmoid) brotensor::sigmoid_backward(Y, dY, s.scratch0);
                    else if (s.elemOp == OpKind::Silu) brotensor::silu_backward(A, dY, s.scratch0);
                    else brotensor::gelu_backward(A, dY, s.scratch0);
                    accumPlanGrad(plan, s.in0, s.scratch0);
                }
                break;
            }
            case PlanStepKind::Linear: {
                if (s.outSlot < 0 || !plan.hasGrad[s.outSlot]) break;
                const brotensor::Tensor& dY = plan.workGrads[s.outSlot];
                const brotensor::Tensor& W = at(s.in0);
                const brotensor::Tensor& X = at(s.in2);
                s.scratch1.zero();
                s.scratch2.zero();
                if (s.linearBatched) brotensor::linear_backward_batched(W, X, dY, s.scratch0, s.scratch1, s.scratch2);
                else brotensor::linear_backward(W, X, dY, s.scratch0, s.scratch1, s.scratch2);
                accumPlanGrad(plan, s.in0, s.scratch1);
                if (s.hasBias && s.in1 >= 0) accumPlanGrad(plan, s.in1, s.scratch2);
                accumPlanGrad(plan, s.in2, s.scratch0);
                break;
            }
        }
    }
}

// Matches eager `backward()` + `adamStep()`/`sgdStep()`: every param gradient
// is zeroed, the ones this plan reached are overwritten, then every param is
// stepped (a param with no gradient this step still moves on Adam momentum).
// Knob gradients are zeroed as eager backward() does, but knobs are not stepped.
void applyOptimizer(CompiledTapePlan& plan) {
    DiffTapeState& tape = *plan.tape;
    tape.zeroGrads();
    for (size_t sl = 0; sl < plan.slots.size(); ++sl) {
        const int pi = plan.slots[sl].paramIdx;
        if (pi >= 0 && plan.hasGrad[sl]) {
            auto& p = tape.params[static_cast<size_t>(pi)];
            if (p.grad) copyInto(*p.grad, plan.workGrads[sl]);
        }
    }
    if (plan.optimizer == "adam") {
        ++tape.adamStepCount;
        for (auto& p : tape.params) {
            if (p.tensor && p.grad) {
                brotensor::adam_step(*p.tensor, *p.grad, p.m, p.v,
                                     plan.lr, plan.beta1, plan.beta2, plan.eps, tape.adamStepCount);
            }
        }
        tape.pushLiveBindings();
    } else if (plan.optimizer == "sgd") {
        for (auto& p : tape.params) {
            if (p.tensor && p.grad) brotensor::sgd_step(*p.tensor, *p.grad, p.velocity, plan.lr, plan.momentum);
        }
        tape.pushLiveBindings();
    }
}

} // namespace

bool executeCompiledStep(CompiledTapePlan& plan,
                         const std::vector<brotensor::Tensor*>& inputPtrs,
                         double& lossOut,
                         std::string& err) {
    try {
        if (!resolveSlots(plan, inputPtrs, err)) return false;
        for (size_t i = 0; i < plan.slots.size(); ++i) plan.hasGrad[i] = false;
        lossOut = 0.0;
        runForward(plan, lossOut);
        runBackward(plan);
        applyOptimizer(plan);
        return true;
    } catch (const std::exception& ex) {
        err = ex.what();
        return false;
    }
}

} // namespace bro::bronze_host::diff_tape_detail
