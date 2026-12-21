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

const brotensor::Tensor* materializeLoraBaseInto(const brotensor::Tensor& Wbase, PlanStep& s) {
    if (Wbase.dtype == brotensor::Dtype::FP32) return &Wbase;
    if (Wbase.dtype == brotensor::Dtype::FP16 || Wbase.dtype == brotensor::Dtype::BF16) {
        brotensor::cast(Wbase, s.extraScratch[10], brotensor::Dtype::FP32);
        return &s.extraScratch[10];
    }
    if (static_cast<int>(Wbase.dtype) >= 10) {
        brotensor::dequant_gguf_to_fp16(Wbase, s.extraScratch[11]);
        brotensor::cast(s.extraScratch[11], s.extraScratch[10], brotensor::Dtype::FP32);
        return &s.extraScratch[10];
    }
    throw std::runtime_error("CompiledTapeStep: unsupported base weight dtype for loraLinear");
}

void runForward(CompiledTapePlan& plan, double& lossOut) {
    auto at = [&](int sl) -> brotensor::Tensor& { return *plan.slotPtrs[static_cast<size_t>(sl)]; };
    for (size_t si = 0; si < plan.steps.size(); ++si) {
        PlanStep& s = plan.steps[si];
        switch (s.kind) {
            case PlanStepKind::FusedElem: {
                for (size_t i = 0; i < s.fusedInputs.size(); ++i) {
                    s.fusedPrimalsScratch[i] = &at(s.fusedInputs[i]);
                }
                s.verifiedTrace->execute_forward_into(s.fusedPrimalsScratch, plan.workVals[s.outSlot]);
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
            case PlanStepKind::RmsNorm: {
                brotensor::rms_norm_forward(at(s.in0), at(s.in1), s.scalar, plan.workVals[s.outSlot]);
                break;
            }
            case PlanStepKind::LayerNorm: {
                brotensor::layernorm_forward_batched_with_caches(
                    at(s.in0), at(s.in1), at(s.in2), plan.workVals[s.outSlot],
                    s.scratch0, s.scratch1, s.scratch2, s.scalar);
                break;
            }
            case PlanStepKind::LoraLinear: {
                const brotensor::Tensor* Wf = materializeLoraBaseInto(at(s.in0), s);
                const brotensor::Tensor& X = at(s.in2);
                const brotensor::Tensor& bRef = s.hasBias ? at(s.in1) : s.extraScratch[1];
                brotensor::Tensor& Y = plan.workVals[s.outSlot];
                brotensor::linear_forward_batched(*Wf, bRef, X, Y);
                brotensor::linear_forward_batched(at(s.in3), s.extraScratch[0], X, s.scratch0);
                brotensor::linear_forward_batched(at(s.in4), s.extraScratch[1], s.scratch0, s.scratch1);
                brotensor::axpby_inplace(Y, s.scratch1, 1.0f, s.scalar);
                break;
            }
            case PlanStepKind::KernelStep: {
                auto& kd = *s.kernelData;
                for (size_t i = 0; i < kd.kernelArgs.size(); ++i) {
                    const auto& sp = kd.kernelArgs[i];
                    kd.fwdItems[i] = KernelDispatchItem{};
                    if (sp.isTensor) kd.fwdItems[i].tensor = &at(sp.slot);
                    else kd.fwdItems[i].scalarArg = sp.scalarArg;
                }
                std::string kerr;
                if (!dispatchCompiledKernelOnTensors(*kd.fwdKernel, kd.gridShape, kd.fwdItems, false, &kerr)) {
                    throw std::runtime_error("kernel forward dispatch failed: " + kerr);
                }
                break;
            }
            case PlanStepKind::KernelLoss: {
                auto& kd = *s.kernelData;
                kd.lossSumBuf.zero();
                for (size_t i = 0; i < kd.kernelArgs.size(); ++i) {
                    const auto& sp = kd.kernelArgs[i];
                    kd.fwdItems[i] = KernelDispatchItem{};
                    if (sp.isTensor) kd.fwdItems[i].tensor = &at(sp.slot);
                    else kd.fwdItems[i].scalarArg = sp.scalarArg;
                }
                kd.fwdItems[kd.kernelArgs.size()] = KernelDispatchItem{};
                kd.fwdItems[kd.kernelArgs.size()].tensor = &kd.lossSumBuf;
                std::string kerr;
                if (!dispatchCompiledKernelOnTensors(*kd.fwdKernel, kd.gridShape, kd.fwdItems, false, &kerr)) {
                    throw std::runtime_error("kernelLoss forward dispatch failed: " + kerr);
                }
                float lv = 0.0f;
                kd.lossSumBuf.copy_to_host_raw(&lv, sizeof(lv));
                lossOut += static_cast<double>(lv);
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
            case PlanStepKind::CharbonnierLoss: {
                double l = 0.0;
                std::string kerr;
                if (!evalCharbonnierLossInto(at(s.in0), at(s.in1), s.scalar, s.scratch0, s.scratch1, l, &kerr)) {
                    throw std::runtime_error("charbonnierLoss: " + kerr);
                }
                lossOut += l;
                break;
            }
            case PlanStepKind::MaskedMseLoss: {
                double l = 0.0;
                std::string kerr;
                if (!evalMaskedMseLossInto(at(s.in0), at(s.in1), at(s.in2), s.intParam,
                                           s.scratch0, s.scratch1, l, &kerr)) {
                    throw std::runtime_error("maskedMseLoss: " + kerr);
                }
                lossOut += l;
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
            case PlanStepKind::KernelStep:
            case PlanStepKind::KernelLoss: {
                auto& kd = *s.kernelData;
                kd.hasKnobGradsThisStep = false;
                if (!kd.vjpKernel) break;
                if (s.kind == PlanStepKind::KernelStep) {
                    bool anyOutGrad = false;
                    for (const auto& sp : kd.kernelArgs) {
                        if (sp.isTensor && sp.isWriteStore && sp.slot >= 0 && plan.hasGrad[static_cast<size_t>(sp.slot)]) {
                            anyOutGrad = true;
                            break;
                        }
                    }
                    if (!anyOutGrad) break;
                }

                size_t cursor = 0;
                size_t zeroIdx = 0;
                for (const auto& sp : kd.kernelArgs) {
                    kd.vjpItems[cursor] = KernelDispatchItem{};
                    if (sp.isTensor) {
                        if (s.kind == PlanStepKind::KernelStep && sp.isWriteStore) {
                            if (plan.hasGrad[static_cast<size_t>(sp.slot)]) {
                                kd.vjpItems[cursor].tensor = &plan.workGrads[static_cast<size_t>(sp.slot)];
                            } else {
                                kd.vjpItems[cursor].tensor = &kd.zeroCotangents[zeroIdx];
                            }
                            ++zeroIdx;
                        } else {
                            kd.vjpItems[cursor].tensor = &at(sp.slot);
                        }
                    } else {
                        kd.vjpItems[cursor].scalarArg = sp.scalarArg;
                    }
                    ++cursor;
                }
                if (s.kind == PlanStepKind::KernelLoss) {
                    kd.vjpItems[cursor] = KernelDispatchItem{};
                    kd.vjpItems[cursor].scalarArg = brokernel::KernelArg(ls);
                    ++cursor;
                }
                for (size_t di = 0; di < kd.dStoreBufs.size(); ++di) {
                    kd.dStoreBufs[di].zero();
                    kd.vjpItems[cursor] = KernelDispatchItem{};
                    kd.vjpItems[cursor].tensor = &kd.dStoreBufs[di];
                    ++cursor;
                }
                const bool hasKnobs = !kd.knobLocalIndices.empty();
                if (hasKnobs) {
                    kd.dKnobsBuf.zero();
                    kd.vjpItems[cursor] = KernelDispatchItem{};
                    kd.vjpItems[cursor].tensor = &kd.dKnobsBuf;
                    ++cursor;
                }
                std::string kerr;
                if (!dispatchCompiledKernelOnTensors(*kd.vjpKernel, kd.gridShape, kd.vjpItems, false, &kerr)) {
                    throw std::runtime_error("kernel VJP dispatch failed: " + kerr);
                }
                for (size_t di = 0; di < kd.diffStoreSlots.size(); ++di) {
                    accumPlanGrad(plan, kd.diffStoreSlots[di], kd.dStoreBufs[di]);
                }
                if (hasKnobs && kd.knobGroupIndex >= 0) {
                    kd.hasKnobGradsThisStep = true;
                }
                break;
            }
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
            case PlanStepKind::CharbonnierLoss:
            case PlanStepKind::MaskedMseLoss: {
                if (s.in0 >= 0 && plan.slots[s.in0].requiresGrad) accumPlanGrad(plan, s.in0, s.scratch0, ls);
                if (s.in1 >= 0 && plan.slots[s.in1].requiresGrad) accumPlanGrad(plan, s.in1, s.scratch0, -ls);
                break;
            }
            case PlanStepKind::FusedElem: {
                if (s.outSlot < 0 || !plan.hasGrad[s.outSlot]) break;
                for (size_t i = 0; i < s.fusedInputs.size(); ++i) {
                    s.fusedPrimalsScratch[i] = &at(s.fusedInputs[i]);
                }
                s.verifiedTrace->execute_into(s.fusedPrimalsScratch, plan.workGrads[s.outSlot], s.fusedGradScratch);
                for (size_t i = 0; i < s.fusedInputs.size() && i < s.fusedGradScratch.size(); ++i) {
                    accumPlanGrad(plan, s.fusedInputs[i], s.fusedGradScratch[i]);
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
            case PlanStepKind::RmsNorm: {
                if (s.outSlot < 0 || !plan.hasGrad[s.outSlot]) break;
                s.scratch1.zero();
                brotensor::rms_norm_backward(at(s.in0), at(s.in1), plan.workGrads[s.outSlot],
                                             s.scalar, s.scratch0, s.scratch1);
                accumPlanGrad(plan, s.in0, s.scratch0);
                accumPlanGrad(plan, s.in1, s.scratch1);
                break;
            }
            case PlanStepKind::LayerNorm: {
                if (s.outSlot < 0 || !plan.hasGrad[s.outSlot]) break;
                s.extraScratch[0].zero();
                s.extraScratch[1].zero();
                brotensor::layernorm_backward_batched_with_caches(
                    plan.workGrads[s.outSlot], s.scratch0, at(s.in1), s.scratch2,
                    s.scratch3, s.extraScratch[0], s.extraScratch[1]);
                accumPlanGrad(plan, s.in0, s.scratch3);
                accumPlanGrad(plan, s.in1, s.extraScratch[0]);
                accumPlanGrad(plan, s.in2, s.extraScratch[1]);
                break;
            }
            case PlanStepKind::LoraLinear: {
                if (s.outSlot < 0 || !plan.hasGrad[s.outSlot]) break;
                const brotensor::Tensor& dY = plan.workGrads[s.outSlot];
                const brotensor::Tensor* Wf = materializeLoraBaseInto(at(s.in0), s);
                const brotensor::Tensor& X = at(s.in2);
                const brotensor::Tensor& A = at(s.in3);
                const brotensor::Tensor& B = at(s.in4);
                const bool needW = plan.slots[static_cast<size_t>(s.in0)].requiresGrad;
                const bool needBias = (s.hasBias && s.in1 >= 0 && plan.slots[static_cast<size_t>(s.in1)].requiresGrad);
                const bool needX = plan.slots[static_cast<size_t>(s.in2)].requiresGrad;
                const bool needA = plan.slots[static_cast<size_t>(s.in3)].requiresGrad;
                const bool needB = plan.slots[static_cast<size_t>(s.in4)].requiresGrad;

                if (needW) {
                    s.extraScratch[6].zero();
                    auto& dBtmp = needBias ? s.extraScratch[7] : s.extraScratch[13];
                    dBtmp.zero();
                    brotensor::linear_backward_batched(*Wf, X, dY, s.scratch2, s.extraScratch[6], dBtmp);
                    accumPlanGrad(plan, s.in0, s.extraScratch[6]);
                    if (needBias) accumPlanGrad(plan, s.in1, dBtmp);
                } else {
                    if (needX) brotensor::matmul(dY, *Wf, s.scratch2);
                    if (needBias) {
                        s.extraScratch[9].rows = 1;
                        s.extraScratch[9].cols = dY.cols;
                        brotensor::matmul(s.extraScratch[8], dY, s.extraScratch[9]);
                        s.extraScratch[9].rows = dY.cols;
                        s.extraScratch[9].cols = 1;
                        accumPlanGrad(plan, s.in1, s.extraScratch[9]);
                    }
                }

                copyInto(s.extraScratch[2], dY);
                if (s.scalar != 1.0f) brotensor::scale_inplace(s.extraScratch[2], s.scalar);
                s.extraScratch[4].zero();
                s.extraScratch[13].zero();
                brotensor::linear_backward_batched(B, s.scratch0, s.extraScratch[2],
                                                   s.scratch3, s.extraScratch[4], s.extraScratch[13]);
                if (needB) accumPlanGrad(plan, s.in4, s.extraScratch[4]);

                s.extraScratch[3].zero();
                s.extraScratch[12].zero();
                brotensor::linear_backward_batched(A, X, s.scratch3,
                                                   s.extraScratch[5], s.extraScratch[3], s.extraScratch[12]);
                if (needA) accumPlanGrad(plan, s.in3, s.extraScratch[3]);
                if (needX) {
                    brotensor::add_inplace(s.scratch2, s.extraScratch[5]);
                    accumPlanGrad(plan, s.in2, s.scratch2);
                }
                break;
            }
        }
    }
}

// Matches eager `backward()` + `adamStep()`/`sgdStep()`: every param and knob
// gradient is zeroed, the ones this plan reached are written, then every tape
// param and `@knob` group is stepped.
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
    bool anyKnobGrads = false;
    for (const auto& s : plan.steps) {
        if (s.kernelData && s.kernelData->hasKnobGradsThisStep) {
            anyKnobGrads = true;
            break;
        }
    }
    if (anyKnobGrads) {
        for (auto& s : plan.steps) {
            if (!s.kernelData || !s.kernelData->hasKnobGradsThisStep) continue;
            auto& kd = *s.kernelData;
            if (kd.knobGroupIndex < 0 || kd.knobGroupIndex >= static_cast<int>(tape.knobGroups.size())) continue;
            brotensor::sync(kd.dKnobsBuf.device);
            kd.dKnobsBuf.copy_to_host_raw(kd.hostKnobsScratch.data(), kd.hostKnobsScratch.size() * sizeof(float));
            KnobGroup& kg = tape.knobGroups[static_cast<size_t>(kd.knobGroupIndex)];
            uint32_t cursor = 0;
            for (size_t ki = 0; ki < kd.knobLocalIndices.size(); ++ki) {
                const uint32_t dim = (ki < kd.knobDims.size() && kd.knobDims[ki] >= 1u) ? kd.knobDims[ki] : 1u;
                const int localIdx = kd.knobLocalIndices[ki];
                if (localIdx >= 0 && localIdx < static_cast<int>(kg.offsets.size())) {
                    const uint32_t off = kg.offsets[static_cast<size_t>(localIdx)];
                    for (uint32_t c = 0; c < dim && (cursor + c) < kd.hostKnobsScratch.size() &&
                                         (off + c) < kg.grads.size();
                         ++c) {
                        kg.grads[off + c] += kd.hostKnobsScratch[cursor + c];
                    }
                }
                cursor += dim;
            }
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
        std::string kerr;
        if (!tape.stepKnobsAdam(plan.lr, plan.beta1, plan.beta2, plan.eps, &kerr)) {
            throw std::runtime_error("failed updating @knobs: " + kerr);
        }
        tape.pushLiveBindings();
    } else if (plan.optimizer == "sgd") {
        for (auto& p : tape.params) {
            if (p.tensor && p.grad) brotensor::sgd_step(*p.tensor, *p.grad, p.velocity, plan.lr, plan.momentum);
        }
        std::string kerr;
        if (!tape.stepKnobsSgd(plan.lr, plan.momentum, &kerr)) {
            throw std::runtime_error("failed updating @knobs: " + kerr);
        }
        tape.pushLiveBindings();
    }
}

void trackBufferStability(CompiledTapePlan& plan) {
    for (size_t i = 0; i < plan.workVals.size() && i < plan.expectedWorkValPtrs.size(); ++i) {
        if (plan.expectedWorkValPtrs[i] != nullptr && plan.workVals[i].data != plan.expectedWorkValPtrs[i]) {
            ++plan.bufferReallocs;
            plan.expectedWorkValPtrs[i] = plan.workVals[i].data;
        }
        if (plan.expectedWorkGradPtrs[i] != nullptr && plan.workGrads[i].data != plan.expectedWorkGradPtrs[i]) {
            ++plan.bufferReallocs;
            plan.expectedWorkGradPtrs[i] = plan.workGrads[i].data;
        }
    }
    for (size_t si = 0; si < plan.steps.size() && si < plan.expectedFusedGradPtrs.size(); ++si) {
        const auto& fg = plan.steps[si].fusedGradScratch;
        auto& exp = plan.expectedFusedGradPtrs[si];
        for (size_t j = 0; j < fg.size() && j < exp.size(); ++j) {
            if (exp[j] != nullptr && fg[j].data != exp[j]) {
                ++plan.bufferReallocs;
                exp[j] = fg[j].data;
            }
        }
    }
    for (size_t si = 0; si < plan.steps.size() && si < plan.expectedStepScratchPtrs.size(); ++si) {
        const auto& ps = plan.steps[si];
        auto& exp = plan.expectedStepScratchPtrs[si];
        size_t idx = 0;
        auto checkPtr = [&](void* cur) {
            if (idx < exp.size()) {
                if (exp[idx] != nullptr && cur != exp[idx]) {
                    ++plan.bufferReallocs;
                    exp[idx] = cur;
                }
                ++idx;
            }
        };
        checkPtr(ps.scratch0.data);
        checkPtr(ps.scratch1.data);
        checkPtr(ps.scratch2.data);
        checkPtr(ps.scratch3.data);
        for (const auto& ex : ps.extraScratch) checkPtr(ex.data);
        if (ps.kernelData) {
            const auto& kd = *ps.kernelData;
            checkPtr(kd.lossSumBuf.data);
            checkPtr(kd.dKnobsBuf.data);
            for (const auto& db : kd.dStoreBufs) checkPtr(db.data);
            for (const auto& zc : kd.zeroCotangents) checkPtr(zc.data);
        }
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
        trackBufferStability(plan);
        return true;
    } catch (const std::exception& ex) {
        err = ex.what();
        return false;
    }
}

} // namespace bro::bronze_host::diff_tape_detail
