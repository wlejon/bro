// Unified On-Device LoRA / QLoRA & Checkpointed Transformer Block for DiffTape:
//   - tape.createLoraAdapter(inDim, outDim, rank, opts?)
//   - tape.loraLinear(Wbase, biasOrNull, loraA, loraB, X, opts?)
//   - tape.loraConv2d(X, Wbase, biasOrNull, loraA, loraB, opts)
//   - tape.loraTransformerBlock(X, params, opts)   [with O(1)-memory activation checkpointing]
//
// Runs natively on the active brotensor GPU/CPU backend (Vulkan, Metal, CUDA, CPU).
// Frozen base weights (FP32, FP16, BF16, or GGUF quantized Q4_K/Q8_0/etc.) NEVER allocate
// gradient buffers unless explicitly registered as trainable parameters.

#include "bronze_host/host_diff_tape_internal.h"
#include "embed/embed_object_builder.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

brotensor::Tensor* optTapeTensor(Value v, const char* fnName) {
    if (ev::isNull(v) || ev::isUndefined(v)) return nullptr;
    return requireTapeTensor(v, fnName);
}

// Returns &Wbase with zero copies when already FP32; casts FP16/BF16 or dequantizes
// GGUF quantized weights (Q4_0/Q5_0/Q8_0/Q4_K/Q5_K/Q6_K) into `scratch` on the same device.
const brotensor::Tensor* materializeBaseFp32(const brotensor::Tensor& Wbase, brotensor::Tensor& scratch) {
    if (Wbase.dtype == brotensor::Dtype::FP32) return &Wbase;
    if (Wbase.dtype == brotensor::Dtype::FP16 || Wbase.dtype == brotensor::Dtype::BF16) {
        scratch = brotensor::Tensor::empty_on(Wbase.device, Wbase.rows, Wbase.cols, brotensor::Dtype::FP32);
        brotensor::cast(Wbase, scratch, brotensor::Dtype::FP32);
        return &scratch;
    }
    if (static_cast<int>(Wbase.dtype) >= 10) {
        auto fp16 = brotensor::Tensor::empty_on(Wbase.device, Wbase.rows, Wbase.cols, brotensor::Dtype::FP16);
        brotensor::dequant_gguf_to_fp16(Wbase, fp16);
        scratch = brotensor::Tensor::empty_on(Wbase.device, Wbase.rows, Wbase.cols, brotensor::Dtype::FP32);
        brotensor::cast(fp16, scratch, brotensor::Dtype::FP32);
        return &scratch;
    }
    throw std::runtime_error("unsupported base weight dtype for LoRA");
}

// Compute Y = X @ Wbase^T + b + scale * ((X @ A^T) @ B^T) on GPU/CPU (no tape side-effects).
// Shapes: Wbase (out, in), bias (out, 1) or null, A (r, in) or null, B (out, r) or null, X (M, in).
void loraLinearForwardImpl(const brotensor::Tensor& Wbase, const brotensor::Tensor* bias,
                           const brotensor::Tensor* loraA, const brotensor::Tensor* loraB,
                           float scale, const brotensor::Tensor& X,
                           brotensor::Tensor& Y, brotensor::Tensor* outH) {
    brotensor::Tensor wScratch;
    const brotensor::Tensor* Wf = materializeBaseFp32(Wbase, wScratch);
    brotensor::Tensor zeroBias;
    const brotensor::Tensor* bUse = bias;
    if (!bUse) {
        zeroBias = brotensor::Tensor::zeros_on(X.device, Wbase.rows, 1, brotensor::Dtype::FP32);
        bUse = &zeroBias;
    }
    brotensor::linear_forward_batched(*Wf, *bUse, X, Y);
    if (loraA && loraB) {
        auto zeroR = brotensor::Tensor::zeros_on(X.device, loraA->rows, 1, brotensor::Dtype::FP32);
        auto zeroO = brotensor::Tensor::zeros_on(X.device, loraB->rows, 1, brotensor::Dtype::FP32);
        brotensor::Tensor H = brotensor::Tensor::empty_on(X.device, X.rows, loraA->rows, brotensor::Dtype::FP32);
        brotensor::linear_forward_batched(*loraA, zeroR, X, H);
        brotensor::Tensor Delta = brotensor::Tensor::empty_on(X.device, X.rows, loraB->rows, brotensor::Dtype::FP32);
        brotensor::linear_forward_batched(*loraB, zeroO, H, Delta);
        brotensor::axpby_inplace(Y, Delta, 1.0f, scale);
        if (outH) *outH = std::move(H);
    }
}

// Analytical VJP for loraLinearForwardImpl. Allocates ZERO gradient for frozen Wbase unless
// `outDWbase != nullptr`! Accumulates into outDA/outDB/outDBias/outDWbase when non-null;
// overwrites outDX when non-null.
void loraLinearBackwardImpl(const brotensor::Tensor& Wbase, const brotensor::Tensor& X,
                            const brotensor::Tensor* loraA, const brotensor::Tensor* loraB,
                            const brotensor::Tensor* cachedH, float scale,
                            const brotensor::Tensor& dY,
                            brotensor::Tensor* outDX,
                            brotensor::Tensor* outDWbase,
                            brotensor::Tensor* outDBias,
                            brotensor::Tensor* outDA,
                            brotensor::Tensor* outDB) {
    brotensor::Tensor wScratch;
    const brotensor::Tensor* Wf = materializeBaseFp32(Wbase, wScratch);

    if (outDWbase) {
        auto dXtmp = brotensor::Tensor::empty_on(X.device, X.rows, X.cols, brotensor::Dtype::FP32);
        auto dBtmp = brotensor::Tensor::zeros_on(X.device, Wbase.rows, 1, brotensor::Dtype::FP32);
        brotensor::linear_backward_batched(*Wf, X, dY, dXtmp, *outDWbase, dBtmp);
        if (outDX) *outDX = std::move(dXtmp);
        if (outDBias) brotensor::add_inplace(*outDBias, dBtmp);
    } else {
        // Frozen Wbase fast path: NO dWbase allocation or GEMM!
        if (outDX) {
            *outDX = brotensor::Tensor::empty_on(X.device, X.rows, X.cols, brotensor::Dtype::FP32);
            brotensor::matmul(dY, *Wf, *outDX);
        }
        if (outDBias) {
            std::vector<float> onesHost(static_cast<size_t>(dY.rows), 1.0f);
            auto ones = brotensor::Tensor::from_host_on(dY.device, onesHost.data(), 1, dY.rows);
            auto sumRow = brotensor::Tensor::empty_on(dY.device, 1, dY.cols, brotensor::Dtype::FP32);
            brotensor::matmul(ones, dY, sumRow);
            sumRow.rows = dY.cols;
            sumRow.cols = 1;
            brotensor::add_inplace(*outDBias, sumRow);
        }
    }

    if (loraA && loraB) {
        brotensor::Tensor localH;
        const brotensor::Tensor* Hptr = cachedH;
        if (!Hptr) {
            auto zeroR = brotensor::Tensor::zeros_on(X.device, loraA->rows, 1, brotensor::Dtype::FP32);
            localH = brotensor::Tensor::empty_on(X.device, X.rows, loraA->rows, brotensor::Dtype::FP32);
            brotensor::linear_forward_batched(*loraA, zeroR, X, localH);
            Hptr = &localH;
        }
        brotensor::Tensor dYs = dY.clone();
        if (scale != 1.0f) brotensor::scale_inplace(dYs, scale);

        auto dH = brotensor::Tensor::empty_on(X.device, X.rows, loraA->rows, brotensor::Dtype::FP32);
        auto dB = brotensor::Tensor::zeros_on(X.device, loraB->rows, loraB->cols, brotensor::Dtype::FP32);
        auto dummyBO = brotensor::Tensor::zeros_on(X.device, loraB->rows, 1, brotensor::Dtype::FP32);
        brotensor::linear_backward_batched(*loraB, *Hptr, dYs, dH, dB, dummyBO);
        if (outDB) brotensor::add_inplace(*outDB, dB);

        auto dXlora = brotensor::Tensor::empty_on(X.device, X.rows, X.cols, brotensor::Dtype::FP32);
        auto dA = brotensor::Tensor::zeros_on(X.device, loraA->rows, loraA->cols, brotensor::Dtype::FP32);
        auto dummyBR = brotensor::Tensor::zeros_on(X.device, loraA->rows, 1, brotensor::Dtype::FP32);
        brotensor::linear_backward_batched(*loraA, X, dH, dXlora, dA, dummyBR);
        if (outDA) brotensor::add_inplace(*outDA, dA);
        if (outDX) brotensor::add_inplace(*outDX, dXlora);
    }
}

void registerParamOnTape(DiffTapeState* st, Value tensorJs, brotensor::Tensor* t) {
    if (st->paramIndexByPtr.count(t)) return;
    ParamEntry entry;
    entry.tensorJs.set(tensorJs);
    entry.tensor = t;
    Value gVal = brotensor::api::createGpuTensorValue(brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype));
    entry.gradJs.set(gVal);
    entry.grad = brotensor::api::getTensorFromHandle(gVal);
    entry.m = brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype);
    entry.v = brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype);
    entry.velocity = brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype);
    const int idx = static_cast<int>(st->params.size());
    st->params.push_back(std::move(entry));
    st->paramIndexByPtr.emplace(t, idx);
    st->lastDevice = t->device;
}

// Merge or unmerge (sign = +1 or -1): Wbase += sign * scale * (B @ A)
Value mergeLoraIntoBase(Value Ajs, Value Bjs, float scale, float sign, Value Wjs) {
    brotensor::Tensor* A = requireTapeTensor(Ajs, "LoraAdapter.mergeInto");
    brotensor::Tensor* B = requireTapeTensor(Bjs, "LoraAdapter.mergeInto");
    brotensor::Tensor* W = requireTapeTensor(Wjs, "LoraAdapter.mergeInto");
    if (B->rows != W->rows || A->cols != W->cols || B->cols != A->rows) {
        return ev::throwRangeError("LoraAdapter.mergeInto: shape mismatch between (B @ A) and Wbase");
    }
    try {
        auto delta = brotensor::Tensor::empty_on(W->device, B->rows, A->cols, brotensor::Dtype::FP32);
        brotensor::matmul(*B, *A, delta);
        if (W->dtype == brotensor::Dtype::FP32) {
            brotensor::axpby_inplace(*W, delta, 1.0f, sign * scale);
        } else if (W->dtype == brotensor::Dtype::FP16 || W->dtype == brotensor::Dtype::BF16) {
            auto wf = brotensor::Tensor::empty_on(W->device, W->rows, W->cols, brotensor::Dtype::FP32);
            brotensor::cast(*W, wf, brotensor::Dtype::FP32);
            brotensor::axpby_inplace(wf, delta, 1.0f, sign * scale);
            brotensor::cast(wf, *W, W->dtype);
        } else {
            return ev::throwTypeError("LoraAdapter.mergeInto: Wbase must be FP32, FP16, or BF16");
        }
        return Wjs;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("LoraAdapter.mergeInto: ") + ex.what());
    }
}

// ---- tape.createLoraAdapter(inDim, outDim, rank, opts?) --------------------
Value js_tapeCreateLoraAdapter(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.createLoraAdapter");
    if (!st) return ev::undefined();
    if (args.size() < 3 || !ev::isNumber(args[0]) || !ev::isNumber(args[1]) || !ev::isNumber(args[2])) {
        return ev::throwTypeError("DiffTape.createLoraAdapter(inDim, outDim, rank, opts?): invalid arguments");
    }
    const int inDim = static_cast<int>(ev::toDouble(args[0]));
    const int outDim = static_cast<int>(ev::toDouble(args[1]));
    const int rank = static_cast<int>(ev::toDouble(args[2]));
    if (inDim <= 0 || outDim <= 0 || rank <= 0) {
        return ev::throwRangeError("DiffTape.createLoraAdapter: inDim, outDim, rank must be > 0");
    }
    const ev::Options opts(args.size() >= 4 ? args[3] : ev::undefined(), "DiffTape.createLoraAdapter",
                           {"alpha", "initScale", "seed", "register"});
    const float alpha = static_cast<float>(readOptDouble(opts, "alpha", static_cast<double>(rank)));
    const float scale = alpha / static_cast<float>(rank);
    const float initScale = static_cast<float>(readOptDouble(opts, "initScale", 1.0));
    const uint64_t seed = static_cast<uint64_t>(readOptInt(opts, "seed", 42));
    const bool doRegister = readOptBool(opts, "register", true);
    const brotensor::Device dev = brotensor::default_device();

    try {
        // Kaiming-uniform init for A (rank, inDim); exact zeros for B (outDim, rank).
        std::mt19937_64 rng(seed);
        const float bound = initScale * std::sqrt(6.0f / static_cast<float>(inDim));
        std::uniform_real_distribution<float> dist(-bound, bound);
        std::vector<float> aHost(static_cast<size_t>(rank) * static_cast<size_t>(inDim));
        for (float& v : aHost) v = dist(rng);

        Value aJs = brotensor::api::createGpuTensorValue(brotensor::Tensor::from_host_on(dev, aHost.data(), rank, inDim));
        ev::Persistent aRoot(aJs);
        Value bJs = brotensor::api::createGpuTensorValue(brotensor::Tensor::zeros_on(dev, outDim, rank, brotensor::Dtype::FP32));
        ev::Persistent bRoot(bJs);

        auto* aPtr = brotensor::api::getTensorFromHandle(aRoot.get());
        auto* bPtr = brotensor::api::getTensorFromHandle(bRoot.get());
        if (doRegister) {
            registerParamOnTape(st, aRoot.get(), aPtr);
            registerParamOnTape(st, bRoot.get(), bPtr);
        }

        auto aCap = std::make_shared<ev::Persistent>(aRoot.get());
        auto bCap = std::make_shared<ev::Persistent>(bRoot.get());

        ev::ObjectBuilder out;
        out.set("A", aRoot.get());
        out.set("B", bRoot.get());
        out.set("inDim", ev::fromDouble(static_cast<double>(inDim)));
        out.set("outDim", ev::fromDouble(static_cast<double>(outDim)));
        out.set("rank", ev::fromDouble(static_cast<double>(rank)));
        out.set("alpha", ev::fromDouble(static_cast<double>(alpha)));
        out.set("scale", ev::fromDouble(static_cast<double>(scale)));
        out.set("mergeInto", ev::makeFunction([aCap, bCap, scale](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("LoraAdapter.mergeInto(Wbase): Wbase required");
            return mergeLoraIntoBase(aCap->get(), bCap->get(), scale, 1.0f, a[0]);
        }, 1));
        out.set("unmergeFrom", ev::makeFunction([aCap, bCap, scale](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("LoraAdapter.unmergeFrom(Wbase): Wbase required");
            return mergeLoraIntoBase(aCap->get(), bCap->get(), scale, -1.0f, a[0]);
        }, 1));
        return out.get();
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.createLoraAdapter: ") + ex.what());
    }
}

// ---- tape.loraLinear(Wbase, biasOrNull, loraA, loraB, X, opts?) ------------
Value js_tapeLoraLinear(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.loraLinear");
    if (!st) return ev::undefined();
    if (args.size() < 5) {
        return ev::throwTypeError("DiffTape.loraLinear: expects (Wbase, biasOrNull, loraA, loraB, X, opts?)");
    }
    brotensor::Tensor* Wbase = requireTapeTensor(args[0], "DiffTape.loraLinear");
    brotensor::Tensor* bias = optTapeTensor(args[1], "DiffTape.loraLinear");
    brotensor::Tensor* loraA = requireTapeTensor(args[2], "DiffTape.loraLinear");
    brotensor::Tensor* loraB = requireTapeTensor(args[3], "DiffTape.loraLinear");
    brotensor::Tensor* X = requireTapeTensor(args[4], "DiffTape.loraLinear");
    const ev::Options opts(args.size() >= 6 ? args[5] : ev::undefined(), "DiffTape.loraLinear", {"alpha", "scale"});

    const int rank = loraA->rows;
    if (X->cols != Wbase->cols || loraA->cols != Wbase->cols || loraB->rows != Wbase->rows || loraB->cols != rank) {
        return ev::throwRangeError("DiffTape.loraLinear: dimension mismatch among Wbase, loraA, loraB, X");
    }
    const float alpha = static_cast<float>(readOptDouble(opts, "alpha", static_cast<double>(rank)));
    const float scale = static_cast<float>(readOptDouble(opts, "scale", static_cast<double>(alpha) / static_cast<double>(rank)));

    try {
        const int wSlot = st->ensureSlot(args[0], Wbase);
        const int bSlot = bias ? st->ensureSlot(args[1], bias) : -1;
        const int aSlot = st->ensureSlot(args[2], loraA);
        const int lbSlot = st->ensureSlot(args[3], loraB);
        const int xSlot = st->ensureSlot(args[4], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[aSlot].requiresGrad ||
                             st->slots[lbSlot].requiresGrad || st->slots[wSlot].requiresGrad ||
                             (bSlot >= 0 && st->slots[bSlot].requiresGrad);

        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, Wbase->rows, brotensor::Dtype::FP32, outPtr);
        auto savedH = std::make_shared<brotensor::Tensor>();
        loraLinearForwardImpl(*Wbase, bias, loraA, loraB, scale, *X, *outPtr, st->recording && reqGrad ? savedH.get() : nullptr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);

        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::LoraLinear;
            op.outSlot = outSlot;
            op.in0 = wSlot;
            op.in1 = bSlot;
            op.in2 = xSlot;
            op.in3 = aSlot;
            op.in4 = lbSlot;
            op.hasBias = (bSlot >= 0);
            op.scalar = scale;
            op.customBackward = [wSlot, bSlot, aSlot, lbSlot, xSlot, scale, savedH](
                                    DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tW = *s.slots[wSlot].value;
                const auto& tX = *s.slots[xSlot].value;
                const auto& tA = *s.slots[aSlot].value;
                const auto& tB = *s.slots[lbSlot].value;

                brotensor::Tensor dX, dW, dBias, dA, dB;
                const bool needX = s.slots[xSlot].requiresGrad;
                const bool needW = s.slots[wSlot].requiresGrad;
                const bool needBias = (bSlot >= 0 && s.slots[bSlot].requiresGrad);
                const bool needA = s.slots[aSlot].requiresGrad;
                const bool needB = s.slots[lbSlot].requiresGrad;

                if (needW) dW = brotensor::Tensor::zeros_on(tW.device, tW.rows, tW.cols, brotensor::Dtype::FP32);
                if (needBias) dBias = brotensor::Tensor::zeros_on(tX.device, tW.rows, 1, brotensor::Dtype::FP32);
                if (needA) dA = brotensor::Tensor::zeros_on(tA.device, tA.rows, tA.cols, brotensor::Dtype::FP32);
                if (needB) dB = brotensor::Tensor::zeros_on(tB.device, tB.rows, tB.cols, brotensor::Dtype::FP32);

                loraLinearBackwardImpl(tW, tX, &tA, &tB, savedH.get(), scale, dY,
                                       needX ? &dX : nullptr, needW ? &dW : nullptr,
                                       needBias ? &dBias : nullptr, needA ? &dA : nullptr,
                                       needB ? &dB : nullptr);
                if (needX) s.accumulateGrad(xSlot, dX);
                if (needW) s.accumulateGrad(wSlot, dW);
                if (needBias) s.accumulateGrad(bSlot, dBias);
                if (needA) s.accumulateGrad(aSlot, dA);
                if (needB) s.accumulateGrad(lbSlot, dB);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.loraLinear: ") + ex.what());
    }
}

// ---- tape.loraConv2d(X, Wbase, biasOrNull, loraA, loraB, opts) -------------
Value js_tapeLoraConv2d(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.loraConv2d");
    if (!st) return ev::undefined();
    if (args.size() < 6 || !ev::isObject(args[5])) {
        return ev::throwTypeError("DiffTape.loraConv2d: expects (X, Wbase, biasOrNull, loraA, loraB, opts)");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.loraConv2d");
    brotensor::Tensor* Wbase = requireTapeTensor(args[1], "DiffTape.loraConv2d");
    brotensor::Tensor* bias = optTapeTensor(args[2], "DiffTape.loraConv2d");
    brotensor::Tensor* loraA = requireTapeTensor(args[3], "DiffTape.loraConv2d");
    brotensor::Tensor* loraB = requireTapeTensor(args[4], "DiffTape.loraConv2d");
    const ev::Options opts(args[5], "DiffTape.loraConv2d",
                           {"N", "C_in", "cIn", "H", "W", "C_out", "cOut", "kH", "kW", "stride", "strideH", "strideW",
                            "pad", "padH", "padW", "dilation", "dilH", "dilW", "groups", "alpha", "scale"});

    const int N = readOptInt(opts, "N", 1);
    const int C_in = readOptInt(opts, "C_in", readOptInt(opts, "cIn", 1));
    const int H = readOptInt(opts, "H", 1);
    const int W = readOptInt(opts, "W", 1);
    const int C_out = readOptInt(opts, "C_out", readOptInt(opts, "cOut", 1));
    const int kH = readOptInt(opts, "kH", 3);
    const int kW = readOptInt(opts, "kW", 3);
    const int sH = readOptInt(opts, "strideH", readOptInt(opts, "stride", 1));
    const int sW = readOptInt(opts, "strideW", readOptInt(opts, "stride", 1));
    const int pH = readOptInt(opts, "padH", readOptInt(opts, "pad", kH / 2));
    const int pW = readOptInt(opts, "padW", readOptInt(opts, "pad", kW / 2));
    const int dH = readOptInt(opts, "dilH", readOptInt(opts, "dilation", 1));
    const int dW = readOptInt(opts, "dilW", readOptInt(opts, "dilation", 1));
    const int groups = readOptInt(opts, "groups", 1);
    const int rank = loraA->rows;
    const float alpha = static_cast<float>(readOptDouble(opts, "alpha", static_cast<double>(rank)));
    const float scale = static_cast<float>(readOptDouble(opts, "scale", static_cast<double>(alpha) / static_cast<double>(rank)));

    const int H_out = (H + 2 * pH - dH * (kH - 1) - 1) / sH + 1;
    const int W_out = (W + 2 * pW - dW * (kW - 1) - 1) / sW + 1;
    if (H_out <= 0 || W_out <= 0) return ev::throwRangeError("DiffTape.loraConv2d: invalid output spatial size");
    if (H_out != H || W_out != W) {
        return ev::throwRangeError("DiffTape.loraConv2d: 1x1 LoRA branch requires spatial-preserving stride/pad (H_out==H, W_out==W)");
    }

    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const int wSlot = st->ensureSlot(args[1], Wbase);
        const int bSlot = bias ? st->ensureSlot(args[2], bias) : -1;
        const int aSlot = st->ensureSlot(args[3], loraA);
        const int lbSlot = st->ensureSlot(args[4], loraB);
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[aSlot].requiresGrad ||
                             st->slots[lbSlot].requiresGrad || st->slots[wSlot].requiresGrad ||
                             (bSlot >= 0 && st->slots[bSlot].requiresGrad);

        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C_out, H_out * W_out, brotensor::Dtype::FP32, outPtr);
        brotensor::Tensor wScratch;
        const brotensor::Tensor* Wf = materializeBaseFp32(*Wbase, wScratch);
        brotensor::conv2d_forward(*X, *Wf, bias, N, C_in, H, W, C_out, kH, kW, sH, sW, pH, pW, dH, dW, groups, *outPtr);

        auto savedH = std::make_shared<brotensor::Tensor>(
            brotensor::Tensor::empty_on(X->device, N * rank, H * W, brotensor::Dtype::FP32));
        brotensor::conv2d_forward(*X, *loraA, nullptr, N, C_in, H, W, rank, 1, 1, 1, 1, 0, 0, 1, 1, 1, *savedH);
        auto delta = brotensor::Tensor::empty_on(X->device, N * C_out, H * W, brotensor::Dtype::FP32);
        brotensor::conv2d_forward(*savedH, *loraB, nullptr, N, rank, H, W, C_out, 1, 1, 1, 1, 0, 0, 1, 1, 1, delta);
        brotensor::axpby_inplace(*outPtr, delta, 1.0f, scale);

        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tX = *s.slots[xSlot].value;
                const auto& tW = *s.slots[wSlot].value;
                const auto& tA = *s.slots[aSlot].value;
                const auto& tB = *s.slots[lbSlot].value;
                brotensor::Tensor ws;
                const brotensor::Tensor* Wbf = materializeBaseFp32(tW, ws);

                brotensor::Tensor dX;
                if (s.slots[xSlot].requiresGrad) {
                    dX = brotensor::Tensor::zeros_on(tX.device, tX.rows, tX.cols, brotensor::Dtype::FP32);
                    brotensor::conv2d_backward_input(*Wbf, dY, N, C_in, H, W, C_out, kH, kW, sH, sW, pH, pW, dH, dW, groups, dX);
                }
                if (s.slots[wSlot].requiresGrad) {
                    auto dWt = brotensor::Tensor::zeros_on(tW.device, tW.rows, tW.cols, brotensor::Dtype::FP32);
                    brotensor::conv2d_backward_weight(tX, dY, N, C_in, H, W, C_out, kH, kW, sH, sW, pH, pW, dH, dW, groups, dWt);
                    s.accumulateGrad(wSlot, dWt);
                }
                if (bSlot >= 0 && s.slots[bSlot].requiresGrad) {
                    const auto& tBias = *s.slots[bSlot].value;
                    auto dBias = brotensor::Tensor::zeros_on(tBias.device, tBias.rows, tBias.cols, brotensor::Dtype::FP32);
                    brotensor::conv2d_backward_bias(dY, N, C_out, H_out, W_out, dBias);
                    s.accumulateGrad(bSlot, dBias);
                }

                brotensor::Tensor dYs = dY.clone();
                if (scale != 1.0f) brotensor::scale_inplace(dYs, scale);
                if (s.slots[lbSlot].requiresGrad) {
                    auto dLB = brotensor::Tensor::zeros_on(tB.device, tB.rows, tB.cols, brotensor::Dtype::FP32);
                    brotensor::conv2d_backward_weight(*savedH, dYs, N, rank, H, W, C_out, 1, 1, 1, 1, 0, 0, 1, 1, 1, dLB);
                    s.accumulateGrad(lbSlot, dLB);
                }
                auto dH = brotensor::Tensor::zeros_on(tX.device, N * rank, H * W, brotensor::Dtype::FP32);
                brotensor::conv2d_backward_input(tB, dYs, N, rank, H, W, C_out, 1, 1, 1, 1, 0, 0, 1, 1, 1, dH);
                if (s.slots[aSlot].requiresGrad) {
                    auto dLA = brotensor::Tensor::zeros_on(tA.device, tA.rows, tA.cols, brotensor::Dtype::FP32);
                    brotensor::conv2d_backward_weight(tX, dH, N, C_in, H, W, rank, 1, 1, 1, 1, 0, 0, 1, 1, 1, dLA);
                    s.accumulateGrad(aSlot, dLA);
                }
                if (s.slots[xSlot].requiresGrad) {
                    auto dXlora = brotensor::Tensor::zeros_on(tX.device, tX.rows, tX.cols, brotensor::Dtype::FP32);
                    brotensor::conv2d_backward_input(tA, dH, N, C_in, H, W, rank, 1, 1, 1, 1, 0, 0, 1, 1, 1, dXlora);
                    brotensor::add_inplace(dX, dXlora);
                    s.accumulateGrad(xSlot, dX);
                }
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.loraConv2d: ") + ex.what());
    }
}

// ---- Checkpointed Pre-RMSNorm + RoPE + FlashAttn + SwiGLU LoRA Transformer Block ----

struct ProjSlots {
    int w = -1, b = -1, a = -1, lb = -1;
    float scale = 1.0f;
};

bool parseProjSpec(DiffTapeState* st, Value parentObj, const char* key, ProjSlots& out, std::string& err) {
    Value spec = ev::getProperty(parentObj, key);
    if (!ev::isObject(spec)) {
        err = std::string("DiffTape.loraTransformerBlock: missing projection '") + key + "'";
        return false;
    }
    ev::Persistent sp(spec);
    Value wv = ev::getProperty(sp.get(), "W");
    auto* wt = brotensor::api::getTensorFromHandle(wv);
    if (!wt) {
        // Allow passing a raw Tensor handle directly as a frozen non-LoRA projection.
        wt = brotensor::api::getTensorFromHandle(sp.get());
        if (!wt) { err = std::string("DiffTape.loraTransformerBlock: '") + key + "' requires .W Tensor"; return false; }
        out.w = st->ensureSlot(sp.get(), wt);
        return true;
    }
    out.w = st->ensureSlot(wv, wt);
    Value bv = ev::getProperty(sp.get(), "b");
    if (!ev::isNull(bv) && !ev::isUndefined(bv)) {
        auto* bt = requireTapeTensor(bv, "DiffTape.loraTransformerBlock");
        out.b = st->ensureSlot(bv, bt);
    }
    Value av = ev::getProperty(sp.get(), "loraA");
    Value lbv = ev::getProperty(sp.get(), "loraB");
    if (ev::isUndefined(av) || ev::isNull(av)) {
        // Also accept { W, adapter: { A, B, scale } }
        Value ad = ev::getProperty(sp.get(), "adapter");
        if (ev::isObject(ad)) {
            av = ev::getProperty(ad, "A");
            lbv = ev::getProperty(ad, "B");
            Value sc = ev::getProperty(ad, "scale");
            if (ev::isNumber(sc)) out.scale = static_cast<float>(ev::toDouble(sc));
        }
    }
    if (!ev::isNull(av) && !ev::isUndefined(av) && !ev::isNull(lbv) && !ev::isUndefined(lbv)) {
        auto* at = requireTapeTensor(av, "DiffTape.loraTransformerBlock");
        auto* lbt = requireTapeTensor(lbv, "DiffTape.loraTransformerBlock");
        out.a = st->ensureSlot(av, at);
        out.lb = st->ensureSlot(lbv, lbt);
        const double defAlpha = static_cast<double>(at->rows);
        const double alpha = readOptDouble(sp.get(), "alpha", defAlpha);
        const double scOpt = readOptDouble(sp.get(), "scale", -1.0);
        if (scOpt > 0.0) out.scale = static_cast<float>(scOpt);
        else if (out.scale == 1.0f && alpha != defAlpha) out.scale = static_cast<float>(alpha / defAlpha);
    }
    return true;
}

struct BlockCache {
    brotensor::Tensor x1, qRaw, kRaw, q, k, v, attnOut, projOut, mid;
    brotensor::Tensor x2, gu, swi, ffnOut, out;
};

void runBlockForward(const DiffTapeState& s, const brotensor::Tensor& X,
                     int g1Slot, int g2Slot,
                     const ProjSlots& pQ, const ProjSlots& pK, const ProjSlots& pV, const ProjSlots& pO,
                     const ProjSlots& pGU, const ProjSlots& pDown,
                     int numHeads, int headDim, bool causal, bool useRope, float thetaBase, float eps,
                     BlockCache& c) {
    auto val = [&](int id) -> const brotensor::Tensor* { return id >= 0 ? s.slots[id].value : nullptr; };
    auto projFwd = [&](const ProjSlots& p, const brotensor::Tensor& in, brotensor::Tensor& out) {
        out = brotensor::Tensor::empty_on(in.device, in.rows, val(p.w)->rows, brotensor::Dtype::FP32);
        loraLinearForwardImpl(*val(p.w), val(p.b), val(p.a), val(p.lb), p.scale, in, out, nullptr);
    };

    c.x1 = brotensor::Tensor::empty_on(X.device, X.rows, X.cols, brotensor::Dtype::FP32);
    brotensor::rms_norm_forward(X, *val(g1Slot), eps, c.x1);
    projFwd(pQ, c.x1, c.qRaw);
    projFwd(pK, c.x1, c.kRaw);
    projFwd(pV, c.x1, c.v);
    if (useRope) {
        c.q = brotensor::Tensor::empty_on(X.device, X.rows, c.qRaw.cols, brotensor::Dtype::FP32);
        c.k = brotensor::Tensor::empty_on(X.device, X.rows, c.kRaw.cols, brotensor::Dtype::FP32);
        brotensor::rope_forward(c.qRaw, headDim, numHeads, 0, thetaBase, c.q);
        brotensor::rope_forward(c.kRaw, headDim, numHeads, 0, thetaBase, c.k);
    } else {
        c.q = c.qRaw;
        c.k = c.kRaw;
    }
    c.attnOut = brotensor::Tensor::empty_on(X.device, X.rows, c.q.cols, brotensor::Dtype::FP32);
    brotensor::flash_attention_forward(c.q, c.k, c.v, nullptr, numHeads, causal, c.attnOut);
    projFwd(pO, c.attnOut, c.projOut);

    c.mid = X.clone();
    brotensor::add_inplace(c.mid, c.projOut);

    c.x2 = brotensor::Tensor::empty_on(X.device, X.rows, X.cols, brotensor::Dtype::FP32);
    brotensor::rms_norm_forward(c.mid, *val(g2Slot), eps, c.x2);
    projFwd(pGU, c.x2, c.gu);
    c.swi = brotensor::Tensor::empty_on(X.device, X.rows, c.gu.cols / 2, brotensor::Dtype::FP32);
    brotensor::swiglu_forward(c.gu, c.swi);
    projFwd(pDown, c.swi, c.ffnOut);

    c.out = c.mid.clone();
    brotensor::add_inplace(c.out, c.ffnOut);
}

void runProjBwd(DiffTapeState& s, const ProjSlots& p, const brotensor::Tensor& in,
                const brotensor::Tensor& dY, brotensor::Tensor& dIn) {
    const auto& tW = *s.slots[p.w].value;
    const auto* tA = p.a >= 0 ? s.slots[p.a].value : nullptr;
    const auto* tB = p.lb >= 0 ? s.slots[p.lb].value : nullptr;
    const bool needW = s.slots[p.w].requiresGrad;
    const bool needBias = (p.b >= 0 && s.slots[p.b].requiresGrad);
    const bool needA = (p.a >= 0 && s.slots[p.a].requiresGrad);
    const bool needB = (p.lb >= 0 && s.slots[p.lb].requiresGrad);

    brotensor::Tensor dW, dBias, dA, dB;
    if (needW) dW = brotensor::Tensor::zeros_on(tW.device, tW.rows, tW.cols, brotensor::Dtype::FP32);
    if (needBias) dBias = brotensor::Tensor::zeros_on(in.device, tW.rows, 1, brotensor::Dtype::FP32);
    if (needA) dA = brotensor::Tensor::zeros_on(tA->device, tA->rows, tA->cols, brotensor::Dtype::FP32);
    if (needB) dB = brotensor::Tensor::zeros_on(tB->device, tB->rows, tB->cols, brotensor::Dtype::FP32);

    loraLinearBackwardImpl(tW, in, tA, tB, nullptr, p.scale, dY,
                           &dIn, needW ? &dW : nullptr, needBias ? &dBias : nullptr,
                           needA ? &dA : nullptr, needB ? &dB : nullptr);
    if (needW) s.accumulateGrad(p.w, dW);
    if (needBias) s.accumulateGrad(p.b, dBias);
    if (needA) s.accumulateGrad(p.a, dA);
    if (needB) s.accumulateGrad(p.lb, dB);
}

// ---- tape.loraTransformerBlock(X, params, opts) ----------------------------
Value js_tapeLoraTransformerBlock(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.loraTransformerBlock");
    if (!st) return ev::undefined();
    if (args.size() < 2 || !ev::isObject(args[1])) {
        return ev::throwTypeError("DiffTape.loraTransformerBlock: expects (X, { norm1, q, k, v, o, norm2, gateUp, down }, opts?)");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.loraTransformerBlock");
    ev::Persistent pObj(args[1]);
    const ev::Options opts(args.size() >= 3 ? args[2] : ev::undefined(), "DiffTape.loraTransformerBlock",
                           {"numHeads", "headDim", "causal", "rope", "checkpoint", "thetaBase", "eps"});

    const int numHeads = readOptInt(opts, "numHeads", 4);
    const int headDim = readOptInt(opts, "headDim", X->cols / std::max(1, numHeads));
    const bool causal = readOptBool(opts, "causal", true);
    const bool useRope = readOptBool(opts, "rope", true);
    const bool checkpoint = readOptBool(opts, "checkpoint", true);
    const float thetaBase = static_cast<float>(readOptDouble(opts, "thetaBase", 10000.0));
    const float eps = static_cast<float>(readOptDouble(opts, "eps", 1e-5));

    Value g1V = ev::getProperty(pObj.get(), "norm1");
    Value g2V = ev::getProperty(pObj.get(), "norm2");
    brotensor::Tensor* g1 = requireTapeTensor(g1V, "DiffTape.loraTransformerBlock");
    brotensor::Tensor* g2 = requireTapeTensor(g2V, "DiffTape.loraTransformerBlock");

    ProjSlots pQ, pK, pV, pO, pGU, pDown;
    std::string err;
    if (!parseProjSpec(st, pObj.get(), "q", pQ, err) ||
        !parseProjSpec(st, pObj.get(), "k", pK, err) ||
        !parseProjSpec(st, pObj.get(), "v", pV, err) ||
        !parseProjSpec(st, pObj.get(), "o", pO, err) ||
        !parseProjSpec(st, pObj.get(), "gateUp", pGU, err) ||
        !parseProjSpec(st, pObj.get(), "down", pDown, err)) {
        return ev::throwTypeError(err);
    }

    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const int g1Slot = st->ensureSlot(g1V, g1);
        const int g2Slot = st->ensureSlot(g2V, g2);
        auto reqProj = [&](const ProjSlots& p) {
            return st->slots[p.w].requiresGrad || (p.b >= 0 && st->slots[p.b].requiresGrad) ||
                   (p.a >= 0 && st->slots[p.a].requiresGrad) || (p.lb >= 0 && st->slots[p.lb].requiresGrad);
        };
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[g1Slot].requiresGrad ||
                             st->slots[g2Slot].requiresGrad || reqProj(pQ) || reqProj(pK) ||
                             reqProj(pV) || reqProj(pO) || reqProj(pGU) || reqProj(pDown);

        auto savedCache = std::make_shared<BlockCache>();
        runBlockForward(*st, *X, g1Slot, g2Slot, pQ, pK, pV, pO, pGU, pDown,
                        numHeads, headDim, causal, useRope, thetaBase, eps, *savedCache);

        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, brotensor::Dtype::FP32, outPtr);
        *outPtr = std::move(savedCache->out);
        if (checkpoint) savedCache.reset(); // Release all intermediate activations!

        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.customBackward = [xSlot, g1Slot, g2Slot, pQ, pK, pV, pO, pGU, pDown,
                                 numHeads, headDim, causal, useRope, thetaBase, eps,
                                 checkpoint, savedCache](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[xSlot].value;
                const auto& dOut = s.slots[o.outSlot].grad;

                BlockCache localC;
                const BlockCache* c = savedCache.get();
                if (checkpoint || !c) {
                    runBlockForward(s, tX, g1Slot, g2Slot, pQ, pK, pV, pO, pGU, pDown,
                                    numHeads, headDim, causal, useRope, thetaBase, eps, localC);
                    c = &localC;
                }

                // 1. FFN residual branch backward: out = mid + ffnOut
                brotensor::Tensor dSwi, dGu, dX2;
                runProjBwd(s, pDown, c->swi, dOut, dSwi);
                dGu = brotensor::Tensor::empty_on(tX.device, c->gu.rows, c->gu.cols, brotensor::Dtype::FP32);
                brotensor::swiglu_backward(c->gu, dSwi, dGu);
                runProjBwd(s, pGU, c->x2, dGu, dX2);

                auto dMidNorm = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, brotensor::Dtype::FP32);
                auto dG2 = brotensor::Tensor::zeros_on(tX.device, tX.cols, 1, brotensor::Dtype::FP32);
                brotensor::rms_norm_backward(c->mid, *s.slots[g2Slot].value, dX2, eps, dMidNorm, dG2);
                if (s.slots[g2Slot].requiresGrad) s.accumulateGrad(g2Slot, dG2);

                brotensor::Tensor dMid = dOut.clone();
                brotensor::add_inplace(dMid, dMidNorm);

                // 2. Attention residual branch backward: mid = X + projOut
                brotensor::Tensor dAttnOut;
                runProjBwd(s, pO, c->attnOut, dMid, dAttnOut);

                auto dQ = brotensor::Tensor::empty_on(tX.device, c->q.rows, c->q.cols, brotensor::Dtype::FP32);
                auto dK = brotensor::Tensor::empty_on(tX.device, c->k.rows, c->k.cols, brotensor::Dtype::FP32);
                auto dV = brotensor::Tensor::empty_on(tX.device, c->v.rows, c->v.cols, brotensor::Dtype::FP32);
                brotensor::flash_attention_backward(c->q, c->k, c->v, c->attnOut, dAttnOut,
                                                    nullptr, numHeads, causal, dQ, dK, dV);
                brotensor::Tensor dQraw, dKraw;
                if (useRope) {
                    dQraw = brotensor::Tensor::empty_on(tX.device, dQ.rows, dQ.cols, brotensor::Dtype::FP32);
                    dKraw = brotensor::Tensor::empty_on(tX.device, dK.rows, dK.cols, brotensor::Dtype::FP32);
                    brotensor::rope_backward(dQ, headDim, numHeads, 0, thetaBase, dQraw);
                    brotensor::rope_backward(dK, headDim, numHeads, 0, thetaBase, dKraw);
                } else {
                    dQraw = std::move(dQ);
                    dKraw = std::move(dK);
                }

                brotensor::Tensor dX1q, dX1k, dX1v;
                runProjBwd(s, pQ, c->x1, dQraw, dX1q);
                runProjBwd(s, pK, c->x1, dKraw, dX1k);
                runProjBwd(s, pV, c->x1, dV, dX1v);
                brotensor::add_inplace(dX1q, dX1k);
                brotensor::add_inplace(dX1q, dX1v);

                auto dXnorm = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, brotensor::Dtype::FP32);
                auto dG1 = brotensor::Tensor::zeros_on(tX.device, tX.cols, 1, brotensor::Dtype::FP32);
                brotensor::rms_norm_backward(tX, *s.slots[g1Slot].value, dX1q, eps, dXnorm, dG1);
                if (s.slots[g1Slot].requiresGrad) s.accumulateGrad(g1Slot, dG1);

                if (s.slots[xSlot].requiresGrad) {
                    brotensor::add_inplace(dMid, dXnorm);
                    s.accumulateGrad(xSlot, dMid);
                }
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.loraTransformerBlock: ") + ex.what());
    }
}

}  // namespace

void registerDiffTapeLoraMethods(ev::ObjectBuilder& b) {
    b.def("createLoraAdapter", 4, js_tapeCreateLoraAdapter);
    b.def("loraLinear", 6, js_tapeLoraLinear);
    b.def("loraConv2d", 6, js_tapeLoraConv2d);
    b.def("loraTransformerBlock", 3, js_tapeLoraTransformerBlock);
}

}  // namespace bro::bronze_host::diff_tape_detail
