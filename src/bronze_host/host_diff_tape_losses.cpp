// GPU-resident loss functions for DiffTape (`mseLoss`, `softmaxXentLoss`,
// `maskedMseLoss`, `charbonnierLoss`). `maskedMseLoss` and `charbonnierLoss`
// dispatch cached `.bk` kernels directly over brotensor GPU/CPU tensors and
// read back only 4-8 scalar bytes, keeping `dPred` 100% device-resident.

#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

constexpr const char* kTapeLossKernelsSrc = R"(
@kernel @grid(1)
pub fn masked_mse_fwd_bwd(
    g: grid<1>,
    pred: read_store<f32, 1>,
    target: read_store<f32, 1>,
    mask: read_store<f32, 1>,
    d_pred: write_store<f32, 1>,
    out_stats: rw_store<f32, 1>,
    rows: i32,
    cols: i32,
    m_cols: i32,
    mask_chan: i32
) {
    let r: i32 = g.x();
    if (r >= rows) { return; }
    var row_sq: f32 = 0.0;
    var row_w: f32 = 0.0;
    let base: i32 = r * cols;
    let m_base: i32 = r * m_cols;
    for (var c: i32 = 0; c < cols; c += 1) {
        let idx: i32 = base + c;
        var w: f32 = 0.0;
        if (mask_chan >= 0) {
            w = mask[m_base + mask_chan];
        } else if (m_cols == 1) {
            w = mask[r];
        } else {
            w = mask[idx];
        }
        if (w > 0.0) {
            let diff: f32 = pred[idx] - target[idx];
            row_w += w;
            row_sq += w * diff * diff;
            d_pred[idx] = 2.0 * w * diff;
        } else {
            d_pred[idx] = 0.0;
        }
    }
    if (row_sq > 0.0) {
        out_stats.atomic_add(0, row_sq);
    }
    if (row_w > 0.0) {
        out_stats.atomic_add(1, row_w);
    }
}

@kernel @grid(1)
pub fn charbonnier_fwd_bwd(
    g: grid<1>,
    pred: read_store<f32, 1>,
    target: read_store<f32, 1>,
    d_pred: write_store<f32, 1>,
    out_sum: rw_store<f32, 1>,
    rows: i32,
    cols: i32,
    eps2: f32,
    inv_n: f32
) {
    let r: i32 = g.x();
    if (r >= rows) { return; }
    var row_sum: f32 = 0.0;
    let base: i32 = r * cols;
    for (var c: i32 = 0; c < cols; c += 1) {
        let idx: i32 = base + c;
        let diff: f32 = pred[idx] - target[idx];
        let rad: f32 = sqrt(diff * diff + eps2);
        row_sum += rad;
        d_pred[idx] = (diff / rad) * inv_n;
    }
    if (row_sum > 0.0) {
        out_sum.atomic_add(0, row_sum);
    }
}
)";

std::shared_ptr<const brokernel::CompileResult> getTapeLossKernels(std::string* err) {
    static std::mutex s_mu;
    static std::shared_ptr<const brokernel::CompileResult> s_cached;
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_cached) return s_cached;

    brokernel::Compiler compiler;
    brokernel::CompileOptions copts;
    copts.compile_cpu = true;
    copts.compile_all_functions = true;
    auto res = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kTapeLossKernelsSrc, "diff_tape_losses.bk", copts));
    if (!res->ok) {
        if (err) {
            const std::string fmt = res->diagnostics.format_all();
            *err = fmt.empty() ? "failed to compile built-in DiffTape loss kernels" : fmt;
        }
        return nullptr;
    }
    s_cached = res;
    return s_cached;
}

const brokernel::CompiledKernel* findCompiledKernel(const brokernel::CompileResult& res,
                                                    const char* name) {
    for (const auto& k : res.kernels) {
        if (k.name == name) return &k;
    }
    return nullptr;
}

} // namespace

Value js_tapeMseLoss(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.mseLoss");
    if (args.size() < 2) return ev::throwTypeError("DiffTape.mseLoss: expects (pred, target)");
    brotensor::Tensor* pred = requireTapeTensor(args[0], "DiffTape.mseLoss");
    brotensor::Tensor* target = requireTapeTensor(args[1], "DiffTape.mseLoss");
    try {
        const int predSlot = st->ensureSlot(args[0], pred);
        const float loss = brotensor::mse_vec_forward(*pred, *target);
        TapeOp op;
        op.kind = OpKind::MseLoss;
        op.in0 = predSlot;
        op.targetJs.set(args[1]);
        op.targetPtr = target;
        if (st->recording) st->ops.push_back(std::move(op));
        return ev::fromDouble(static_cast<double>(loss));
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.mseLoss: ") + ex.what());
    }
}

Value js_tapeSoftmaxXentLoss(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.softmaxXentLoss");
    if (args.size() < 2) return ev::throwTypeError("DiffTape.softmaxXentLoss: expects (logits, target)");
    brotensor::Tensor* logits = requireTapeTensor(args[0], "DiffTape.softmaxXentLoss");
    brotensor::Tensor* target = requireTapeTensor(args[1], "DiffTape.softmaxXentLoss");
    try {
        const int logitsSlot = st->ensureSlot(args[0], logits);
        brotensor::Tensor probs, dLogits;
        float loss = 0.0f;
        if (logits->rows > 1 && logits->cols > 1) {
            const int B = logits->rows;
            const int V = logits->cols;
            const int32_t offsHost[2] = {0, V};
            auto offs = brotensor::Tensor::empty_on(logits->device, 2, 1, brotensor::Dtype::INT32);
            offs.copy_from_host_raw(offsHost, sizeof(offsHost));
            auto lossPer = brotensor::Tensor::empty_on(logits->device, B, 1, brotensor::Dtype::FP32);
            probs = brotensor::Tensor::empty_on(logits->device, B, V, brotensor::Dtype::FP32);
            dLogits = brotensor::Tensor::empty_on(logits->device, B, V, brotensor::Dtype::FP32);
            brotensor::softmax_xent_fused_batched(*logits, *target, nullptr,
                                                  static_cast<const int*>(offs.data), 1,
                                                  probs, dLogits, lossPer);
            std::vector<float> lpHost(static_cast<size_t>(B), 0.0f);
            lossPer.copy_to_host_raw(lpHost.data(), lpHost.size() * sizeof(float));
            double sum = 0.0;
            for (float v : lpHost) sum += static_cast<double>(v);
            loss = static_cast<float>(sum / static_cast<double>(B));
            brotensor::scale_inplace(dLogits, 1.0f / static_cast<float>(B));
        } else {
            loss = brotensor::softmax_xent_fused(*logits, *target, nullptr, probs, dLogits);
        }
        TapeOp op;
        op.kind = OpKind::SoftmaxXentLoss;
        op.in0 = logitsSlot;
        op.targetJs.set(args[1]);
        op.targetPtr = target;
        op.cachedGrad = std::move(dLogits);
        if (st->recording) st->ops.push_back(std::move(op));
        return ev::fromDouble(static_cast<double>(loss));
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.softmaxXentLoss: ") + ex.what());
    }
}

bool evalMaskedMseLossInto(const brotensor::Tensor& pred, const brotensor::Tensor& target,
                           const brotensor::Tensor& mask, int maskChannel,
                           brotensor::Tensor& dPred, brotensor::Tensor& statsBuf,
                           double& lossOut, std::string* err) {
    auto mod = getTapeLossKernels(err);
    const brokernel::CompiledKernel* k = mod ? findCompiledKernel(*mod, "masked_mse_fwd_bwd") : nullptr;
    if (!k) {
        if (err && err->empty()) *err = "missing masked_mse_fwd_bwd kernel";
        return false;
    }
    const int rows = pred.rows;
    const int cols = pred.cols;
    const int mCols = mask.cols;
    lossOut = 0.0;
    if (rows <= 0 || cols <= 0) {
        dPred.zero();
        return true;
    }
    statsBuf.zero();
    std::vector<KernelDispatchItem> items;
    items.reserve(9);
    auto pushTensor = [&](brotensor::Tensor* t) {
        KernelDispatchItem it;
        it.tensor = t;
        items.push_back(it);
    };
    auto pushI32 = [&](int32_t v) {
        KernelDispatchItem it;
        it.scalarArg = brokernel::KernelArg(v);
        items.push_back(it);
    };
    pushTensor(const_cast<brotensor::Tensor*>(&pred));
    pushTensor(const_cast<brotensor::Tensor*>(&target));
    pushTensor(const_cast<brotensor::Tensor*>(&mask));
    pushTensor(&dPred);
    pushTensor(&statsBuf);
    pushI32(static_cast<int32_t>(rows));
    pushI32(static_cast<int32_t>(cols));
    pushI32(static_cast<int32_t>(mCols));
    pushI32(static_cast<int32_t>(maskChannel));

    const brokernel::GridShape grid{static_cast<uint32_t>(rows), 1u, 1u};
    if (!dispatchCompiledKernelOnTensors(*k, grid, items, false, err)) {
        return false;
    }
    // Read back only 8 bytes ([sqSum, weightSum]); dPred stays 100% GPU-resident.
    float statsHost[2] = {0.0f, 0.0f};
    statsBuf.copy_to_host_raw(statsHost, sizeof(statsHost));
    const double sqSum = static_cast<double>(statsHost[0]);
    const double weightSum = static_cast<double>(statsHost[1]);
    const double denom = std::max(weightSum, 1e-8);
    brotensor::scale_inplace(dPred, static_cast<float>(1.0 / denom));
    lossOut = sqSum / denom;
    return true;
}

bool evalCharbonnierLossInto(const brotensor::Tensor& pred, const brotensor::Tensor& target,
                             float eps, brotensor::Tensor& dPred, brotensor::Tensor& sumBuf,
                             double& lossOut, std::string* err) {
    auto mod = getTapeLossKernels(err);
    const brokernel::CompiledKernel* k = mod ? findCompiledKernel(*mod, "charbonnier_fwd_bwd") : nullptr;
    if (!k) {
        if (err && err->empty()) *err = "missing charbonnier_fwd_bwd kernel";
        return false;
    }
    const int rows = pred.rows;
    const int cols = pred.cols;
    lossOut = 0.0;
    if (rows <= 0 || cols <= 0) {
        dPred.zero();
        return true;
    }
    const size_t n = static_cast<size_t>(rows) * static_cast<size_t>(cols);
    const float invN = static_cast<float>(1.0 / static_cast<double>(n));
    const float eps2 = eps * eps;
    sumBuf.zero();
    std::vector<KernelDispatchItem> items;
    items.reserve(8);
    auto pushTensor = [&](brotensor::Tensor* t) {
        KernelDispatchItem it;
        it.tensor = t;
        items.push_back(it);
    };
    auto pushI32 = [&](int32_t v) {
        KernelDispatchItem it;
        it.scalarArg = brokernel::KernelArg(v);
        items.push_back(it);
    };
    auto pushF32 = [&](float v) {
        KernelDispatchItem it;
        it.scalarArg = brokernel::KernelArg(v);
        items.push_back(it);
    };
    pushTensor(const_cast<brotensor::Tensor*>(&pred));
    pushTensor(const_cast<brotensor::Tensor*>(&target));
    pushTensor(&dPred);
    pushTensor(&sumBuf);
    pushI32(static_cast<int32_t>(rows));
    pushI32(static_cast<int32_t>(cols));
    pushF32(eps2);
    pushF32(invN);

    const brokernel::GridShape grid{static_cast<uint32_t>(rows), 1u, 1u};
    if (!dispatchCompiledKernelOnTensors(*k, grid, items, false, err)) {
        return false;
    }
    float total = 0.0f;
    sumBuf.copy_to_host_raw(&total, sizeof(total));
    lossOut = static_cast<double>(total) * static_cast<double>(invN);
    return true;
}

Value js_tapeMaskedMseLoss(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.maskedMseLoss");
    if (args.size() < 3) {
        return ev::throwTypeError("DiffTape.maskedMseLoss: expects (pred, target, mask, opts?)");
    }
    brotensor::Tensor* pred = requireTapeTensor(args[0], "DiffTape.maskedMseLoss");
    brotensor::Tensor* target = requireTapeTensor(args[1], "DiffTape.maskedMseLoss");
    brotensor::Tensor* mask = requireTapeTensor(args[2], "DiffTape.maskedMseLoss");
    if (pred->dtype != brotensor::Dtype::FP32 || target->dtype != brotensor::Dtype::FP32 ||
        mask->dtype != brotensor::Dtype::FP32) {
        return ev::throwTypeError("DiffTape.maskedMseLoss: pred, target, and mask must be FP32 tensors");
    }
    if (pred->rows != target->rows || pred->cols != target->cols) {
        return ev::throwRangeError("DiffTape.maskedMseLoss: pred and target shape mismatch");
    }
    if (mask->rows != pred->rows) {
        return ev::throwRangeError("DiffTape.maskedMseLoss: mask row count must match pred rows");
    }
    if (pred->device != target->device || pred->device != mask->device) {
        return ev::throwTypeError("DiffTape.maskedMseLoss: pred, target, and mask must reside on the same device");
    }

    int maskChannel = -1;
    if (args.size() >= 4 && ev::isObject(args[3])) {
        const Value mc = ev::Options(args[3], "DiffTape.maskedMseLoss", {"maskChannel"}).get("maskChannel");
        if (ev::isNumber(mc)) maskChannel = static_cast<int>(ev::toDouble(mc));
    }
    const int rows = pred->rows;
    const int cols = pred->cols;
    const int mCols = mask->cols;
    if (maskChannel >= 0) {
        if (maskChannel >= mCols) {
            return ev::throwRangeError("DiffTape.maskedMseLoss: maskChannel out of range");
        }
    } else if (mCols != 1 && mCols != cols) {
        return ev::throwRangeError(
            "DiffTape.maskedMseLoss: mask cols must be 1, match pred cols, or specify opts.maskChannel");
    }

    try {
        std::string err;
        brotensor::Tensor dPred = brotensor::Tensor::zeros_on(pred->device, rows, cols, brotensor::Dtype::FP32);
        brotensor::Tensor stats = brotensor::Tensor::zeros_on(pred->device, 2, 1, brotensor::Dtype::FP32);
        double loss = 0.0;
        if (!evalMaskedMseLossInto(*pred, *target, *mask, maskChannel, dPred, stats, loss, &err)) {
            return ev::throwError("DiffTape.maskedMseLoss: " + err);
        }

        const int pSlot = st->ensureSlot(args[0], pred);
        const int tSlot = st->ensureSlot(args[1], target);
        const int mSlot = st->ensureSlot(args[2], mask);
        TapeOp op;
        op.kind = OpKind::MaskedMseLoss;
        op.in0 = pSlot;
        op.in1 = tSlot;
        op.in2 = mSlot;
        op.intParam = maskChannel;
        op.cachedGrad = std::move(dPred);
        if (st->recording) st->ops.push_back(std::move(op));
        return ev::fromDouble(loss);
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.maskedMseLoss: ") + ex.what());
    }
}

Value js_tapeCharbonnierLoss(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.charbonnierLoss");
    if (args.size() < 2) {
        return ev::throwTypeError("DiffTape.charbonnierLoss: expects (pred, target, eps?)");
    }
    brotensor::Tensor* pred = requireTapeTensor(args[0], "DiffTape.charbonnierLoss");
    brotensor::Tensor* target = requireTapeTensor(args[1], "DiffTape.charbonnierLoss");
    if (pred->dtype != brotensor::Dtype::FP32 || target->dtype != brotensor::Dtype::FP32) {
        return ev::throwTypeError("DiffTape.charbonnierLoss: pred and target must be FP32 tensors");
    }
    if (pred->rows != target->rows || pred->cols != target->cols) {
        return ev::throwRangeError("DiffTape.charbonnierLoss: pred and target shape mismatch");
    }
    if (pred->device != target->device) {
        return ev::throwTypeError("DiffTape.charbonnierLoss: pred and target must reside on the same device");
    }
    double eps = 1e-3;
    if (args.size() >= 3) {
        if (ev::isNumber(args[2])) eps = ev::toDouble(args[2]);
        else eps = ev::Options(args[2], "DiffTape.charbonnierLoss", {"eps"}).number("eps", 1e-3);
    }
    if (!(eps > 0.0)) eps = 1e-6;

    try {
        std::string err;
        const int rows = pred->rows;
        const int cols = pred->cols;
        brotensor::Tensor dPred = brotensor::Tensor::zeros_on(pred->device, rows, cols, brotensor::Dtype::FP32);
        brotensor::Tensor sumBuf = brotensor::Tensor::zeros_on(pred->device, 1, 1, brotensor::Dtype::FP32);
        double loss = 0.0;
        if (!evalCharbonnierLossInto(*pred, *target, static_cast<float>(eps), dPred, sumBuf, loss, &err)) {
            return ev::throwError("DiffTape.charbonnierLoss: " + err);
        }

        const int pSlot = st->ensureSlot(args[0], pred);
        const int tSlot = st->ensureSlot(args[1], target);
        TapeOp op;
        op.kind = OpKind::CharbonnierLoss;
        op.in0 = pSlot;
        op.in1 = tSlot;
        op.scalar = static_cast<float>(eps);
        op.cachedGrad = std::move(dPred);
        if (st->recording) st->ops.push_back(std::move(op));
        return ev::fromDouble(loss);
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.charbonnierLoss: ") + ex.what());
    }
}

} // namespace bro::bronze_host::diff_tape_detail
