// Differentiable GPU-resident visual perceptual critic on `DiffTape` matching `bro.eye`:
//   - Smooth Oklab color transform (exact `src/eye/eye_color.h` LMS -> Oklab matrices)
//   - Smooth Oklab DeltaE
//   - Local 5x5 windowed SSIM on Oklab luminance L
//   - 10-zone Ansel Adams exposure soft-histogram 1D Wasserstein-1 (CDF EMD)
//   - Multi-scale (stride 1 & stride 4) Oklab spatial edge/gradient structure
// Differentiated via `brokernel::CompileResult::compile_vjp` with exact separate
// gradients for `pred` and (optionally) `target`.

#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

static const char* kEyePerceptualSrc = R"BK(
@kernel @grid(1)
pub fn eye_rgb_to_oklab(
    g: grid<1>,
    img: read_store<f32, 1>,
    lab_out: write_store<f32, 1>,
    n_pix: i32,
    cols: i32,
    is_srgb: i32
) {
    let i: i32 = g.x();
    if i >= n_pix { return; }
    let b: i32 = i * cols;
    let r0: f32 = max(img[b + 0], 0.0);
    let g0: f32 = max(img[b + 1], 0.0);
    let b0: f32 = max(img[b + 2], 0.0);

    var lr: f32 = r0;
    var lg: f32 = g0;
    var lb: f32 = b0;
    if is_srgb != 0 {
        lr = exp(2.2 * log(r0 + 1.0e-5));
        lg = exp(2.2 * log(g0 + 1.0e-5));
        lb = exp(2.2 * log(b0 + 1.0e-5));
    }

    let l_lin: f32 = 0.4122214708 * lr + 0.5363325363 * lg + 0.0514459929 * lb;
    let m_lin: f32 = 0.2119034982 * lr + 0.6806995451 * lg + 0.1073969566 * lb;
    let s_lin: f32 = 0.0883024619 * lr + 0.2817188376 * lg + 0.6299787005 * lb;

    let l_: f32 = exp(0.33333334 * log(max(l_lin, 1.0e-6)));
    let m_: f32 = exp(0.33333334 * log(max(m_lin, 1.0e-6)));
    let s_: f32 = exp(0.33333334 * log(max(s_lin, 1.0e-6)));

    let o: i32 = i * 3;
    lab_out[o + 0] = 0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_;
    lab_out[o + 1] = 1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_;
    lab_out[o + 2] = 0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_;
}

@kernel @grid(1)
pub fn eye_perceptual_pix(
    g: grid<1>,
    lab_p: read_store<f32, 1>,
    lab_t: read_store<f32, 1>,
    pix_out: write_store<f32, 1>,
    width: i32,
    height: i32,
    w_de: f32,
    w_ssim: f32,
    w_edge: f32
) {
    let i: i32 = g.x();
    let n_pix: i32 = width * height;
    if i >= n_pix { return; }
    let py: i32 = i / width;
    let px: i32 = i - py * width;
    let o: i32 = i * 3;

    // 1. Smooth Oklab DeltaE (normalized to match bro.eye.compare deltaE / 35 scale)
    let dL: f32 = lab_p[o + 0] - lab_t[o + 0];
    let da: f32 = lab_p[o + 1] - lab_t[o + 1];
    let db: f32 = lab_p[o + 2] - lab_t[o + 2];
    let de: f32 = sqrt(dL * dL + da * da + db * db + 1.0e-6) / 0.35;

    // 2. Local 5x5 windowed SSIM on Oklab luminance L
    var sum_p: f32 = 0.0;
    var sum_t: f32 = 0.0;
    var sum_pp: f32 = 0.0;
    var sum_tt: f32 = 0.0;
    var sum_pt: f32 = 0.0;
    for dy in 0..5 {
        let yy: i32 = min(max(py + dy - 2, 0), height - 1);
        let row_off: i32 = yy * width;
        for dx in 0..5 {
            let xx: i32 = min(max(px + dx - 2, 0), width - 1);
            let k: i32 = (row_off + xx) * 3;
            let vp: f32 = lab_p[k];
            let vt: f32 = lab_t[k];
            sum_p = sum_p + vp;
            sum_t = sum_t + vt;
            sum_pp = sum_pp + vp * vp;
            sum_tt = sum_tt + vt * vt;
            sum_pt = sum_pt + vp * vt;
        }
    }
    let inv25: f32 = 0.04;
    let mu_p: f32 = sum_p * inv25;
    let mu_t: f32 = sum_t * inv25;
    let var_p: f32 = max(sum_pp * inv25 - mu_p * mu_p, 0.0);
    let var_t: f32 = max(sum_tt * inv25 - mu_t * mu_t, 0.0);
    let cov: f32 = sum_pt * inv25 - mu_p * mu_t;
    let c1: f32 = 0.0001;
    let c2: f32 = 0.0009;
    let num: f32 = (2.0 * mu_p * mu_t + c1) * (2.0 * cov + c2);
    let den: f32 = (mu_p * mu_p + mu_t * mu_t + c1) * (var_p + var_t + c2);
    let ssim_dist: f32 = 1.0 - num / den;

    // 3. Multi-scale Oklab spatial edge / gradient structure (strides 1 and 4)
    let xm1: i32 = max(px - 1, 0);
    let xp1: i32 = min(px + 1, width - 1);
    let ym1: i32 = max(py - 1, 0);
    let yp1: i32 = min(py + 1, height - 1);
    let i_xm1: i32 = (py * width + xm1) * 3;
    let i_xp1: i32 = (py * width + xp1) * 3;
    let i_ym1: i32 = (ym1 * width + px) * 3;
    let i_yp1: i32 = (yp1 * width + px) * 3;

    let gxL_d: f32 = (lab_p[i_xp1] - lab_p[i_xm1]) - (lab_t[i_xp1] - lab_t[i_xm1]);
    let gyL_d: f32 = (lab_p[i_yp1] - lab_p[i_ym1]) - (lab_t[i_yp1] - lab_t[i_ym1]);
    let gxa_d: f32 = (lab_p[i_xp1 + 1] - lab_p[i_xm1 + 1]) - (lab_t[i_xp1 + 1] - lab_t[i_xm1 + 1]);
    let gya_d: f32 = (lab_p[i_yp1 + 1] - lab_p[i_ym1 + 1]) - (lab_t[i_yp1 + 1] - lab_t[i_ym1 + 1]);
    let gxb_d: f32 = (lab_p[i_xp1 + 2] - lab_p[i_xm1 + 2]) - (lab_t[i_xp1 + 2] - lab_t[i_xm1 + 2]);
    let gyb_d: f32 = (lab_p[i_yp1 + 2] - lab_p[i_ym1 + 2]) - (lab_t[i_yp1 + 2] - lab_t[i_ym1 + 2]);
    let e1: f32 = sqrt(gxL_d * gxL_d + gyL_d * gyL_d +
                       0.5 * (gxa_d * gxa_d + gya_d * gya_d + gxb_d * gxb_d + gyb_d * gyb_d) + 1.0e-6);

    let xm4: i32 = max(px - 4, 0);
    let xp4: i32 = min(px + 4, width - 1);
    let ym4: i32 = max(py - 4, 0);
    let yp4: i32 = min(py + 4, height - 1);
    let i_xm4: i32 = (py * width + xm4) * 3;
    let i_xp4: i32 = (py * width + xp4) * 3;
    let i_ym4: i32 = (ym4 * width + px) * 3;
    let i_yp4: i32 = (yp4 * width + px) * 3;
    let gxL4: f32 = (lab_p[i_xp4] - lab_p[i_xm4]) - (lab_t[i_xp4] - lab_t[i_xm4]);
    let gyL4: f32 = (lab_p[i_yp4] - lab_p[i_ym4]) - (lab_t[i_yp4] - lab_t[i_ym4]);
    let e4: f32 = sqrt(gxL4 * gxL4 + gyL4 * gyL4 + 1.0e-6);
    let edge_dist: f32 = 0.65 * e1 + 0.35 * e4;

    pix_out[i] = (w_de * de + w_ssim * ssim_dist + w_edge * edge_dist) / (n_pix as f32);
}

@kernel @grid(1)
pub fn eye_zone_hist_fwd(
    g: grid<1>,
    lab: read_store<f32, 1>,
    hist_out: write_store<f32, 1>,
    n_pix: i32
) {
    let bin: i32 = g.x();
    if bin >= 10 { return; }
    let bf: f32 = bin as f32;
    var acc: f32 = 0.0;
    for (var i: i32 = 0; i < n_pix; i += 1) {
        let L: f32 = clamp(lab[i * 3], 0.0, 1.0);
        let u: f32 = L * 9.0;
        let d: f32 = abs(u - bf);
        if d < 1.0 {
            acc = acc + (1.0 - d);
        }
    }
    hist_out[bin] = acc / (n_pix as f32);
}

@kernel @grid(1)
pub fn eye_zone_hist_bwd(
    g: grid<1>,
    lab: read_store<f32, 1>,
    d_hist: read_store<f32, 1>,
    d_lab: rw_store<f32, 1>,
    n_pix: i32
) {
    let i: i32 = g.x();
    if i >= n_pix { return; }
    let L_raw: f32 = lab[i * 3];
    if L_raw <= 0.0 || L_raw >= 1.0 { return; }
    let u: f32 = L_raw * 9.0;
    let b0: i32 = min(max(floor(u) as i32, 0), 8);
    let b1: i32 = b0 + 1;
    // w_b0 = 1 - (u - b0) => dw_b0/dL = -9; w_b1 = u - b0 => dw_b1/dL = +9
    let scale: f32 = 9.0 / (n_pix as f32);
    let dL: f32 = (d_hist[b1] - d_hist[b0]) * scale;
    d_lab[i * 3] = d_lab[i * 3] + dL;
}

@kernel @grid(1)
pub fn eye_sum_f32(
    g: grid<1>,
    vals: read_store<f32, 1>,
    out_sum: write_store<f32, 1>,
    n: i32
) {
    if g.x() != 0 { return; }
    var acc: f32 = 0.0;
    for (var i: i32 = 0; i < n; i += 1) {
        acc = acc + vals[i];
    }
    out_sum[0] = acc;
}
)BK";

struct PerceptualKernelSet {
    std::shared_ptr<const brokernel::CompileResult> mod;
    std::shared_ptr<const brokernel::CompileResult> labVjpMod;
    std::shared_ptr<const brokernel::CompileResult> pixVjpMod;
    const brokernel::CompiledKernel* rgbToLab = nullptr;
    const brokernel::CompiledKernel* rgbToLabVjp = nullptr;
    const brokernel::CompiledKernel* percPix = nullptr;
    const brokernel::CompiledKernel* percPixVjp = nullptr;
    const brokernel::CompiledKernel* zoneFwd = nullptr;
    const brokernel::CompiledKernel* zoneBwd = nullptr;
    const brokernel::CompiledKernel* sumF32 = nullptr;
};

const PerceptualKernelSet* getPerceptualKernels(std::string* err) {
    static std::mutex s_mu;
    static PerceptualKernelSet s_set;
    static bool s_ready = false;
    std::lock_guard<std::mutex> lk(s_mu);
    if (s_ready) return &s_set;

    brokernel::Compiler compiler;
    brokernel::CompileOptions copts;
    copts.compile_cpu = true;
    copts.compile_all_functions = true;

    auto mod = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kEyePerceptualSrc, "diff_tape_eye_perceptual.bk", copts));
    if (!mod->ok) {
        if (err) *err = "eye perceptual compile failed: " + mod->diagnostics.format_all();
        return nullptr;
    }

    brokernel::CompileResult::VjpOptions labVopts;
    labVopts.store_params = {"img"};
    labVopts.grid_dim = 1u;
    auto labVjp = std::make_shared<brokernel::CompileResult>(mod->compile_vjp("eye_rgb_to_oklab", labVopts));
    if (!labVjp->ok || labVjp->kernels.empty()) {
        if (err) *err = "eye_rgb_to_oklab VJP failed: " + labVjp->diagnostics.format_all();
        return nullptr;
    }

    brokernel::CompileResult::VjpOptions pixVopts;
    pixVopts.store_params = {"lab_p", "lab_t"};
    pixVopts.grid_dim = 1u;
    auto pixVjp = std::make_shared<brokernel::CompileResult>(mod->compile_vjp("eye_perceptual_pix", pixVopts));
    if (!pixVjp->ok || pixVjp->kernels.empty()) {
        if (err) *err = "eye_perceptual_pix VJP failed: " + pixVjp->diagnostics.format_all();
        return nullptr;
    }

    s_set.rgbToLab = mod->find_kernel("eye_rgb_to_oklab");
    s_set.rgbToLabVjp = &labVjp->kernels.front();
    s_set.percPix = mod->find_kernel("eye_perceptual_pix");
    s_set.percPixVjp = &pixVjp->kernels.front();
    s_set.zoneFwd = mod->find_kernel("eye_zone_hist_fwd");
    s_set.zoneBwd = mod->find_kernel("eye_zone_hist_bwd");
    s_set.sumF32 = mod->find_kernel("eye_sum_f32");
    if (!s_set.rgbToLab || !s_set.percPix || !s_set.zoneFwd || !s_set.zoneBwd || !s_set.sumF32) {
        if (err) *err = "missing eye perceptual kernel entry point";
        return nullptr;
    }
    s_set.mod = std::move(mod);
    s_set.labVjpMod = std::move(labVjp);
    s_set.pixVjpMod = std::move(pixVjp);
    s_ready = true;
    return &s_set;
}

} // namespace

Value js_tapePerceptualLoss(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "perceptualLoss");
    if (!st) return ev::undefined();
    if (args.size() < 2) return ev::throwTypeError("DiffTape.perceptualLoss(pred, target, opts?) requires 2 tensors");

    brotensor::Tensor* pred = requireTapeTensor(args[0], "perceptualLoss");
    brotensor::Tensor* target = requireTapeTensor(args[1], "perceptualLoss");
    if (!pred || !target) return ev::undefined();
    if (pred->rows != target->rows || pred->cols != target->cols ||
        (pred->cols != 3 && pred->cols != 4) ||
        pred->dtype != brotensor::Dtype::FP32 || target->dtype != brotensor::Dtype::FP32) {
        return ev::throwTypeError("DiffTape.perceptualLoss: pred and target must be matching (H*W, 3|4) FP32 tensors");
    }

    const int nPix = pred->rows;
    const int cols = pred->cols;
    const ev::Options opts(args.size() >= 3 ? args[2] : ev::undefined(), "DiffTape.perceptualLoss",
                           {"width", "height", "inputSpace", "deltaEWeight", "ssimWeight", "exposureWeight", "edgeWeight"});
    int width = static_cast<int>(readOptDouble(opts, "width", 0.0));
    int height = static_cast<int>(readOptDouble(opts, "height", 0.0));
    if (width <= 0 || height <= 0 || width * height != nPix) {
        const int side = static_cast<int>(std::lround(std::sqrt(static_cast<double>(nPix))));
        if (side * side != nPix) {
            return ev::throwTypeError("DiffTape.perceptualLoss: non-square image requires opts.width and opts.height");
        }
        width = height = side;
    }

    const int isSrgb = opts.string("inputSpace") == "srgb" ? 1 : 0;
    const float wDe = static_cast<float>(std::max(0.0, readOptDouble(opts, "deltaEWeight", 0.35)));
    const float wSsim = static_cast<float>(std::max(0.0, readOptDouble(opts, "ssimWeight", 0.35)));
    const float wExp = static_cast<float>(std::max(0.0, readOptDouble(opts, "exposureWeight", 0.15)));
    const float wEdge = static_cast<float>(std::max(0.0, readOptDouble(opts, "edgeWeight", 0.15)));

    std::string err;
    const PerceptualKernelSet* ks = getPerceptualKernels(&err);
    if (!ks) return ev::throwError("DiffTape.perceptualLoss: " + err);

    try {
        const brotensor::Device dev = pred->device;
        st->lastDevice = dev;
        const int pSlot = st->ensureSlot(args[0], pred);
        const int tSlot = st->ensureSlot(args[1], target);
        const bool needGradP = st->slots[pSlot].requiresGrad;
        const bool needGradT = st->slots[tSlot].requiresGrad;

        auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
        auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
        auto fItem = [](float v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };

        brotensor::Tensor labP = brotensor::Tensor::zeros_on(dev, nPix, 3, brotensor::Dtype::FP32);
        brotensor::Tensor labT = brotensor::Tensor::zeros_on(dev, nPix, 3, brotensor::Dtype::FP32);
        const std::array<KernelDispatchItem, 5> labItemsP = {
            tItem(pred), tItem(&labP), iItem(nPix), iItem(cols), iItem(isSrgb),
        };
        const std::array<KernelDispatchItem, 5> labItemsT = {
            tItem(target), tItem(&labT), iItem(nPix), iItem(cols), iItem(isSrgb),
        };
        if (!dispatchCompiledKernelOnTensors(*ks->rgbToLab, brokernel::GridShape(static_cast<uint32_t>(nPix)), labItemsP, false, &err) ||
            !dispatchCompiledKernelOnTensors(*ks->rgbToLab, brokernel::GridShape(static_cast<uint32_t>(nPix)), labItemsT, false, &err)) {
            return ev::throwError("DiffTape.perceptualLoss: Oklab transform failed: " + err);
        }

        // Per-pixel DeltaE + SSIM + multi-scale Oklab edge structure
        brotensor::Tensor pixLoss = brotensor::Tensor::zeros_on(dev, nPix, 1, brotensor::Dtype::FP32);
        const std::array<KernelDispatchItem, 8> pixItems = {
            tItem(&labP), tItem(&labT), tItem(&pixLoss),
            iItem(width), iItem(height), fItem(wDe), fItem(wSsim), fItem(wEdge),
        };
        if (!dispatchCompiledKernelOnTensors(*ks->percPix, brokernel::GridShape(static_cast<uint32_t>(nPix)), pixItems, false, &err)) {
            return ev::throwError("DiffTape.perceptualLoss: pixel loss failed: " + err);
        }

        brotensor::Tensor sumBuf = brotensor::Tensor::zeros_on(dev, 1, 1, brotensor::Dtype::FP32);
        const std::array<KernelDispatchItem, 3> sumItems = {tItem(&pixLoss), tItem(&sumBuf), iItem(nPix)};
        if (!dispatchCompiledKernelOnTensors(*ks->sumF32, brokernel::GridShape(1u), sumItems, false, &err)) {
            return ev::throwError("DiffTape.perceptualLoss: sum failed: " + err);
        }

        // 10-zone Ansel Adams exposure 1D Wasserstein-1 (CDF EMD)
        brotensor::Tensor histP = brotensor::Tensor::zeros_on(dev, 10, 1, brotensor::Dtype::FP32);
        brotensor::Tensor histT = brotensor::Tensor::zeros_on(dev, 10, 1, brotensor::Dtype::FP32);
        if (wExp > 0.0f) {
            const std::array<KernelDispatchItem, 3> zItemsP = {tItem(&labP), tItem(&histP), iItem(nPix)};
            const std::array<KernelDispatchItem, 3> zItemsT = {tItem(&labT), tItem(&histT), iItem(nPix)};
            if (!dispatchCompiledKernelOnTensors(*ks->zoneFwd, brokernel::GridShape(10u), zItemsP, false, &err) ||
                !dispatchCompiledKernelOnTensors(*ks->zoneFwd, brokernel::GridShape(10u), zItemsT, false, &err)) {
                return ev::throwError("DiffTape.perceptualLoss: zone hist failed: " + err);
            }
        }

        brotensor::sync(dev);
        double lossVal = static_cast<double>(sumBuf.to_host_vector()[0]);
        std::array<float, 10> dHistP{};
        std::array<float, 10> dHistT{};
        if (wExp > 0.0f) {
            const std::vector<float> hp = histP.to_host_vector();
            const std::vector<float> ht = histT.to_host_vector();
            float cdfP = 0.0f, cdfT = 0.0f;
            std::array<float, 9> dCdf{};
            constexpr float kEps = 1e-4f;
            float emd = 0.0f;
            for (int k = 0; k < 9; ++k) {
                cdfP += hp[static_cast<size_t>(k)];
                cdfT += ht[static_cast<size_t>(k)];
                const float diff = cdfP - cdfT;
                const float r = std::sqrt(diff * diff + kEps * kEps);
                emd += r / 9.0f;
                dCdf[static_cast<size_t>(k)] = (wExp / 9.0f) * (diff / r);
            }
            lossVal += static_cast<double>(wExp * emd);
            // Reverse accumulation from CDF differences to bin probabilities
            float suffix = 0.0f;
            for (int b = 8; b >= 0; --b) {
                suffix += dCdf[static_cast<size_t>(b)];
                dHistP[static_cast<size_t>(b)] = suffix;
                dHistT[static_cast<size_t>(b)] = -suffix;
            }
        }

        if (needGradP || needGradT) {
            std::vector<float> onesHost(static_cast<size_t>(nPix), 1.0f);
            brotensor::Tensor ones = brotensor::Tensor::from_host_on(dev, onesHost.data(), nPix, 1);
            brotensor::Tensor dLabP = brotensor::Tensor::zeros_on(dev, nPix, 3, brotensor::Dtype::FP32);
            brotensor::Tensor dLabT = brotensor::Tensor::zeros_on(dev, nPix, 3, brotensor::Dtype::FP32);

            const std::array<KernelDispatchItem, 10> pixVjpItems = {
                tItem(&labP), tItem(&labT), tItem(&ones),
                iItem(width), iItem(height), fItem(wDe), fItem(wSsim), fItem(wEdge),
                tItem(&dLabP), tItem(&dLabT),
            };
            if (!dispatchCompiledKernelOnTensors(*ks->percPixVjp, brokernel::GridShape(static_cast<uint32_t>(nPix)), pixVjpItems, false, &err)) {
                return ev::throwError("DiffTape.perceptualLoss: pixel VJP failed: " + err);
            }

            if (wExp > 0.0f) {
                if (needGradP) {
                    brotensor::Tensor dhpT = brotensor::Tensor::from_host_on(dev, dHistP.data(), 10, 1);
                    const std::array<KernelDispatchItem, 4> zbP = {tItem(&labP), tItem(&dhpT), tItem(&dLabP), iItem(nPix)};
                    if (!dispatchCompiledKernelOnTensors(*ks->zoneBwd, brokernel::GridShape(static_cast<uint32_t>(nPix)), zbP, false, &err)) {
                        return ev::throwError("DiffTape.perceptualLoss: zone bwd failed: " + err);
                    }
                }
                if (needGradT) {
                    brotensor::Tensor dhtT = brotensor::Tensor::from_host_on(dev, dHistT.data(), 10, 1);
                    const std::array<KernelDispatchItem, 4> zbT = {tItem(&labT), tItem(&dhtT), tItem(&dLabT), iItem(nPix)};
                    if (!dispatchCompiledKernelOnTensors(*ks->zoneBwd, brokernel::GridShape(static_cast<uint32_t>(nPix)), zbT, false, &err)) {
                        return ev::throwError("DiffTape.perceptualLoss: zone bwd target failed: " + err);
                    }
                }
            }

            TapeOp op;
            op.kind = OpKind::AsymmetricGradLoss;
            op.in0 = pSlot;
            op.in1 = tSlot;
            if (needGradP) {
                op.cachedGrad = brotensor::Tensor::zeros_on(dev, nPix, cols, brotensor::Dtype::FP32);
                const std::array<KernelDispatchItem, 6> lvItemsP = {
                    tItem(pred), tItem(&dLabP), iItem(nPix), iItem(cols), iItem(isSrgb), tItem(&op.cachedGrad),
                };
                if (!dispatchCompiledKernelOnTensors(*ks->rgbToLabVjp, brokernel::GridShape(static_cast<uint32_t>(nPix)), lvItemsP, false, &err)) {
                    return ev::throwError("DiffTape.perceptualLoss: Oklab VJP failed: " + err);
                }
            }
            if (needGradT) {
                op.cachedGrad1 = brotensor::Tensor::zeros_on(dev, nPix, cols, brotensor::Dtype::FP32);
                op.hasCachedGrad1 = true;
                const std::array<KernelDispatchItem, 6> lvItemsT = {
                    tItem(target), tItem(&dLabT), iItem(nPix), iItem(cols), iItem(isSrgb), tItem(&op.cachedGrad1),
                };
                if (!dispatchCompiledKernelOnTensors(*ks->rgbToLabVjp, brokernel::GridShape(static_cast<uint32_t>(nPix)), lvItemsT, false, &err)) {
                    return ev::throwError("DiffTape.perceptualLoss: Oklab target VJP failed: " + err);
                }
            }
            if (st->recording) st->ops.push_back(std::move(op));
        }

        return ev::fromDouble(lossVal);
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.perceptualLoss: ") + ex.what());
    }
}

} // namespace bro::bronze_host::diff_tape_detail
