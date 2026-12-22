// Differentiable elementwise math/activations, spatial/pooling/shape ops,
// reductions, and spectral audio (FFT/STFT) ops for DiffTape.

#include "bronze_host/host_diff_tape_internal.h"
#include "embed/embed_object_builder.h"

#include <cmath>
#include <memory>

namespace bro::bronze_host::diff_tape_detail {

namespace {

brotensor::Tensor* optTensor(Value v, const char* fnName) {
    if (ev::isNull(v) || ev::isUndefined(v)) return nullptr;
    return requireTapeTensor(v, fnName);
}

// ---- Elementwise unary ops with direct brotensor backward kernels ----------
enum class ElemUnaryKind : uint8_t {
    Exp, Log, Sin, Cos, Rsqrt, Sqrt, Neg, Abs, GeluExact, QuickGelu, LeakyRelu, Elu, PixelNorm
};

Value runElemUnary(Value self, std::span<const Value> args, ElemUnaryKind k, const char* fnName, float param = 0.0f) {
    DiffTapeState* st = tapeOf(self, fnName);
    if (args.empty()) return ev::throwTypeError(std::string(fnName) + ": expects (X)");
    brotensor::Tensor* X = requireTapeTensor(args[0], fnName);
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        switch (k) {
            case ElemUnaryKind::Exp: brotensor::exp_forward(*X, *outPtr); break;
            case ElemUnaryKind::Log: brotensor::log_forward(*X, *outPtr); break;
            case ElemUnaryKind::Sin: brotensor::sin_forward(*X, *outPtr); break;
            case ElemUnaryKind::Cos: brotensor::cos_forward(*X, *outPtr); break;
            case ElemUnaryKind::Rsqrt: brotensor::rsqrt_forward(*X, *outPtr); break;
            case ElemUnaryKind::Sqrt: brotensor::sqrt_forward(*X, *outPtr); break;
            case ElemUnaryKind::Neg: brotensor::neg_forward(*X, *outPtr); break;
            case ElemUnaryKind::Abs: brotensor::abs_forward(*X, *outPtr); break;
            case ElemUnaryKind::GeluExact: brotensor::gelu_exact_forward(*X, *outPtr); break;
            case ElemUnaryKind::QuickGelu: brotensor::quick_gelu_forward(*X, *outPtr); break;
            case ElemUnaryKind::LeakyRelu: brotensor::leaky_relu_forward(*X, param, *outPtr); break;
            case ElemUnaryKind::Elu: brotensor::elu_forward(*X, param, *outPtr); break;
            case ElemUnaryKind::PixelNorm: brotensor::pixel_norm_forward(*X, param, *outPtr); break;
        }
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.customBackward = [k, param](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[o.in0].value;
                const auto& tY = *s.slots[o.outSlot].value;
                const auto& dY = s.slots[o.outSlot].grad;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                switch (k) {
                    case ElemUnaryKind::Exp: brotensor::exp_backward(tX, dY, dX); break;
                    case ElemUnaryKind::Log: brotensor::log_backward(tX, dY, dX); break;
                    case ElemUnaryKind::Sin: brotensor::sin_backward(tX, dY, dX); break;
                    case ElemUnaryKind::Cos: brotensor::cos_backward(tX, dY, dX); break;
                    case ElemUnaryKind::Rsqrt: brotensor::rsqrt_backward(tY, dY, dX); break;
                    case ElemUnaryKind::Sqrt: {
                        // dX = dY / max(2 * Y, 1e-12)
                        auto denom = tY.clone();
                        brotensor::scale_inplace(denom, 2.0f);
                        brotensor::clamp(denom, 1e-12f, 1e30f);
                        dX = dY.clone();
                        brotensor::div_inplace(dX, denom);
                        break;
                    }
                    case ElemUnaryKind::Neg: brotensor::neg_forward(dY, dX); break;
                    case ElemUnaryKind::Abs: {
                        // sign(X) * dY via safe X / max(|X|, 1e-12)
                        auto denom = tY.clone();
                        brotensor::clamp(denom, 1e-12f, 1e30f);
                        dX = tX.clone();
                        brotensor::div_inplace(dX, denom);
                        brotensor::mul_inplace(dX, dY);
                        break;
                    }
                    case ElemUnaryKind::GeluExact: brotensor::gelu_exact_backward(tX, dY, dX); break;
                    case ElemUnaryKind::QuickGelu: brotensor::quick_gelu_backward(tX, dY, dX); break;
                    case ElemUnaryKind::LeakyRelu: brotensor::leaky_relu_backward(tX, dY, param, dX); break;
                    case ElemUnaryKind::Elu: brotensor::elu_backward(tX, dY, param, dX); break;
                    case ElemUnaryKind::PixelNorm: brotensor::pixel_norm_backward(tX, dY, param, dX); break;
                }
                s.accumulateGrad(o.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string(fnName) + ": " + ex.what());
    }
}

Value js_tapeExp(Value s, std::span<const Value> a) { return runElemUnary(s, a, ElemUnaryKind::Exp, "DiffTape.exp"); }
Value js_tapeLog(Value s, std::span<const Value> a) { return runElemUnary(s, a, ElemUnaryKind::Log, "DiffTape.log"); }
Value js_tapeSin(Value s, std::span<const Value> a) { return runElemUnary(s, a, ElemUnaryKind::Sin, "DiffTape.sin"); }
Value js_tapeCos(Value s, std::span<const Value> a) { return runElemUnary(s, a, ElemUnaryKind::Cos, "DiffTape.cos"); }
Value js_tapeSqrt(Value s, std::span<const Value> a) { return runElemUnary(s, a, ElemUnaryKind::Sqrt, "DiffTape.sqrt"); }
Value js_tapeRsqrt(Value s, std::span<const Value> a) { return runElemUnary(s, a, ElemUnaryKind::Rsqrt, "DiffTape.rsqrt"); }
Value js_tapeNeg(Value s, std::span<const Value> a) { return runElemUnary(s, a, ElemUnaryKind::Neg, "DiffTape.neg"); }
Value js_tapeAbs(Value s, std::span<const Value> a) { return runElemUnary(s, a, ElemUnaryKind::Abs, "DiffTape.abs"); }
Value js_tapeGeluExact(Value s, std::span<const Value> a) { return runElemUnary(s, a, ElemUnaryKind::GeluExact, "DiffTape.geluExact"); }
Value js_tapeQuickGelu(Value s, std::span<const Value> a) { return runElemUnary(s, a, ElemUnaryKind::QuickGelu, "DiffTape.quickGelu"); }
Value js_tapeLeakyRelu(Value s, std::span<const Value> a) {
    float slope = (a.size() >= 2 && ev::isNumber(a[1])) ? static_cast<float>(ev::toDouble(a[1])) : 0.01f;
    return runElemUnary(s, a, ElemUnaryKind::LeakyRelu, "DiffTape.leakyRelu", slope);
}
Value js_tapeElu(Value s, std::span<const Value> a) {
    float alpha = (a.size() >= 2 && ev::isNumber(a[1])) ? static_cast<float>(ev::toDouble(a[1])) : 1.0f;
    return runElemUnary(s, a, ElemUnaryKind::Elu, "DiffTape.elu", alpha);
}
Value js_tapePixelNorm(Value s, std::span<const Value> a) {
    float eps = (a.size() >= 2 && ev::isNumber(a[1])) ? static_cast<float>(ev::toDouble(a[1])) : 1e-8f;
    return runElemUnary(s, a, ElemUnaryKind::PixelNorm, "DiffTape.pixelNorm", eps);
}

// ---- div(A, B) -------------------------------------------------------------
Value js_tapeDiv(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.div");
    if (args.size() < 2) return ev::throwTypeError("DiffTape.div: expects (A, B)");
    brotensor::Tensor* A = requireTapeTensor(args[0], "DiffTape.div");
    brotensor::Tensor* B = requireTapeTensor(args[1], "DiffTape.div");
    if (A->rows != B->rows || A->cols != B->cols) return ev::throwRangeError("DiffTape.div: shape mismatch");
    try {
        const int aSlot = st->ensureSlot(args[0], A);
        const int bSlot = st->ensureSlot(args[1], B);
        const bool reqGrad = st->slots[aSlot].requiresGrad || st->slots[bSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(A->device, A->rows, A->cols, A->dtype, outPtr);
        *outPtr = A->clone();
        brotensor::div_inplace(*outPtr, *B);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = aSlot;
            op.in1 = bSlot;
            op.customBackward = [](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& dY = s.slots[o.outSlot].grad;
                const auto& tA = *s.slots[o.in0].value;
                const auto& tB = *s.slots[o.in1].value;
                if (s.slots[o.in0].requiresGrad) {
                    auto dA = dY.clone();
                    brotensor::div_inplace(dA, tB);
                    s.accumulateGrad(o.in0, dA);
                }
                if (s.slots[o.in1].requiresGrad) {
                    auto b2 = tB.clone();
                    brotensor::mul_inplace(b2, tB);
                    auto dB = dY.clone();
                    brotensor::mul_inplace(dB, tA);
                    brotensor::div_inplace(dB, b2);
                    brotensor::scale_inplace(dB, -1.0f);
                    s.accumulateGrad(o.in1, dB);
                }
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.div: ") + ex.what());
    }
}

// ---- pow(X, exponent) ------------------------------------------------------
Value js_tapePow(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.pow");
    if (args.size() < 2 || !ev::isNumber(args[1])) {
        return ev::throwTypeError("DiffTape.pow: expects (X, exponent)");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.pow");
    const float p = static_cast<float>(ev::toDouble(args[1]));
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        brotensor::pow_scalar_forward(*X, p, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.customBackward = [p](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[o.in0].value;
                const auto& dY = s.slots[o.outSlot].grad;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::pow_scalar_forward(tX, p - 1.0f, dX);
                brotensor::scale_inplace(dX, p);
                brotensor::mul_inplace(dX, dY);
                s.accumulateGrad(o.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.pow: ") + ex.what());
    }
}

// ---- snake(X, alpha, betaOrNull, opts) -------------------------------------
Value js_tapeSnake(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.snake");
    if (args.size() < 4 || !ev::isObject(args[3])) {
        return ev::throwTypeError("DiffTape.snake: expects (X, alpha, betaOrNull, { N, C, L })");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.snake");
    brotensor::Tensor* alpha = requireTapeTensor(args[1], "DiffTape.snake");
    brotensor::Tensor* beta = optTensor(args[2], "DiffTape.snake");
    const ev::Options o(args[3], "DiffTape.snake", {"N", "C", "L"});
    const int N = readOptInt(o, "N", 1);
    const int C = readOptInt(o, "C", 1);
    const int L = readOptInt(o, "L", 1);
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const int aSlot = st->ensureSlot(args[1], alpha);
        const int bSlot = beta ? st->ensureSlot(args[2], beta) : -1;
        const bool reqGrad = st->slots[xSlot].requiresGrad || st->slots[aSlot].requiresGrad ||
                             (bSlot >= 0 && st->slots[bSlot].requiresGrad);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        brotensor::snake_forward(*X, *alpha, beta, N, C, L, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.in1 = aSlot;
            op.in2 = bSlot;
            op.customBackward = [N, C, L](DiffTapeState& s, const TapeOp& o, std::string*) -> bool {
                if (!s.slots[o.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[o.in0].value;
                const auto& tA = *s.slots[o.in1].value;
                const auto* tB = o.in2 >= 0 ? s.slots[o.in2].value : nullptr;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                auto dA = brotensor::Tensor::zeros_on(tA.device, tA.rows, tA.cols, tA.dtype);
                brotensor::Tensor dB;
                if (tB) dB = brotensor::Tensor::zeros_on(tB->device, tB->rows, tB->cols, tB->dtype);
                brotensor::snake_backward(tX, tA, tB, s.slots[o.outSlot].grad, N, C, L, dX, dA, tB ? &dB : nullptr);
                s.accumulateGrad(o.in0, dX);
                s.accumulateGrad(o.in1, dA);
                if (tB) s.accumulateGrad(o.in2, dB);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.snake: ") + ex.what());
    }
}

// ---- Spatial 2D ops: pad2d, slice2d, interp2d, maxPool2d, adaptiveAvgPool2d
Value js_tapePad2d(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.pad2d");
    if (args.size() < 2 || !ev::isObject(args[1])) return ev::throwTypeError("DiffTape.pad2d: expects (X, opts)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.pad2d");
    const ev::Options o(args[1], "DiffTape.pad2d",
                        {"N", "C", "H", "W", "padTop", "padBottom", "padLeft", "padRight", "mode"});
    const int N = readOptInt(o, "N", 1), C = readOptInt(o, "C", 1);
    const int H = readOptInt(o, "H", 1), W = readOptInt(o, "W", 1);
    const int pT = readOptInt(o, "padTop", 0), pB = readOptInt(o, "padBottom", 0);
    const int pL = readOptInt(o, "padLeft", 0), pR = readOptInt(o, "padRight", 0);
    const int mode = readOptInt(o, "mode", 0);
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C, (H + pT + pB) * (W + pL + pR), X->dtype, outPtr);
        brotensor::pad2d_forward(*X, N, C, H, W, pT, pB, pL, pR, mode, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = xSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[op2.in0].value;
                auto dX = brotensor::Tensor::zeros_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::pad2d_backward(s.slots[op2.outSlot].grad, N, C, H, W, pT, pB, pL, pR, mode, dX);
                s.accumulateGrad(op2.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.pad2d: ") + ex.what());
    }
}

Value js_tapeSlice2d(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.slice2d");
    if (args.size() < 2 || !ev::isObject(args[1])) return ev::throwTypeError("DiffTape.slice2d: expects (X, opts)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.slice2d");
    const ev::Options o(args[1], "DiffTape.slice2d", {"N", "C", "H", "W", "h0", "w0", "H_out", "W_out"});
    const int N = readOptInt(o, "N", 1), C = readOptInt(o, "C", 1);
    const int H = readOptInt(o, "H", 1), W = readOptInt(o, "W", 1);
    const int h0 = readOptInt(o, "h0", 0), w0 = readOptInt(o, "w0", 0);
    const int Ho = readOptInt(o, "H_out", H), Wo = readOptInt(o, "W_out", W);
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C, Ho * Wo, X->dtype, outPtr);
        brotensor::slice2d_forward(*X, N, C, H, W, h0, w0, Ho, Wo, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = xSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[op2.in0].value;
                auto dX = brotensor::Tensor::zeros_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::slice2d_backward(s.slots[op2.outSlot].grad, N, C, H, W, h0, w0, Ho, Wo, dX);
                s.accumulateGrad(op2.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.slice2d: ") + ex.what());
    }
}

Value js_tapeInterp2d(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.interp2d");
    if (args.size() < 2 || !ev::isObject(args[1])) return ev::throwTypeError("DiffTape.interp2d: expects (X, opts)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.interp2d");
    const ev::Options o(args[1], "DiffTape.interp2d", {"N", "C", "H", "W", "H_in", "W_in", "H_out", "W_out", "mode"});
    const int N = readOptInt(o, "N", 1), C = readOptInt(o, "C", 1);
    const int Hi = readOptInt(o, "H_in", readOptInt(o, "H", 1));
    const int Wi = readOptInt(o, "W_in", readOptInt(o, "W", 1));
    const int Ho = readOptInt(o, "H_out", Hi * 2), Wo = readOptInt(o, "W_out", Wi * 2);
    const int mode = readOptInt(o, "mode", 1); // 0=nearest, 1=bilinear, 2=bicubic
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C, Ho * Wo, X->dtype, outPtr);
        brotensor::interp2d_forward(*X, N, C, Hi, Wi, Ho, Wo, mode, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = xSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[op2.in0].value;
                auto dX = brotensor::Tensor::zeros_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::interp2d_backward(s.slots[op2.outSlot].grad, N, C, Hi, Wi, Ho, Wo, mode, dX);
                s.accumulateGrad(op2.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.interp2d: ") + ex.what());
    }
}

Value js_tapeMaxPool2d(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.maxPool2d");
    if (args.size() < 2 || !ev::isObject(args[1])) return ev::throwTypeError("DiffTape.maxPool2d: expects (X, opts)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.maxPool2d");
    const ev::Options o(args[1], "DiffTape.maxPool2d", {"N", "C", "H", "W", "kH", "kW", "strideH", "strideW", "padH", "padW"});
    const int N = readOptInt(o, "N", 1), C = readOptInt(o, "C", 1);
    const int H = readOptInt(o, "H", 1), W = readOptInt(o, "W", 1);
    const int kH = readOptInt(o, "kH", 2), kW = readOptInt(o, "kW", 2);
    const int sH = readOptInt(o, "strideH", kH), sW = readOptInt(o, "strideW", kW);
    const int pH = readOptInt(o, "padH", 0), pW = readOptInt(o, "padW", 0);
    const int Ho = (H + 2 * pH - kH) / sH + 1, Wo = (W + 2 * pW - kW) / sW + 1;
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C, Ho * Wo, X->dtype, outPtr);
        auto idxBuf = std::make_shared<brotensor::Tensor>(
            brotensor::Tensor::empty_on(X->device, N * C, Ho * Wo, brotensor::Dtype::INT32));
        brotensor::max_pool2d_forward(*X, N, C, H, W, kH, kW, sH, sW, pH, pW, *outPtr, *idxBuf);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = xSlot;
            op.customBackward = [idxBuf, N, C, H, W, Ho, Wo](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[op2.in0].value;
                auto dX = brotensor::Tensor::zeros_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::max_pool2d_backward(s.slots[op2.outSlot].grad, *idxBuf, N, C, H, W, Ho, Wo, dX);
                s.accumulateGrad(op2.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.maxPool2d: ") + ex.what());
    }
}

Value js_tapeAdaptiveAvgPool2d(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.adaptiveAvgPool2d");
    if (args.size() < 2 || !ev::isObject(args[1])) return ev::throwTypeError("DiffTape.adaptiveAvgPool2d: expects (X, opts)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.adaptiveAvgPool2d");
    const ev::Options o(args[1], "DiffTape.adaptiveAvgPool2d", {"N", "C", "H", "W", "H_out", "W_out"});
    const int N = readOptInt(o, "N", 1), C = readOptInt(o, "C", 1);
    const int H = readOptInt(o, "H", 1), W = readOptInt(o, "W", 1);
    const int Ho = readOptInt(o, "H_out", 1), Wo = readOptInt(o, "W_out", 1);
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C, Ho * Wo, X->dtype, outPtr);
        brotensor::adaptive_avg_pool2d_forward(*X, N, C, H, W, Ho, Wo, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = xSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[op2.in0].value;
                auto dX = brotensor::Tensor::zeros_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::adaptive_avg_pool2d_backward(s.slots[op2.outSlot].grad, N, C, H, W, Ho, Wo, dX);
                s.accumulateGrad(op2.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.adaptiveAvgPool2d: ") + ex.what());
    }
}

// ---- concatRows(tensors[]) & nchwToSequence / sequenceToNchw ---------------
Value js_tapeConcatRows(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.concatRows");
    if (args.empty() || !ev::isObject(args[0])) return ev::throwTypeError("DiffTape.concatRows: expects (tensorsArray)");
    ev::Persistent arr(args[0]);
    const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(arr.get(), "length")));
    if (n == 0) return ev::throwRangeError("DiffTape.concatRows: empty array");
    try {
        std::vector<const brotensor::Tensor*> ptrs;
        std::vector<int> slots;
        int totalRows = 0, cols = 0;
        brotensor::Device dev = brotensor::Device::CPU;
        brotensor::Dtype dt = brotensor::Dtype::FP32;
        bool reqGrad = false;
        for (uint32_t i = 0; i < n; ++i) {
            Value el = ev::getElement(arr.get(), i);
            brotensor::Tensor* t = requireTapeTensor(el, "DiffTape.concatRows");
            if (i == 0) { cols = t->cols; dev = t->device; dt = t->dtype; }
            else if (t->cols != cols) return ev::throwRangeError("DiffTape.concatRows: cols must match");
            totalRows += t->rows;
            int sl = st->ensureSlot(el, t);
            if (st->slots[sl].requiresGrad) reqGrad = true;
            ptrs.push_back(t);
            slots.push_back(sl);
        }
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(dev, totalRows, cols, dt, outPtr);
        int off = 0;
        for (const auto* p : ptrs) {
            const int cnt = p->size();
            if (cnt > 0) brotensor::copy_d2d(*p, 0, *outPtr, off, cnt);
            off += cnt;
        }
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot;
            op.customBackward = [slots](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& dY = s.slots[op2.outSlot].grad;
                std::vector<brotensor::Tensor> dParts;
                std::vector<brotensor::Tensor*> dPartPtrs;
                dParts.reserve(slots.size());
                for (int sl : slots) {
                    const auto& t = *s.slots[sl].value;
                    dParts.push_back(brotensor::Tensor::empty_on(t.device, t.rows, t.cols, t.dtype));
                }
                for (auto& dp : dParts) dPartPtrs.push_back(&dp);
                brotensor::split_rows(dY, dPartPtrs);
                for (size_t i = 0; i < slots.size(); ++i) s.accumulateGrad(slots[i], dParts[i]);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.concatRows: ") + ex.what());
    }
}

Value js_tapeNchwToSeq(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.nchwToSequence");
    if (args.size() < 2 || !ev::isObject(args[1])) return ev::throwTypeError("DiffTape.nchwToSequence: expects (X, { N, C, H, W })");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.nchwToSequence");
    const ev::Options o(args[1], "DiffTape.nchwToSequence", {"N", "C", "H", "W"});
    const int N = readOptInt(o, "N", 1), C = readOptInt(o, "C", 1);
    const int H = readOptInt(o, "H", 1), W = readOptInt(o, "W", 1);
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * H * W, C, X->dtype, outPtr);
        brotensor::nchw_to_sequence(*X, N, C, H, W, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = xSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[op2.in0].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::sequence_to_nchw(s.slots[op2.outSlot].grad, N, C, H, W, dX);
                s.accumulateGrad(op2.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.nchwToSequence: ") + ex.what());
    }
}

Value js_tapeSeqToNchw(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.sequenceToNchw");
    if (args.size() < 2 || !ev::isObject(args[1])) return ev::throwTypeError("DiffTape.sequenceToNchw: expects (X, { N, C, H, W })");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.sequenceToNchw");
    const ev::Options o(args[1], "DiffTape.sequenceToNchw", {"N", "C", "H", "W"});
    const int N = readOptInt(o, "N", 1), C = readOptInt(o, "C", 1);
    const int H = readOptInt(o, "H", 1), W = readOptInt(o, "W", 1);
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, N * C, H * W, X->dtype, outPtr);
        brotensor::sequence_to_nchw(*X, N, C, H, W, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = xSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[op2.in0].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::nchw_to_sequence(s.slots[op2.outSlot].grad, N, C, H, W, dX);
                s.accumulateGrad(op2.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.sequenceToNchw: ") + ex.what());
    }
}

// ---- Spectral audio ops: rfft, irfft, stft, istft, complexMul, complexAbs --
Value js_tapeRfft(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.rfft");
    if (args.empty()) return ev::throwTypeError("DiffTape.rfft: expects (X)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.rfft");
    const int L = X->cols;
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, (L / 2 + 1) * 2, X->dtype, outPtr);
        brotensor::rfft(*X, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = xSlot;
            op.customBackward = [L](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[op2.in0].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::rfft_backward(s.slots[op2.outSlot].grad, L, dX);
                s.accumulateGrad(op2.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.rfft: ") + ex.what());
    }
}

Value js_tapeIrfft(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.irfft");
    if (args.size() < 2 || !ev::isNumber(args[1])) return ev::throwTypeError("DiffTape.irfft: expects (X, len)");
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.irfft");
    const int L = static_cast<int>(ev::toDouble(args[1]));
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const bool reqGrad = st->slots[xSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, L, X->dtype, outPtr);
        brotensor::irfft(*X, L, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = xSlot;
            op.customBackward = [](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tX = *s.slots[op2.in0].value;
                auto dX = brotensor::Tensor::empty_on(tX.device, tX.rows, tX.cols, tX.dtype);
                brotensor::irfft_backward(s.slots[op2.outSlot].grad, dX);
                s.accumulateGrad(op2.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.irfft: ") + ex.what());
    }
}

Value js_tapeStft(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.stft");
    if (args.size() < 3 || !ev::isObject(args[2])) {
        return ev::throwTypeError("DiffTape.stft: expects (signal, window, { N?, nFft, hopLength, winLength?, center?, normalized? })");
    }
    brotensor::Tensor* sig = requireTapeTensor(args[0], "DiffTape.stft");
    brotensor::Tensor* win = requireTapeTensor(args[1], "DiffTape.stft");
    const ev::Options o(args[2], "DiffTape.stft", {"N", "nFft", "hopLength", "winLength", "center", "normalized"});
    const int N = readOptInt(o, "N", sig->rows);
    const int sigLen = sig->cols;
    const int nFft = readOptInt(o, "nFft", 256);
    const int hop = readOptInt(o, "hopLength", nFft / 4);
    const int winLen = readOptInt(o, "winLength", nFft);
    const bool center = readOptBool(o, "center", true);
    const bool normalized = readOptBool(o, "normalized", false);
    const int padLen = center ? (sigLen + nFft) : sigLen;
    const int nFrames = (padLen - nFft) / hop + 1;
    const int nFreqs = nFft / 2 + 1;
    try {
        const int sSlot = st->ensureSlot(args[0], sig);
        const bool reqGrad = st->slots[sSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(sig->device, N * nFreqs, nFrames * 2, sig->dtype, outPtr);
        brotensor::stft(*sig, *win, N, nFft, hop, winLen, center, normalized, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            auto savedWin = std::make_shared<brotensor::Tensor>(win->clone());
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = sSlot;
            op.customBackward = [=](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tS = *s.slots[op2.in0].value;
                auto dS = brotensor::Tensor::zeros_on(tS.device, tS.rows, tS.cols, tS.dtype);
                brotensor::stft_backward(s.slots[op2.outSlot].grad, *savedWin, N, sigLen, nFft, hop, winLen, center, normalized, dS);
                s.accumulateGrad(op2.in0, dS);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.stft: ") + ex.what());
    }
}

Value js_tapeComplexAbs(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.complexAbs");
    if (args.empty()) return ev::throwTypeError("DiffTape.complexAbs: expects (Z)");
    brotensor::Tensor* Z = requireTapeTensor(args[0], "DiffTape.complexAbs");
    try {
        const int zSlot = st->ensureSlot(args[0], Z);
        const bool reqGrad = st->slots[zSlot].requiresGrad;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(Z->device, Z->rows, Z->cols / 2, Z->dtype, outPtr);
        brotensor::complex_abs(*Z, *outPtr);
        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op; op.kind = OpKind::CustomBackward; op.outSlot = outSlot; op.in0 = zSlot;
            op.customBackward = [](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& tZ = *s.slots[op2.in0].value;
                auto dZ = brotensor::Tensor::empty_on(tZ.device, tZ.rows, tZ.cols, tZ.dtype);
                brotensor::complex_abs_backward(tZ, s.slots[op2.outSlot].grad, dZ);
                s.accumulateGrad(op2.in0, dZ);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.complexAbs: ") + ex.what());
    }
}

// ---- Scalar sumLoss(X) and meanLoss(X) for arbitrary custom losses ---------
Value runScalarReductionLoss(Value self, std::span<const Value> args, bool isMean, const char* fnName) {
    DiffTapeState* st = tapeOf(self, fnName);
    if (args.empty()) return ev::throwTypeError(std::string(fnName) + ": expects (X)");
    brotensor::Tensor* X = requireTapeTensor(args[0], fnName);
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        const std::vector<float> h = X->to_host_vector();
        double total = 0.0;
        for (float v : h) total += static_cast<double>(v);
        const double invN = (isMean && !h.empty()) ? (1.0 / static_cast<double>(h.size())) : 1.0;
        const double loss = total * invN;
        if (st->recording && st->slots[xSlot].requiresGrad) {
            const float gradVal = static_cast<float>(invN);
            TapeOp op; op.kind = OpKind::CustomBackward; op.in0 = xSlot;
            op.customBackward = [gradVal](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                const auto& tX = *s.slots[op2.in0].value;
                std::vector<float> ones(static_cast<size_t>(tX.size()), gradVal * s.lossScale);
                auto dX = brotensor::Tensor::from_host_on(tX.device, ones.data(), tX.rows, tX.cols);
                s.accumulateGrad(op2.in0, dX);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return ev::fromDouble(loss);
    } catch (const std::exception& ex) {
        return ev::throwError(std::string(fnName) + ": " + ex.what());
    }
}

Value js_tapeSumLoss(Value s, std::span<const Value> a) { return runScalarReductionLoss(s, a, false, "DiffTape.sumLoss"); }
Value js_tapeMeanLoss(Value s, std::span<const Value> a) { return runScalarReductionLoss(s, a, true, "DiffTape.meanLoss"); }

} // namespace

void registerDiffTapeOpsMethods(ev::ObjectBuilder& b) {
    b.def("exp", 1, js_tapeExp);
    b.def("log", 1, js_tapeLog);
    b.def("sin", 1, js_tapeSin);
    b.def("cos", 1, js_tapeCos);
    b.def("sqrt", 1, js_tapeSqrt);
    b.def("rsqrt", 1, js_tapeRsqrt);
    b.def("neg", 1, js_tapeNeg);
    b.def("abs", 1, js_tapeAbs);
    b.def("div", 2, js_tapeDiv);
    b.def("pow", 2, js_tapePow);
    b.def("geluExact", 1, js_tapeGeluExact);
    b.def("quickGelu", 1, js_tapeQuickGelu);
    b.def("leakyRelu", 2, js_tapeLeakyRelu);
    b.def("elu", 2, js_tapeElu);
    b.def("pixelNorm", 2, js_tapePixelNorm);
    b.def("snake", 4, js_tapeSnake);
    b.def("pad2d", 2, js_tapePad2d);
    b.def("slice2d", 2, js_tapeSlice2d);
    b.def("interp2d", 2, js_tapeInterp2d);
    b.def("maxPool2d", 2, js_tapeMaxPool2d);
    b.def("adaptiveAvgPool2d", 2, js_tapeAdaptiveAvgPool2d);
    b.def("concatRows", 1, js_tapeConcatRows);
    b.def("nchwToSequence", 2, js_tapeNchwToSeq);
    b.def("sequenceToNchw", 2, js_tapeSeqToNchw);
    b.def("rfft", 1, js_tapeRfft);
    b.def("irfft", 2, js_tapeIrfft);
    b.def("stft", 3, js_tapeStft);
    b.def("complexAbs", 1, js_tapeComplexAbs);
    b.def("sumLoss", 1, js_tapeSumLoss);
    b.def("meanLoss", 1, js_tapeMeanLoss);
}

} // namespace bro::bronze_host::diff_tape_detail
