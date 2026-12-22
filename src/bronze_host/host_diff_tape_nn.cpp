// Differentiable neural, vision, and sequence layers for DiffTape backed by
// brotensor's native CPU/Vulkan/CUDA forward & backward kernels.

#include "bronze_host/host_diff_tape_internal.h"
#include "embed/embed_object_builder.h"

#include <cmath>
#include <memory>

namespace bro::bronze_host::diff_tape_detail {

namespace {

brotensor::Tensor* optTapeTensor(Value v, const char* fnName) {
    if (ev::isNull(v) || ev::isUndefined(v)) return nullptr;
    return requireTapeTensor(v, fnName);
}

// ---- matmul(A, B) -> C -----------------------------------------------------
Value js_tapeMatmul(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.matmul");
    if (args.size() < 2) return ev::throwTypeError("DiffTape.matmul: expects (A, B)");
    brotensor::Tensor* A = requireTapeTensor(args[0], "DiffTape.matmul");
    brotensor::Tensor* B = requireTapeTensor(args[1], "DiffTape.matmul");
    if (A->cols != B->rows) {
        return ev::throwRangeError("DiffTape.matmul: inner dimensions must match");
    }
    try {
        const int aSlot = st->ensureSlot(args[0], A);
        const int bSlot = st->ensureSlot(args[1], B);
        const bool reqGrad = st->slots[aSlot].requiresGrad || st->slots[bSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(A->device, A->rows, B->cols, A->dtype, outPtr);
        brotensor::matmul(*A, *B, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = aSlot;
            op.in1 = bSlot;
            op.customBackward = [](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dC = s.slots[o.outSlot].grad;
                const auto& tA = *s.slots[o.in0].value;
                const auto& tB = *s.slots[o.in1].value;
                auto dA = brotensor::Tensor::zeros_on(tA.device, tA.rows, tA.cols, tA.dtype);
                auto dB = brotensor::Tensor::zeros_on(tB.device, tB.rows, tB.cols, tB.dtype);
                brotensor::matmul_backward(tA, tB, dC, dA, dB);
                s.accumulateGrad(o.in0, dA);
                s.accumulateGrad(o.in1, dB);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.matmul: ") + ex.what());
    }
}

// ---- conv2d(X, W, biasOrNull, opts) ----------------------------------------
Value js_tapeConv2d(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.conv2d");
    if (args.size() < 4 || !ev::isObject(args[3])) {
        return ev::throwTypeError("DiffTape.conv2d: expects (X, W, biasOrNull, opts)");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.conv2d");
    brotensor::Tensor* Wt = requireTapeTensor(args[1], "DiffTape.conv2d");
    brotensor::Tensor* bias = optTapeTensor(args[2], "DiffTape.conv2d");
    const ev::Options opts(args[3], "DiffTape.conv2d",
                           {"N", "C_in", "cIn", "H", "W", "C_out", "cOut", "kH", "kW", "stride", "strideH", "strideW",
                            "pad", "padH", "padW", "dilation", "dilH", "dilW", "groups"});

    const int N = readOptInt(opts, "N", 1);
    const int C_in = readOptInt(opts, "C_in", readOptInt(opts, "cIn", 1));
    const int H = readOptInt(opts, "H", 1);
    const int W = readOptInt(opts, "W", 1);
    const int C_out = readOptInt(opts, "C_out", readOptInt(opts, "cOut", 1));
    const int kH = readOptInt(opts, "kH", 3);
    const int kW = readOptInt(opts, "kW", 3);
    const int sH = readOptInt(opts, "strideH", readOptInt(opts, "stride", 1));
    const int sW = readOptInt(opts, "strideW", readOptInt(opts, "stride", 1));
    const int pH = readOptInt(opts, "padH", readOptInt(opts, "pad", 0));
    const int pW = readOptInt(opts, "padW", readOptInt(opts, "pad", 0));
    const int dH = readOptInt(opts, "dilH", readOptInt(opts, "dilation", 1));
    const int dW = readOptInt(opts, "dilW", readOptInt(opts, "dilation", 1));
    const int groups = readOptInt(opts, "groups", 1);

    const int H_out = (H + 2 * pH - dH * (kH - 1) - 1) / sH + 1;
    const int W_out = (W + 2 * pW - dW * (kW - 1) - 1) / sW + 1;
    if (H_out <= 0 || W_out <= 0) return ev::throwRangeError("DiffTape.conv2d: invalid output spatial size");

    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const int wSlot = st->ensureSlot(args[1], Wt);
        const int bSlot = bias ? st->ensureSlot(args[2], bias) : -1;
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[wSlot].requiresGrad ||
                             (bSlot >= 0 && st->slots[bSlot].requiresGrad);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C_out, H_out * W_out, X->dtype, outPtr);
        brotensor::conv2d_forward(*X, *Wt, bias, N, C_in, H, W, C_out, kH, kW, sH, sW, pH, pW, dH, dW, groups, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.in1 = wSlot;
            op.in2 = bSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tX = *s.slots[o.in0].value;
                const auto& tW = *s.slots[o.in1].value;
                if (s.slots[o.in0].requiresGrad) {
                    auto dX = brotensor::Tensor::zeros_on(tX.device, tX.rows, tX.cols, tX.dtype);
                    brotensor::conv2d_backward_input(tW, dY, N, C_in, H, W, C_out, kH, kW, sH, sW, pH, pW, dH, dW, groups, dX);
                    s.accumulateGrad(o.in0, dX);
                }
                if (s.slots[o.in1].requiresGrad) {
                    auto dWt = brotensor::Tensor::zeros_on(tW.device, tW.rows, tW.cols, tW.dtype);
                    brotensor::conv2d_backward_weight(tX, dY, N, C_in, H, W, C_out, kH, kW, sH, sW, pH, pW, dH, dW, groups, dWt);
                    s.accumulateGrad(o.in1, dWt);
                }
                if (o.in2 >= 0 && s.slots[o.in2].requiresGrad) {
                    const auto& tB = *s.slots[o.in2].value;
                    auto dB = brotensor::Tensor::zeros_on(tB.device, tB.rows, tB.cols, tB.dtype);
                    brotensor::conv2d_backward_bias(dY, N, C_out, H_out, W_out, dB);
                    s.accumulateGrad(o.in2, dB);
                }
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.conv2d: ") + ex.what());
    }
}

// ---- convTranspose2d(X, W, biasOrNull, opts) -------------------------------
Value js_tapeConvTranspose2d(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.convTranspose2d");
    if (args.size() < 4 || !ev::isObject(args[3])) {
        return ev::throwTypeError("DiffTape.convTranspose2d: expects (X, W, biasOrNull, opts)");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.convTranspose2d");
    brotensor::Tensor* Wt = requireTapeTensor(args[1], "DiffTape.convTranspose2d");
    brotensor::Tensor* bias = optTapeTensor(args[2], "DiffTape.convTranspose2d");
    const ev::Options opts(args[3], "DiffTape.convTranspose2d",
                           {"N", "C_in", "cIn", "H", "W", "C_out", "cOut", "kH", "kW", "stride", "strideH", "strideW",
                            "pad", "padH", "padW", "outputPadH", "outputPadW", "dilation", "dilH", "dilW", "groups"});

    const int N = readOptInt(opts, "N", 1);
    const int C_in = readOptInt(opts, "C_in", readOptInt(opts, "cIn", 1));
    const int H = readOptInt(opts, "H", 1);
    const int W = readOptInt(opts, "W", 1);
    const int C_out = readOptInt(opts, "C_out", readOptInt(opts, "cOut", 1));
    const int kH = readOptInt(opts, "kH", 3);
    const int kW = readOptInt(opts, "kW", 3);
    const int sH = readOptInt(opts, "strideH", readOptInt(opts, "stride", 1));
    const int sW = readOptInt(opts, "strideW", readOptInt(opts, "stride", 1));
    const int pH = readOptInt(opts, "padH", readOptInt(opts, "pad", 0));
    const int pW = readOptInt(opts, "padW", readOptInt(opts, "pad", 0));
    const int opH = readOptInt(opts, "outputPadH", 0);
    const int opW = readOptInt(opts, "outputPadW", 0);
    const int dH = readOptInt(opts, "dilH", readOptInt(opts, "dilation", 1));
    const int dW = readOptInt(opts, "dilW", readOptInt(opts, "dilation", 1));
    const int groups = readOptInt(opts, "groups", 1);

    const int H_out = (H - 1) * sH - 2 * pH + dH * (kH - 1) + opH + 1;
    const int W_out = (W - 1) * sW - 2 * pW + dW * (kW - 1) + opW + 1;
    if (H_out <= 0 || W_out <= 0) return ev::throwRangeError("DiffTape.convTranspose2d: invalid output size");

    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const int wSlot = st->ensureSlot(args[1], Wt);
        const int bSlot = bias ? st->ensureSlot(args[2], bias) : -1;
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[wSlot].requiresGrad ||
                             (bSlot >= 0 && st->slots[bSlot].requiresGrad);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C_out, H_out * W_out, X->dtype, outPtr);
        brotensor::conv_transpose2d_forward(*X, *Wt, bias, N, C_in, H, W, C_out, kH, kW,
                                            sH, sW, pH, pW, opH, opW, dH, dW, groups, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.in1 = wSlot;
            op.in2 = bSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tX = *s.slots[o.in0].value;
                const auto& tW = *s.slots[o.in1].value;
                if (s.slots[o.in0].requiresGrad) {
                    auto dX = brotensor::Tensor::zeros_on(tX.device, tX.rows, tX.cols, tX.dtype);
                    brotensor::conv_transpose2d_backward_input(tW, dY, N, C_in, H, W, C_out, kH, kW,
                                                               sH, sW, pH, pW, opH, opW, dH, dW, groups, dX);
                    s.accumulateGrad(o.in0, dX);
                }
                if (s.slots[o.in1].requiresGrad) {
                    auto dWt = brotensor::Tensor::zeros_on(tW.device, tW.rows, tW.cols, tW.dtype);
                    brotensor::conv_transpose2d_backward_weight(tX, dY, N, C_in, H, W, C_out, kH, kW,
                                                                sH, sW, pH, pW, opH, opW, dH, dW, groups, dWt);
                    s.accumulateGrad(o.in1, dWt);
                }
                if (o.in2 >= 0 && s.slots[o.in2].requiresGrad) {
                    const auto& tB = *s.slots[o.in2].value;
                    auto dB = brotensor::Tensor::zeros_on(tB.device, tB.rows, tB.cols, tB.dtype);
                    brotensor::conv_transpose2d_backward_bias(dY, N, C_out, H_out, W_out, dB);
                    s.accumulateGrad(o.in2, dB);
                }
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.convTranspose2d: ") + ex.what());
    }
}

// ---- convTranspose1d(X, W, biasOrNull, opts) -------------------------------
Value js_tapeConvTranspose1d(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.convTranspose1d");
    if (args.size() < 4 || !ev::isObject(args[3])) {
        return ev::throwTypeError("DiffTape.convTranspose1d: expects (X, W, biasOrNull, opts)");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.convTranspose1d");
    brotensor::Tensor* Wt = requireTapeTensor(args[1], "DiffTape.convTranspose1d");
    brotensor::Tensor* bias = optTapeTensor(args[2], "DiffTape.convTranspose1d");
    const ev::Options opts(args[3], "DiffTape.convTranspose1d",
                           {"N", "C_in", "cIn", "L", "C_out", "cOut", "kL", "stride", "padding", "pad", "outputPadding",
                            "dilation", "groups"});

    const int N = readOptInt(opts, "N", 1);
    const int C_in = readOptInt(opts, "C_in", readOptInt(opts, "cIn", 1));
    const int L = readOptInt(opts, "L", 1);
    const int C_out = readOptInt(opts, "C_out", readOptInt(opts, "cOut", 1));
    const int kL = readOptInt(opts, "kL", 3);
    const int stride = readOptInt(opts, "stride", 1);
    const int padding = readOptInt(opts, "padding", readOptInt(opts, "pad", 0));
    const int outputPad = readOptInt(opts, "outputPadding", 0);
    const int dilation = readOptInt(opts, "dilation", 1);
    const int groups = readOptInt(opts, "groups", 1);
    const int L_out = (L - 1) * stride - 2 * padding + dilation * (kL - 1) + outputPad + 1;
    if (L_out <= 0) return ev::throwRangeError("DiffTape.convTranspose1d: invalid output length");

    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const int wSlot = st->ensureSlot(args[1], Wt);
        const int bSlot = bias ? st->ensureSlot(args[2], bias) : -1;
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[wSlot].requiresGrad ||
                             (bSlot >= 0 && st->slots[bSlot].requiresGrad);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C_out, L_out, X->dtype, outPtr);
        brotensor::conv_transpose1d_forward(*X, *Wt, bias, N, C_in, L, C_out, kL,
                                            stride, padding, outputPad, dilation, groups, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.in1 = wSlot;
            op.in2 = bSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tX = *s.slots[o.in0].value;
                const auto& tW = *s.slots[o.in1].value;
                if (s.slots[o.in0].requiresGrad) {
                    auto dX = brotensor::Tensor::zeros_on(tX.device, tX.rows, tX.cols, tX.dtype);
                    brotensor::conv_transpose1d_backward_input(tW, dY, N, C_in, L, C_out, kL,
                                                               stride, padding, outputPad, dilation, groups, dX);
                    s.accumulateGrad(o.in0, dX);
                }
                if (s.slots[o.in1].requiresGrad) {
                    auto dW = brotensor::Tensor::zeros_on(tW.device, tW.rows, tW.cols, tW.dtype);
                    brotensor::conv_transpose1d_backward_weight(tX, dY, N, C_in, L, C_out, kL,
                                                                stride, padding, outputPad, dilation, groups, dW);
                    s.accumulateGrad(o.in1, dW);
                }
                if (o.in2 >= 0 && s.slots[o.in2].requiresGrad) {
                    const auto& tB = *s.slots[o.in2].value;
                    auto dB = brotensor::Tensor::zeros_on(tB.device, tB.rows, tB.cols, tB.dtype);
                    brotensor::conv_transpose1d_backward_bias(dY, N, C_out, L_out, dB);
                    s.accumulateGrad(o.in2, dB);
                }
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.convTranspose1d: ") + ex.what());
    }
}

// ---- layernorm(X, gamma, beta, opts?) --------------------------------------
Value js_tapeLayerNorm(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.layernorm");
    if (args.size() < 3) return ev::throwTypeError("DiffTape.layernorm: expects (X, gamma, beta, opts?)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.layernorm");
    brotensor::Tensor* gamma = requireTapeTensor(args[1], "DiffTape.layernorm");
    brotensor::Tensor* beta = requireTapeTensor(args[2], "DiffTape.layernorm");
    const ev::Options opts(args.size() >= 4 ? args[3] : ev::undefined(), "DiffTape.layernorm", {"eps"});
    const float eps = static_cast<float>(readOptDouble(opts, "eps", 1e-5));
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const int gSlot = st->ensureSlot(args[1], gamma);
        const int bSlot = st->ensureSlot(args[2], beta);
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[gSlot].requiresGrad || st->slots[bSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        struct Cache {
            brotensor::Tensor xhat;
            brotensor::Tensor mean;
            brotensor::Tensor rstd;
        };
        auto cache = std::make_shared<Cache>();
        cache->xhat = brotensor::Tensor::empty_on(X->device, X->rows, X->cols, X->dtype);
        cache->mean = brotensor::Tensor::empty_on(X->device, X->rows, 1, brotensor::Dtype::FP32);
        cache->rstd = brotensor::Tensor::empty_on(X->device, X->rows, 1, brotensor::Dtype::FP32);
        brotensor::layernorm_forward_batched_with_caches(*X, *gamma, *beta, *outPtr, cache->xhat, cache->mean, cache->rstd, eps);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::LayerNorm;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.in1 = gSlot;
            op.in2 = bSlot;
            op.scalar = eps;
            op.customBackward = [cache](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tX = *s.slots[o.in0].value;
                const auto& tG = *s.slots[o.in1].value;
                const auto& tB = *s.slots[o.in2].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                auto dG = brotensor::Tensor::zeros_on(tG.device, tG.rows, tG.cols, tG.dtype);
                auto dB = brotensor::Tensor::zeros_on(tB.device, tB.rows, tB.cols, tB.dtype);
                brotensor::layernorm_backward_batched_with_caches(dY, cache->xhat, tG, cache->rstd, dX, dG, dB);
                s.accumulateGrad(o.in0, dX);
                s.accumulateGrad(o.in1, dG);
                s.accumulateGrad(o.in2, dB);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.layernorm: ") + ex.what());
    }
}

// ---- rmsnorm(X, gamma, opts?) ----------------------------------------------
Value js_tapeRmsNorm(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.rmsnorm");
    if (args.size() < 2) return ev::throwTypeError("DiffTape.rmsnorm: expects (X, gamma, opts?)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.rmsnorm");
    brotensor::Tensor* gamma = requireTapeTensor(args[1], "DiffTape.rmsnorm");
    const ev::Options opts(args.size() >= 3 ? args[2] : ev::undefined(), "DiffTape.rmsnorm", {"eps"});
    const float eps = static_cast<float>(readOptDouble(opts, "eps", 1e-5));
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const int gSlot = st->ensureSlot(args[1], gamma);
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[gSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        brotensor::rms_norm_forward(*X, *gamma, eps, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::RmsNorm;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.in1 = gSlot;
            op.scalar = eps;
            op.customBackward = [eps](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tX = *s.slots[o.in0].value;
                const auto& tG = *s.slots[o.in1].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                auto dG = brotensor::Tensor::zeros_on(tG.device, tG.rows, tG.cols, tG.dtype);
                brotensor::rms_norm_backward(tX, tG, dY, eps, dX, dG);
                s.accumulateGrad(o.in0, dX);
                s.accumulateGrad(o.in1, dG);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.rmsnorm: ") + ex.what());
    }
}

// ---- groupNorm(X, gamma, beta, opts) ---------------------------------------
Value js_tapeGroupNorm(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.groupNorm");
    if (args.size() < 4 || !ev::isObject(args[3])) {
        return ev::throwTypeError("DiffTape.groupNorm: expects (X, gamma, beta, opts)");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.groupNorm");
    brotensor::Tensor* gamma = requireTapeTensor(args[1], "DiffTape.groupNorm");
    brotensor::Tensor* beta = requireTapeTensor(args[2], "DiffTape.groupNorm");
    const ev::Options opts(args[3], "DiffTape.groupNorm", {"N", "C", "H", "W", "numGroups", "groups", "eps"});
    const int N = readOptInt(opts, "N", 1);
    const int C = readOptInt(opts, "C", 1);
    const int H = readOptInt(opts, "H", 1);
    const int W = readOptInt(opts, "W", 1);
    const int numGroups = readOptInt(opts, "numGroups", readOptInt(opts, "groups", 1));
    const float eps = static_cast<float>(readOptDouble(opts, "eps", 1e-5));
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const int gSlot = st->ensureSlot(args[1], gamma);
        const int bSlot = st->ensureSlot(args[2], beta);
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[gSlot].requiresGrad || st->slots[bSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        brotensor::group_norm_forward(*X, *gamma, *beta, N, C, H, W, numGroups, eps, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.in1 = gSlot;
            op.in2 = bSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tX = *s.slots[o.in0].value;
                const auto& tG = *s.slots[o.in1].value;
                const auto& tB = *s.slots[o.in2].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                auto dG = brotensor::Tensor::zeros_on(tG.device, tG.rows, tG.cols, tG.dtype);
                auto dB = brotensor::Tensor::zeros_on(tB.device, tB.rows, tB.cols, tB.dtype);
                brotensor::group_norm_backward(tX, tG, dY, N, C, H, W, numGroups, eps, dX, dG, dB);
                s.accumulateGrad(o.in0, dX);
                s.accumulateGrad(o.in1, dG);
                s.accumulateGrad(o.in2, dB);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.groupNorm: ") + ex.what());
    }
}

// ---- batchNorm(X, gamma, beta, runningMean, runningVar, opts) --------------
Value js_tapeBatchNorm(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.batchNorm");
    if (args.size() < 6 || !ev::isObject(args[5])) {
        return ev::throwTypeError("DiffTape.batchNorm: expects (X, gamma, beta, runningMean, runningVar, opts)");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.batchNorm");
    brotensor::Tensor* gamma = requireTapeTensor(args[1], "DiffTape.batchNorm");
    brotensor::Tensor* beta = requireTapeTensor(args[2], "DiffTape.batchNorm");
    brotensor::Tensor* runMean = requireTapeTensor(args[3], "DiffTape.batchNorm");
    brotensor::Tensor* runVar = requireTapeTensor(args[4], "DiffTape.batchNorm");
    const ev::Options opts(args[5], "DiffTape.batchNorm", {"N", "C", "H", "W", "eps", "momentum"});
    const int N = readOptInt(opts, "N", 1);
    const int C = readOptInt(opts, "C", 1);
    const int H = readOptInt(opts, "H", 1);
    const int W = readOptInt(opts, "W", 1);
    const float eps = static_cast<float>(readOptDouble(opts, "eps", 1e-5));
    const float momentum = static_cast<float>(readOptDouble(opts, "momentum", 0.1));
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const int gSlot = st->ensureSlot(args[1], gamma);
        const int bSlot = st->ensureSlot(args[2], beta);
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[gSlot].requiresGrad || st->slots[bSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        struct Cache {
            brotensor::Tensor savedMean;
            brotensor::Tensor savedRstd;
        };
        auto cache = std::make_shared<Cache>();
        cache->savedMean = brotensor::Tensor::empty_on(X->device, C, 1, brotensor::Dtype::FP32);
        cache->savedRstd = brotensor::Tensor::empty_on(X->device, C, 1, brotensor::Dtype::FP32);
        brotensor::batch_norm_forward(*X, *gamma, *beta, *runMean, *runVar, N, C, H, W, eps, momentum,
                                      *outPtr, cache->savedMean, cache->savedRstd);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.in1 = gSlot;
            op.in2 = bSlot;
            op.customBackward = [cache, N, C, H, W](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tX = *s.slots[o.in0].value;
                const auto& tG = *s.slots[o.in1].value;
                const auto& tB = *s.slots[o.in2].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                auto dG = brotensor::Tensor::zeros_on(tG.device, tG.rows, tG.cols, tG.dtype);
                auto dB = brotensor::Tensor::zeros_on(tB.device, tB.rows, tB.cols, tB.dtype);
                brotensor::batch_norm_backward(tX, tG, cache->savedMean, cache->savedRstd, dY, N, C, H, W, dX, dG, dB);
                s.accumulateGrad(o.in0, dX);
                s.accumulateGrad(o.in1, dG);
                s.accumulateGrad(o.in2, dB);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.batchNorm: ") + ex.what());
    }
}

// ---- softmax(logits) -------------------------------------------------------
Value js_tapeSoftmax(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.softmax");
    if (args.empty()) return ev::throwTypeError("DiffTape.softmax: expects (logits)");
    brotensor::Tensor* logits = requireTapeTensor(args[0], "DiffTape.softmax");
    try {
        const int xSlot = st->ensureSlot(args[0], logits);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(logits->device, logits->rows, logits->cols, logits->dtype, outPtr);
        brotensor::softmax_forward(*logits, *outPtr, nullptr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.customBackward = [](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& probs = *s.slots[o.outSlot].value;
                const auto& dProbs = s.slots[o.outSlot].grad;
                auto dLogits = brotensor::Tensor::empty_on(probs.device, probs.rows, probs.cols, probs.dtype);
                brotensor::softmax_backward(probs, dProbs, dLogits);
                s.accumulateGrad(o.in0, dLogits);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.softmax: ") + ex.what());
    }
}

// ---- flashAttention(Q, K, V, opts) -----------------------------------------
Value js_tapeFlashAttention(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.flashAttention");
    if (args.size() < 3) return ev::throwTypeError("DiffTape.flashAttention: expects (Q, K, V, opts?)");
    brotensor::Tensor* Q = requireTapeTensor(args[0], "DiffTape.flashAttention");
    brotensor::Tensor* K = requireTapeTensor(args[1], "DiffTape.flashAttention");
    brotensor::Tensor* V = requireTapeTensor(args[2], "DiffTape.flashAttention");
    const ev::Options opts(args.size() >= 4 ? args[3] : ev::undefined(), "DiffTape.flashAttention", {"numHeads", "causal"});
    const int numHeads = readOptInt(opts, "numHeads", 1);
    const bool causal = readOptBool(opts, "causal", false);
    try {
        const int qSlot = st->ensureSlot(args[0], Q);
        const int kSlot = st->ensureSlot(args[1], K);
        const int vSlot = st->ensureSlot(args[2], V);
        const bool reqGrad = st->slots[qSlot].requiresGrad || st->slots[kSlot].requiresGrad || st->slots[vSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(Q->device, Q->rows, Q->cols, Q->dtype, outPtr);
        brotensor::flash_attention_forward(*Q, *K, *V, nullptr, numHeads, causal, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = qSlot;
            op.in1 = kSlot;
            op.in2 = vSlot;
            op.customBackward = [numHeads, causal](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& tQ = *s.slots[o.in0].value;
                const auto& tK = *s.slots[o.in1].value;
                const auto& tV = *s.slots[o.in2].value;
                const auto& tO = *s.slots[o.outSlot].value;
                const auto& dO = s.slots[o.outSlot].grad;
                auto dQ = brotensor::Tensor::empty_on(tQ.device, tQ.rows, tQ.cols, tQ.dtype);
                auto dK = brotensor::Tensor::empty_on(tK.device, tK.rows, tK.cols, tK.dtype);
                auto dV = brotensor::Tensor::empty_on(tV.device, tV.rows, tV.cols, tV.dtype);
                brotensor::flash_attention_backward(tQ, tK, tV, tO, dO, nullptr, numHeads, causal, dQ, dK, dV);
                s.accumulateGrad(o.in0, dQ);
                s.accumulateGrad(o.in1, dK);
                s.accumulateGrad(o.in2, dV);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.flashAttention: ") + ex.what());
    }
}

// ---- rope(X, opts) ---------------------------------------------------------
Value js_tapeRope(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.rope");
    if (args.size() < 2 || !ev::isObject(args[1])) {
        return ev::throwTypeError("DiffTape.rope: expects (X, { headDim, numHeads, seqOffset?, thetaBase? })");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.rope");
    const ev::Options opts(args[1], "DiffTape.rope", {"headDim", "numHeads", "seqOffset", "thetaBase"});
    const int headDim = readOptInt(opts, "headDim", X->cols);
    const int numHeads = readOptInt(opts, "numHeads", 1);
    const int seqOffset = readOptInt(opts, "seqOffset", 0);
    const float thetaBase = static_cast<float>(readOptDouble(opts, "thetaBase", 10000.0));
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        brotensor::rope_forward(*X, headDim, numHeads, seqOffset, thetaBase, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                auto dX = brotensor::Tensor::empty_on(dY.device, dY.rows, dY.cols, dY.dtype);
                brotensor::rope_backward(dY, headDim, numHeads, seqOffset, thetaBase, dX);
                s.accumulateGrad(o.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.rope: ") + ex.what());
    }
}

// ---- swiglu(X) / geglu(X, opts?) -------------------------------------------
Value js_tapeSwiglu(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.swiglu");
    if (args.empty()) return ev::throwTypeError("DiffTape.swiglu: expects (X)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.swiglu");
    if (X->cols % 2 != 0) return ev::throwRangeError("DiffTape.swiglu: X.cols must be even");
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols / 2, X->dtype, outPtr);
        brotensor::swiglu_forward(*X, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.customBackward = [](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[o.in0].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::swiglu_backward(tX, s.slots[o.outSlot].grad, dX);
                s.accumulateGrad(o.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.swiglu: ") + ex.what());
    }
}

Value js_tapeGeglu(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.geglu");
    if (args.empty()) return ev::throwTypeError("DiffTape.geglu: expects (X, opts?)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.geglu");
    if (X->cols % 2 != 0) return ev::throwRangeError("DiffTape.geglu: X.cols must be even");
    const ev::Options opts(args.size() >= 2 ? args[1] : ev::undefined(), "DiffTape.geglu", {"exact"});
    const bool exact = readOptBool(opts, "exact", false);
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols / 2, X->dtype, outPtr);
        if (exact) brotensor::geglu_exact_forward(*X, *outPtr);
        else brotensor::geglu_forward(*X, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.customBackward = [exact](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[o.in0].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                if (exact) brotensor::geglu_exact_backward(tX, s.slots[o.outSlot].grad, dX);
                else brotensor::geglu_backward(tX, s.slots[o.outSlot].grad, dX);
                s.accumulateGrad(o.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.geglu: ") + ex.what());
    }
}

// ---- gatherRows(table, idx) / embedding ------------------------------------
Value js_tapeGatherRows(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.gatherRows");
    if (args.size() < 2) return ev::throwTypeError("DiffTape.gatherRows: expects (table, idxTensor)");
    brotensor::Tensor* table = requireTapeTensor(args[0], "DiffTape.gatherRows");
    brotensor::Tensor* idx = requireTapeTensor(args[1], "DiffTape.gatherRows");
    try {
        const int tSlot = st->ensureSlot(args[0], table);
        const bool reqGrad = st->slots[tSlot].requiresGrad;
        const int nIdx = idx->size();
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(table->device, nIdx, table->cols, table->dtype, outPtr);
        brotensor::gather_rows(*table, *idx, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            auto savedIdx = std::make_shared<brotensor::Tensor>(idx->clone());
            const int tableRows = table->rows;
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = tSlot;
            op.customBackward = [savedIdx, tableRows](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tTab = *s.slots[o.in0].value;
                auto dTable = brotensor::Tensor::zeros_on(tTab.device, tTab.rows, tTab.cols, tTab.dtype);
                brotensor::scatter_rows_add(dY, *savedIdx, tableRows, dTable);
                s.accumulateGrad(o.in0, dTable);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.gatherRows: ") + ex.what());
    }
}

// ---- l2Norm(X, opts) -------------------------------------------------------
Value js_tapeL2Norm(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.l2Norm");
    if (args.empty()) return ev::throwTypeError("DiffTape.l2Norm: expects (X, opts?)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.l2Norm");
    const ev::Options opts(args.size() >= 2 ? args[1] : ev::undefined(), "DiffTape.l2Norm", {"headDim", "numHeads", "eps"});
    const int headDim = readOptInt(opts, "headDim", X->cols);
    const int numHeads = readOptInt(opts, "numHeads", 1);
    const float eps = static_cast<float>(readOptDouble(opts, "eps", 1e-6));
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        brotensor::l2_norm_forward(*X, headDim, numHeads, eps, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[o.in0].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::l2_norm_backward(tX, headDim, numHeads, eps, s.slots[o.outSlot].grad, dX);
                s.accumulateGrad(o.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.l2Norm: ") + ex.what());
    }
}

// ---- resblock(X, paramsObj, opts) ------------------------------------------
Value js_tapeResblock(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.resblock");
    if (args.size() < 3 || !ev::isObject(args[1]) || !ev::isObject(args[2])) {
        return ev::throwTypeError("DiffTape.resblock: expects (X, { gamma1, beta1, W1, b1?, tEmbShift?, gamma2, beta2, W2, b2?, Wskip?, bskip? }, opts)");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.resblock");
    const ev::Options params(args[1], "DiffTape.resblock",
                             {"gamma1", "beta1", "W1", "b1", "tEmbShift", "gamma2", "beta2", "W2", "b2", "Wskip", "bskip"});
    const ev::Options opts(args[2], "DiffTape.resblock",
                           {"N", "C_in", "cIn", "C_out", "cOut", "H", "W", "numGroups", "groups", "eps"});
    auto reqField = [&](const char* k) -> std::pair<Value, brotensor::Tensor*> {
        Value v = params.get(k);
        return {v, requireTapeTensor(v, "DiffTape.resblock")};
    };
    auto optField = [&](const char* k) -> std::pair<Value, brotensor::Tensor*> {
        Value v = params.get(k);
        return {v, optTapeTensor(v, "DiffTape.resblock")};
    };

    auto [g1V, g1] = reqField("gamma1");
    auto [b1V, b1] = reqField("beta1");
    auto [w1V, w1] = reqField("W1");
    auto [bias1V, bias1] = optField("b1");
    auto [tsV, ts] = optField("tEmbShift");
    auto [g2V, g2] = reqField("gamma2");
    auto [b2V, b2] = reqField("beta2");
    auto [w2V, w2] = reqField("W2");
    auto [bias2V, bias2] = optField("b2");
    auto [wsV, ws] = optField("Wskip");
    auto [bsV, bs] = optField("bskip");

    const int N = readOptInt(opts, "N", 1);
    const int C_in = readOptInt(opts, "C_in", readOptInt(opts, "cIn", 1));
    const int C_out = readOptInt(opts, "C_out", readOptInt(opts, "cOut", C_in));
    const int H = readOptInt(opts, "H", 1);
    const int W = readOptInt(opts, "W", 1);
    const int numGroups = readOptInt(opts, "numGroups", readOptInt(opts, "groups", 1));
    const float eps = static_cast<float>(readOptDouble(opts, "eps", 1e-5));

    try {
        struct Slots { int x, g1, b1, w1, bias1, ts, g2, b2, w2, bias2, ws, bs; };
        Slots sl{
            st->ensureSlot(args[0], X),
            st->ensureSlot(g1V, g1), st->ensureSlot(b1V, b1), st->ensureSlot(w1V, w1),
            bias1 ? st->ensureSlot(bias1V, bias1) : -1,
            ts ? st->ensureSlot(tsV, ts) : -1,
            st->ensureSlot(g2V, g2), st->ensureSlot(b2V, b2), st->ensureSlot(w2V, w2),
            bias2 ? st->ensureSlot(bias2V, bias2) : -1,
            ws ? st->ensureSlot(wsV, ws) : -1,
            bs ? st->ensureSlot(bsV, bs) : -1,
        };
        auto req = [&](int id) { return id >= 0 && st->slots[id].requiresGrad; };
        const bool reqGrad = req(sl.x) || req(sl.g1) || req(sl.b1) || req(sl.w1) || req(sl.bias1) ||
                             req(sl.ts) || req(sl.g2) || req(sl.b2) || req(sl.w2) || req(sl.bias2) ||
                             req(sl.ws) || req(sl.bs);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C_out, H * W, X->dtype, outPtr);
        brotensor::resblock_forward(*X, *g1, *b1, *w1, bias1, ts, *g2, *b2, *w2, bias2, ws, bs,
                                    N, C_in, C_out, H, W, numGroups, eps, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                auto valOf = [&](int id) -> const brotensor::Tensor* { return id >= 0 ? s.slots[id].value : nullptr; };
                auto mkZero = [&](int id) {
                    const auto* t = valOf(id);
                    return t ? brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype) : brotensor::Tensor();
                };
                auto dX = mkZero(sl.x), dG1 = mkZero(sl.g1), dB1 = mkZero(sl.b1), dW1 = mkZero(sl.w1);
                auto db1 = mkZero(sl.bias1), dTs = mkZero(sl.ts);
                auto dG2 = mkZero(sl.g2), dB2 = mkZero(sl.b2), dW2 = mkZero(sl.w2);
                auto db2 = mkZero(sl.bias2), dWs = mkZero(sl.ws), dBs = mkZero(sl.bs);
                brotensor::resblock_backward(
                    *valOf(sl.x), *valOf(sl.g1), *valOf(sl.b1), *valOf(sl.w1), valOf(sl.bias1), valOf(sl.ts),
                    *valOf(sl.g2), *valOf(sl.b2), *valOf(sl.w2), valOf(sl.bias2), valOf(sl.ws), valOf(sl.bs),
                    N, C_in, C_out, H, W, numGroups, eps, s.slots[o.outSlot].grad,
                    dX, dG1, dB1, dW1, sl.bias1 >= 0 ? &db1 : nullptr, sl.ts >= 0 ? &dTs : nullptr,
                    dG2, dB2, dW2, sl.bias2 >= 0 ? &db2 : nullptr,
                    sl.ws >= 0 ? &dWs : nullptr, sl.bs >= 0 ? &dBs : nullptr);
                s.accumulateGrad(sl.x, dX); s.accumulateGrad(sl.g1, dG1); s.accumulateGrad(sl.b1, dB1);
                s.accumulateGrad(sl.w1, dW1); if (sl.bias1 >= 0) s.accumulateGrad(sl.bias1, db1);
                if (sl.ts >= 0) s.accumulateGrad(sl.ts, dTs);
                s.accumulateGrad(sl.g2, dG2); s.accumulateGrad(sl.b2, dB2); s.accumulateGrad(sl.w2, dW2);
                if (sl.bias2 >= 0) s.accumulateGrad(sl.bias2, db2);
                if (sl.ws >= 0) s.accumulateGrad(sl.ws, dWs);
                if (sl.bs >= 0) s.accumulateGrad(sl.bs, dBs);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.resblock: ") + ex.what());
    }
}

} // namespace

void registerDiffTapeNnMethods(ev::ObjectBuilder& b) {
    b.def("matmul", 2, js_tapeMatmul);
    b.def("conv2d", 4, js_tapeConv2d);
    b.def("convTranspose2d", 4, js_tapeConvTranspose2d);
    b.def("convTranspose1d", 4, js_tapeConvTranspose1d);
    b.def("layernorm", 4, js_tapeLayerNorm);
    b.def("rmsnorm", 3, js_tapeRmsNorm);
    b.def("groupNorm", 4, js_tapeGroupNorm);
    b.def("batchNorm", 6, js_tapeBatchNorm);
    b.def("softmax", 1, js_tapeSoftmax);
    b.def("flashAttention", 4, js_tapeFlashAttention);
    b.def("rope", 2, js_tapeRope);
    b.def("swiglu", 1, js_tapeSwiglu);
    b.def("geglu", 2, js_tapeGeglu);
    b.def("gatherRows", 2, js_tapeGatherRows);
    b.def("embedding", 2, js_tapeGatherRows);
    b.def("l2Norm", 2, js_tapeL2Norm);
    b.def("resblock", 3, js_tapeResblock);
}

} // namespace bro::bronze_host::diff_tape_detail
