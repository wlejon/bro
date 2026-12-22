// GPU-Resident Differentiable 3D Spatial Audio Propagation (`tape.spatializeAudio`):
// Inverse-distance rolloff, Interaural Level Difference (ILD), fractional-delay
// propagation + Woodworth Interaural Time Difference (ITD), and distance-dependent
// 1-pole air absorption lowpass executed via compiled `.bk` GPU/CPU kernels directly
// over `brotensor::Tensor` buffers (zero host copies of O(N) audio waveforms),
// with exact analytical reverse-mode VJP into `monoWave`, `sourcePos`, `listenerPos`,
// and `listenerRight`.

#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

constexpr const char* kSpatialAudioKernelsSrc = R"(
@kernel @grid(1)
pub fn spatial_delay_fwd(
    g: grid<1>,
    wave: read_store<f32, 1>,
    x_del_l: write_store<f32, 1>,
    x_del_r: write_store<f32, 1>,
    n_samples: i32,
    c_l: i32,
    frac_l: f32,
    c_r: i32,
    frac_r: f32
) {
    let n: i32 = g.x();
    if (n >= n_samples) { return; }

    let i_l: i32 = n - c_l;
    var w0_l: f32 = 0.0;
    var w1_l: f32 = 0.0;
    if (i_l >= 0 && i_l < n_samples) { w0_l = wave[i_l]; }
    if (i_l + 1 >= 0 && i_l + 1 < n_samples) { w1_l = wave[i_l + 1]; }
    x_del_l[n] = (1.0 - frac_l) * w0_l + frac_l * w1_l;

    let i_r: i32 = n - c_r;
    var w0_r: f32 = 0.0;
    var w1_r: f32 = 0.0;
    if (i_r >= 0 && i_r < n_samples) { w0_r = wave[i_r]; }
    if (i_r + 1 >= 0 && i_r + 1 < n_samples) { w1_r = wave[i_r + 1]; }
    x_del_r[n] = (1.0 - frac_r) * w0_r + frac_r * w1_r;
}

@kernel @grid(1)
pub fn spatial_iir_fwd(
    g: grid<1>,
    x_del_l: read_store<f32, 1>,
    x_del_r: read_store<f32, 1>,
    y_lp_l: write_store<f32, 1>,
    y_lp_r: write_store<f32, 1>,
    stereo: write_store<f32, 1>,
    left_out: write_store<f32, 1>,
    right_out: write_store<f32, 1>,
    n_samples: i32,
    pole: f32,
    g_l: f32,
    g_r: f32
) {
    let ch: i32 = g.x();
    if (ch > 1) { return; }
    let one_m_p: f32 = 1.0 - pole;
    var prev: f32 = 0.0;
    if (ch == 0) {
        for (var n: i32 = 0; n < n_samples; n += 1) {
            let y: f32 = one_m_p * x_del_l[n] + pole * prev;
            y_lp_l[n] = y;
            prev = y;
            let o: f32 = g_l * y;
            stereo[n * 2 + 0] = o;
            left_out[n] = o;
        }
    } else {
        for (var n: i32 = 0; n < n_samples; n += 1) {
            let y: f32 = one_m_p * x_del_r[n] + pole * prev;
            y_lp_r[n] = y;
            prev = y;
            let o: f32 = g_r * y;
            stereo[n * 2 + 1] = o;
            right_out[n] = o;
        }
    }
}

@kernel @grid(1)
pub fn spatial_iir_bwd(
    g: grid<1>,
    d_stereo: read_store<f32, 1>,
    d_left: read_store<f32, 1>,
    d_right: read_store<f32, 1>,
    x_del_l: read_store<f32, 1>,
    x_del_r: read_store<f32, 1>,
    y_lp_l: read_store<f32, 1>,
    y_lp_r: read_store<f32, 1>,
    d_xd_l: write_store<f32, 1>,
    d_xd_r: write_store<f32, 1>,
    scalar_grads: rw_store<f32, 1>,
    n_samples: i32,
    has_s: i32,
    has_l: i32,
    has_r: i32,
    pole: f32,
    g_l: f32,
    g_r: f32
) {
    let ch: i32 = g.x();
    if (ch > 1) { return; }
    let one_m_p: f32 = 1.0 - pole;
    var d_gain: f32 = 0.0;
    var d_pole_ch: f32 = 0.0;
    var adj_prev: f32 = 0.0;
    if (ch == 0) {
        for (var k: i32 = 0; k < n_samples; k += 1) {
            let n: i32 = n_samples - 1 - k;
            var dout: f32 = 0.0;
            if (has_s != 0) { dout += d_stereo[n * 2 + 0]; }
            if (has_l != 0) { dout += d_left[n]; }
            d_gain += dout * y_lp_l[n];
            let dy: f32 = dout * g_l + adj_prev;
            var prev_y: f32 = 0.0;
            if (n > 0) { prev_y = y_lp_l[n - 1]; }
            d_pole_ch += dy * (prev_y - x_del_l[n]);
            adj_prev = dy * pole;
            d_xd_l[n] = dy * one_m_p;
        }
        scalar_grads[0] = d_gain;
        scalar_grads.atomic_add(2, d_pole_ch);
    } else {
        for (var k: i32 = 0; k < n_samples; k += 1) {
            let n: i32 = n_samples - 1 - k;
            var dout: f32 = 0.0;
            if (has_s != 0) { dout += d_stereo[n * 2 + 1]; }
            if (has_r != 0) { dout += d_right[n]; }
            d_gain += dout * y_lp_r[n];
            let dy: f32 = dout * g_r + adj_prev;
            var prev_y: f32 = 0.0;
            if (n > 0) { prev_y = y_lp_r[n - 1]; }
            d_pole_ch += dy * (prev_y - x_del_r[n]);
            adj_prev = dy * pole;
            d_xd_r[n] = dy * one_m_p;
        }
        scalar_grads[1] = d_gain;
        scalar_grads.atomic_add(2, d_pole_ch);
    }
}

@kernel @grid(1)
pub fn spatial_delay_bwd(
    g: grid<1>,
    wave: read_store<f32, 1>,
    d_xd_l: read_store<f32, 1>,
    d_xd_r: read_store<f32, 1>,
    d_wave: write_store<f32, 1>,
    scalar_grads: rw_store<f32, 1>,
    n_samples: i32,
    c_l: i32,
    frac_l: f32,
    c_r: i32,
    frac_r: f32,
    need_wave: i32
) {
    let k: i32 = g.x();
    if (k >= n_samples) { return; }

    // dTauL / dTauR contribution from output sample n = k
    let i_l: i32 = k - c_l;
    var w0_l: f32 = 0.0;
    var w1_l: f32 = 0.0;
    if (i_l >= 0 && i_l < n_samples) { w0_l = wave[i_l]; }
    if (i_l + 1 >= 0 && i_l + 1 < n_samples) { w1_l = wave[i_l + 1]; }
    let dtl: f32 = d_xd_l[k] * (w0_l - w1_l);
    if (dtl != 0.0) { scalar_grads.atomic_add(3, dtl); }

    let i_r: i32 = k - c_r;
    var w0_r: f32 = 0.0;
    var w1_r: f32 = 0.0;
    if (i_r >= 0 && i_r < n_samples) { w0_r = wave[i_r]; }
    if (i_r + 1 >= 0 && i_r + 1 < n_samples) { w1_r = wave[i_r + 1]; }
    let dtr: f32 = d_xd_r[k] * (w0_r - w1_r);
    if (dtr != 0.0) { scalar_grads.atomic_add(4, dtr); }

    // Race-free gather into d_wave[k]
    if (need_wave != 0) {
        var dw: f32 = 0.0;
        let nl0: i32 = k + c_l;
        let nl1: i32 = nl0 - 1;
        if (nl0 >= 0 && nl0 < n_samples) { dw += d_xd_l[nl0] * (1.0 - frac_l); }
        if (nl1 >= 0 && nl1 < n_samples) { dw += d_xd_l[nl1] * frac_l; }

        let nr0: i32 = k + c_r;
        let nr1: i32 = nr0 - 1;
        if (nr0 >= 0 && nr0 < n_samples) { dw += d_xd_r[nr0] * (1.0 - frac_r); }
        if (nr1 >= 0 && nr1 < n_samples) { dw += d_xd_r[nr1] * frac_r; }
        d_wave[k] = dw;
    }
}
)";

std::shared_ptr<const brokernel::CompileResult> getSpatialAudioKernels(std::string* err) {
    static std::mutex s_mu;
    static std::shared_ptr<const brokernel::CompileResult> s_cached;
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_cached) return s_cached;

    brokernel::Compiler compiler;
    brokernel::CompileOptions copts;
    copts.compile_cpu = true;
    copts.compile_all_functions = true;
    auto res = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kSpatialAudioKernelsSrc, "diff_tape_spatial_audio.bk", copts));
    if (!res->ok) {
        if (err) {
            const std::string fmt = res->diagnostics.format_all();
            *err = fmt.empty() ? "failed to compile spatial audio kernels" : fmt;
        }
        return nullptr;
    }
    s_cached = res;
    return s_cached;
}

const brokernel::CompiledKernel* findSpatialKernel(const brokernel::CompileResult& res, const char* name) {
    for (const auto& k : res.kernels) {
        if (k.name == name) return &k;
    }
    return nullptr;
}

void readSmallVec3(const brotensor::Tensor& t, float out[3]) {
    if (t.dtype == brotensor::Dtype::FP32) {
        t.copy_to_host_raw(out, 3 * sizeof(float));
    } else {
        brotensor::Tensor f = brotensor::Tensor::empty_on(t.device, t.rows, t.cols, brotensor::Dtype::FP32);
        brotensor::cast(t, f, brotensor::Dtype::FP32);
        f.copy_to_host_raw(out, 3 * sizeof(float));
    }
}

// tape.spatializeAudio(monoWave, sourcePos, listenerPos, listenerRight?, opts?)
//   -> { stereo: GpuTensor(N,2), left: GpuTensor(N,1), right: GpuTensor(N,1) }
Value js_tapeSpatializeAudio(Value self, std::span<const Value> args) {
    auto* st = tapeOf(self, "DiffTape.spatializeAudio");
    if (!st) return ev::undefined();
    if (args.size() < 3) {
        return ev::throwTypeError(
            "DiffTape.spatializeAudio: expects (monoWave, sourcePos, listenerPos, listenerRight?, opts?)");
    }

    brotensor::Tensor* waveT = requireTapeTensor(args[0], "DiffTape.spatializeAudio");
    brotensor::Tensor* srcT = requireTapeTensor(args[1], "DiffTape.spatializeAudio");
    brotensor::Tensor* lisT = requireTapeTensor(args[2], "DiffTape.spatializeAudio");
    if (!waveT || !srcT || !lisT) return ev::undefined();

    const int N = waveT->rows * waveT->cols;
    if (N <= 0 || srcT->rows * srcT->cols != 3 || lisT->rows * lisT->cols != 3) {
        return ev::throwRangeError(
            "DiffTape.spatializeAudio: expects monoWave(N,1), sourcePos(1,3), listenerPos(1,3)");
    }

    brotensor::Tensor* rightT = nullptr;
    Value rightJs = ev::undefined();
    Value optsVal = ev::undefined();
    if (args.size() >= 4 && ev::isObject(args[3])) {
        if (auto* rt = brotensor::api::getTensorFromHandle(args[3])) {
            if (rt->rows * rt->cols != 3) {
                return ev::throwRangeError("DiffTape.spatializeAudio: listenerRight must have 3 elements");
            }
            rightT = rt;
            rightJs = args[3];
            if (args.size() >= 5) optsVal = args[4];
        } else {
            optsVal = args[3];
        }
    } else if (args.size() >= 5) {
        optsVal = args[4];
    }

    const ev::Options opts(optsVal, "DiffTape.spatializeAudio",
                           {"sampleRate", "speedOfSound", "headRadius", "refDist", "airAbsorp", "ildStrength"});
    const double sr = std::max(1000.0, readOptDouble(opts, "sampleRate", 48000.0));
    const double speedOfSound = std::max(50.0, readOptDouble(opts, "speedOfSound", 343.0));
    const double headRadius = std::max(0.0, readOptDouble(opts, "headRadius", 0.0875));
    const double refDist = std::max(1e-3, readOptDouble(opts, "refDist", 1.0));
    const double airAbsorp = std::max(0.0, readOptDouble(opts, "airAbsorp", 0.08));
    const double ildStrength = std::clamp(readOptDouble(opts, "ildStrength", 0.8), 0.0, 0.99);
    const double epsR = 0.05;

    // Read only the 3-float geometry vectors (36 bytes); monoWave stays 100% on device.
    float srcH[3] = {}, lisH[3] = {};
    readSmallVec3(*srcT, srcH);
    readSmallVec3(*lisT, lisH);
    std::array<double, 3> rRaw = {1.0, 0.0, 0.0};
    if (rightT) {
        float rh[3] = {};
        readSmallVec3(*rightT, rh);
        rRaw = {rh[0], rh[1], rh[2]};
    }

    const double rNorm = std::sqrt(std::max(rRaw[0] * rRaw[0] + rRaw[1] * rRaw[1] + rRaw[2] * rRaw[2], 1e-12));
    const std::array<double, 3> rUnit = {rRaw[0] / rNorm, rRaw[1] / rNorm, rRaw[2] / rNorm};

    const std::array<double, 3> dVec = {
        static_cast<double>(srcH[0]) - static_cast<double>(lisH[0]),
        static_cast<double>(srcH[1]) - static_cast<double>(lisH[1]),
        static_cast<double>(srcH[2]) - static_cast<double>(lisH[2]),
    };
    const double r2 = dVec[0] * dVec[0] + dVec[1] * dVec[1] + dVec[2] * dVec[2] + epsR * epsR;
    const double dist = std::sqrt(r2);
    const std::array<double, 3> uVec = {dVec[0] / dist, dVec[1] / dist, dVec[2] / dist};
    const double sinRaw = uVec[0] * rUnit[0] + uVec[1] * rUnit[1] + uVec[2] * rUnit[2];
    const double sinTheta = std::clamp(sinRaw, -1.0, 1.0);
    const bool sinClamped = (sinRaw < -1.0 || sinRaw > 1.0);

    const double gDist = refDist / (refDist + dist);
    const double panArgL = 0.5 * (1.0 - ildStrength * sinTheta);
    const double panArgR = 0.5 * (1.0 + ildStrength * sinTheta);
    const double panL = std::sqrt(std::max(panArgL, 1e-8));
    const double panR = std::sqrt(std::max(panArgR, 1e-8));
    const double gL = gDist * panL;
    const double gR = gDist * panR;

    const double tauBase = (dist / speedOfSound) * sr;
    const double tauItd = (headRadius / speedOfSound) * sr * sinTheta;
    const double tauLRaw = tauBase + 0.5 * tauItd;
    const double tauRRaw = tauBase - 0.5 * tauItd;
    const double tauL = std::max(0.0, tauLRaw);
    const double tauR = std::max(0.0, tauRRaw);

    const double expAir = std::exp(-airAbsorp * dist);
    const double poleRaw = 1.0 - expAir;
    const double pole = std::clamp(poleRaw, 0.0, 0.92);
    const bool poleClamped = (poleRaw < 0.0 || poleRaw > 0.92);

    std::string kErr;
    auto mod = getSpatialAudioKernels(&kErr);
    const brokernel::CompiledKernel* kDelayFwd = mod ? findSpatialKernel(*mod, "spatial_delay_fwd") : nullptr;
    const brokernel::CompiledKernel* kIirFwd = mod ? findSpatialKernel(*mod, "spatial_iir_fwd") : nullptr;
    if (!kDelayFwd || !kIirFwd) {
        return ev::throwError("DiffTape.spatializeAudio: " + (kErr.empty() ? "missing spatial audio kernels" : kErr));
    }

    const brotensor::Device dev = waveT->device;
    brotensor::Tensor waveFp32Holder;
    brotensor::Tensor* waveUse = waveT;
    if (waveT->dtype != brotensor::Dtype::FP32) {
        waveFp32Holder = brotensor::Tensor::empty_on(dev, waveT->rows, waveT->cols, brotensor::Dtype::FP32);
        brotensor::cast(*waveT, waveFp32Holder, brotensor::Dtype::FP32);
        waveUse = &waveFp32Holder;
    }

    struct SavedSpatial {
        brotensor::Device dev;
        int N = 0;
        int waveRows = 0, waveCols = 0;
        int srcRows = 1, srcCols = 3;
        int lisRows = 1, lisCols = 3;
        int rightRows = 1, rightCols = 3;
        int waveSlot = -1, srcSlot = -1, lisSlot = -1, rightSlot = -1;
        int stereoOutSlot = -1, leftOutSlot = -1, rightOutSlot = -1;
        double sr = 48000.0, speedOfSound = 343.0, headRadius = 0.0875;
        double refDist = 1.0, airAbsorp = 0.08, ildStrength = 0.8;
        std::array<double, 3> rUnit{}, uVec{};
        double rNorm = 1.0, dist = 1.0, sinTheta = 0.0;
        bool sinClamped = false, poleClamped = false;
        double gDist = 1.0, panL = 0.707, panR = 0.707, gL = 0.707, gR = 0.707;
        double tauL = 0.0, tauR = 0.0, tauLRaw = 0.0, tauRRaw = 0.0;
        double pole = 0.0, expAir = 1.0;
        // Device-resident forward activations (ZERO host audio copies)
        brotensor::Tensor xDelL, xDelR, yLpL, yLpR;
        brotensor::Tensor waveCast;
    };

    auto sv = std::make_shared<SavedSpatial>();
    sv->dev = dev;
    sv->N = N;
    sv->waveRows = waveT->rows; sv->waveCols = waveT->cols;
    sv->srcRows = srcT->rows; sv->srcCols = srcT->cols;
    sv->lisRows = lisT->rows; sv->lisCols = lisT->cols;
    if (rightT) { sv->rightRows = rightT->rows; sv->rightCols = rightT->cols; }
    sv->sr = sr; sv->speedOfSound = speedOfSound; sv->headRadius = headRadius;
    sv->refDist = refDist; sv->airAbsorp = airAbsorp; sv->ildStrength = ildStrength;
    sv->rUnit = rUnit; sv->uVec = uVec;
    sv->rNorm = rNorm; sv->dist = dist; sv->sinTheta = sinTheta;
    sv->sinClamped = sinClamped; sv->poleClamped = poleClamped;
    sv->gDist = gDist; sv->panL = panL; sv->panR = panR; sv->gL = gL; sv->gR = gR;
    sv->tauL = tauL; sv->tauR = tauR; sv->tauLRaw = tauLRaw; sv->tauRRaw = tauRRaw;
    sv->pole = pole; sv->expAir = expAir;

    sv->xDelL = brotensor::Tensor::empty_on(dev, N, 1, brotensor::Dtype::FP32);
    sv->xDelR = brotensor::Tensor::empty_on(dev, N, 1, brotensor::Dtype::FP32);
    sv->yLpL = brotensor::Tensor::empty_on(dev, N, 1, brotensor::Dtype::FP32);
    sv->yLpR = brotensor::Tensor::empty_on(dev, N, 1, brotensor::Dtype::FP32);

    brotensor::Tensor* stereoPtr = nullptr;
    brotensor::Tensor* leftPtr = nullptr;
    brotensor::Tensor* rightPtr = nullptr;
    ev::Persistent stereoJs(st->allocArenaOutput(dev, N, 2, brotensor::Dtype::FP32, stereoPtr));
    ev::Persistent leftJs(st->allocArenaOutput(dev, N, 1, brotensor::Dtype::FP32, leftPtr));
    ev::Persistent rightOutJs(st->allocArenaOutput(dev, N, 1, brotensor::Dtype::FP32, rightPtr));
    if (!stereoPtr || !leftPtr || !rightPtr) return ev::undefined();

    auto pushT = [](std::vector<KernelDispatchItem>& v, brotensor::Tensor* t) {
        KernelDispatchItem it; it.tensor = t; v.push_back(it);
    };
    auto pushI32 = [](std::vector<KernelDispatchItem>& v, int32_t x) {
        KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(x); v.push_back(it);
    };
    auto pushF32 = [](std::vector<KernelDispatchItem>& v, float x) {
        KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(x); v.push_back(it);
    };

    // 1. Device-resident fractional delay kernel (split c = ceil(tau), frac = c - tau in FP64 to avoid cancellation)
    const int32_t cLFwd = static_cast<int32_t>(std::ceil(tauL));
    const float fracLFwd = static_cast<float>(static_cast<double>(cLFwd) - tauL);
    const int32_t cRFwd = static_cast<int32_t>(std::ceil(tauR));
    const float fracRFwd = static_cast<float>(static_cast<double>(cRFwd) - tauR);

    std::vector<KernelDispatchItem> dItems;
    dItems.reserve(8);
    pushT(dItems, waveUse);
    pushT(dItems, &sv->xDelL);
    pushT(dItems, &sv->xDelR);
    pushI32(dItems, static_cast<int32_t>(N));
    pushI32(dItems, cLFwd);
    pushF32(dItems, fracLFwd);
    pushI32(dItems, cRFwd);
    pushF32(dItems, fracRFwd);
    if (!dispatchCompiledKernelOnTensors(*kDelayFwd, brokernel::GridShape{static_cast<uint32_t>(N), 1u, 1u}, dItems, false, &kErr)) {
        return ev::throwError("DiffTape.spatializeAudio: spatial_delay_fwd failed: " + kErr);
    }

    // 2. Device-resident 1-pole air-absorption IIR + stereo/left/right scatter
    std::vector<KernelDispatchItem> iirItems;
    iirItems.reserve(11);
    pushT(iirItems, &sv->xDelL);
    pushT(iirItems, &sv->xDelR);
    pushT(iirItems, &sv->yLpL);
    pushT(iirItems, &sv->yLpR);
    pushT(iirItems, stereoPtr);
    pushT(iirItems, leftPtr);
    pushT(iirItems, rightPtr);
    pushI32(iirItems, static_cast<int32_t>(N));
    pushF32(iirItems, static_cast<float>(pole));
    pushF32(iirItems, static_cast<float>(gL));
    pushF32(iirItems, static_cast<float>(gR));
    if (!dispatchCompiledKernelOnTensors(*kIirFwd, brokernel::GridShape{2u, 1u, 1u}, iirItems, false, &kErr)) {
        return ev::throwError("DiffTape.spatializeAudio: spatial_iir_fwd failed: " + kErr);
    }

    sv->waveSlot = st->ensureSlot(args[0], waveT, false);
    sv->srcSlot = st->ensureSlot(args[1], srcT, false);
    sv->lisSlot = st->ensureSlot(args[2], lisT, false);
    if (rightT) sv->rightSlot = st->ensureSlot(rightJs, rightT, false);
    if (waveT->dtype != brotensor::Dtype::FP32) sv->waveCast = std::move(waveFp32Holder);

    const bool anyReq = st->slots[sv->waveSlot].requiresGrad ||
                        st->slots[sv->srcSlot].requiresGrad ||
                        st->slots[sv->lisSlot].requiresGrad ||
                        (sv->rightSlot >= 0 && st->slots[sv->rightSlot].requiresGrad);
    sv->stereoOutSlot = st->ensureSlot(stereoJs.get(), stereoPtr, anyReq);
    sv->leftOutSlot = st->ensureSlot(leftJs.get(), leftPtr, anyReq);
    sv->rightOutSlot = st->ensureSlot(rightOutJs.get(), rightPtr, anyReq);

    if (anyReq && st->recording) {
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = sv->stereoOutSlot;
        op.customBackward = [sv](DiffTapeState& tapeSt, const TapeOp&, std::string* err) -> bool {
            const bool hS = tapeSt.slots[sv->stereoOutSlot].hasGrad;
            const bool hL = tapeSt.slots[sv->leftOutSlot].hasGrad;
            const bool hR = tapeSt.slots[sv->rightOutSlot].hasGrad;
            if (!hS && !hL && !hR) return true;

            auto modB = getSpatialAudioKernels(err);
            const brokernel::CompiledKernel* kIirBwd = modB ? findSpatialKernel(*modB, "spatial_iir_bwd") : nullptr;
            const brokernel::CompiledKernel* kDelayBwd = modB ? findSpatialKernel(*modB, "spatial_delay_bwd") : nullptr;
            if (!kIirBwd || !kDelayBwd) {
                if (err && err->empty()) *err = "missing spatial audio backward kernels";
                return false;
            }

            const int N = sv->N;
            const brotensor::Device dev = sv->dev;
            brotensor::Tensor dummyS = brotensor::Tensor::zeros_on(dev, 2, 1, brotensor::Dtype::FP32);
            brotensor::Tensor* dS = hS ? &tapeSt.slots[sv->stereoOutSlot].grad : &dummyS;
            brotensor::Tensor* dL = hL ? &tapeSt.slots[sv->leftOutSlot].grad : &dummyS;
            brotensor::Tensor* dR = hR ? &tapeSt.slots[sv->rightOutSlot].grad : &dummyS;

            brotensor::Tensor dXdL = brotensor::Tensor::empty_on(dev, N, 1, brotensor::Dtype::FP32);
            brotensor::Tensor dXdR = brotensor::Tensor::empty_on(dev, N, 1, brotensor::Dtype::FP32);
            brotensor::Tensor scalarGrads = brotensor::Tensor::zeros_on(dev, 5, 1, brotensor::Dtype::FP32);

            auto pT = [](std::vector<KernelDispatchItem>& v, brotensor::Tensor* t) {
                KernelDispatchItem it; it.tensor = t; v.push_back(it);
            };
            auto pI = [](std::vector<KernelDispatchItem>& v, int32_t x) {
                KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(x); v.push_back(it);
            };
            auto pF = [](std::vector<KernelDispatchItem>& v, float x) {
                KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(x); v.push_back(it);
            };

            // 1. Reverse IIR recurrence on device
            std::vector<KernelDispatchItem> ibItems;
            ibItems.reserve(17);
            pT(ibItems, dS);
            pT(ibItems, dL);
            pT(ibItems, dR);
            pT(ibItems, &sv->xDelL);
            pT(ibItems, &sv->xDelR);
            pT(ibItems, &sv->yLpL);
            pT(ibItems, &sv->yLpR);
            pT(ibItems, &dXdL);
            pT(ibItems, &dXdR);
            pT(ibItems, &scalarGrads);
            pI(ibItems, static_cast<int32_t>(N));
            pI(ibItems, hS ? 1 : 0);
            pI(ibItems, hL ? 1 : 0);
            pI(ibItems, hR ? 1 : 0);
            pF(ibItems, static_cast<float>(sv->pole));
            pF(ibItems, static_cast<float>(sv->gL));
            pF(ibItems, static_cast<float>(sv->gR));
            if (!dispatchCompiledKernelOnTensors(*kIirBwd, brokernel::GridShape{2u, 1u, 1u}, ibItems, false, err)) {
                return false;
            }

            // 2. Delay pullback + race-free dWave gather on device
            const bool needWave = tapeSt.slots[sv->waveSlot].requiresGrad;
            brotensor::Tensor dWaveBuf = brotensor::Tensor::empty_on(
                dev, sv->waveRows, sv->waveCols, brotensor::Dtype::FP32);
            brotensor::Tensor* waveSrc = sv->waveCast.data ? &sv->waveCast : tapeSt.slots[sv->waveSlot].value;

            const int32_t cL = static_cast<int32_t>(std::ceil(sv->tauL));
            const float fracL = static_cast<float>(static_cast<double>(cL) - sv->tauL);
            const int32_t cR = static_cast<int32_t>(std::ceil(sv->tauR));
            const float fracR = static_cast<float>(static_cast<double>(cR) - sv->tauR);

            std::vector<KernelDispatchItem> dbItems;
            dbItems.reserve(11);
            pT(dbItems, waveSrc);
            pT(dbItems, &dXdL);
            pT(dbItems, &dXdR);
            pT(dbItems, &dWaveBuf);
            pT(dbItems, &scalarGrads);
            pI(dbItems, static_cast<int32_t>(N));
            pI(dbItems, cL);
            pF(dbItems, fracL);
            pI(dbItems, cR);
            pF(dbItems, fracR);
            pI(dbItems, needWave ? 1 : 0);
            if (!dispatchCompiledKernelOnTensors(*kDelayBwd, brokernel::GridShape{static_cast<uint32_t>(N), 1u, 1u}, dbItems, false, err)) {
                return false;
            }

            if (needWave) {
                const auto* wVal = tapeSt.slots[sv->waveSlot].value;
                if (wVal && wVal->dtype != brotensor::Dtype::FP32) {
                    tapeSt.accumulateGrad(sv->waveSlot, brotensor::cast(dWaveBuf, wVal->dtype));
                } else {
                    tapeSt.accumulateGrad(sv->waveSlot, dWaveBuf);
                }
            }

            // Read back ONLY 20 bytes ([dGL, dGR, dPole, dTauL, dTauR]) for 3-vector geometry chain rule.
            float sg[5] = {};
            scalarGrads.copy_to_host_raw(sg, sizeof(sg));
            const double dGL = static_cast<double>(sg[0]);
            const double dGR = static_cast<double>(sg[1]);
            const double dPole = static_cast<double>(sg[2]);
            const double dTauL = static_cast<double>(sg[3]);
            const double dTauR = static_cast<double>(sg[4]);

            double dDist = 0.0, dSin = 0.0;
            const double dGDist = dGL * sv->panL + dGR * sv->panR;
            const double denom = sv->refDist + sv->dist;
            dDist += dGDist * (-sv->refDist / (denom * denom));
            dSin += dGL * sv->gDist * (-0.25 * sv->ildStrength / sv->panL);
            dSin += dGR * sv->gDist * (0.25 * sv->ildStrength / sv->panR);

            const double dTauLRaw = (sv->tauLRaw > 0.0) ? dTauL : 0.0;
            const double dTauRRaw = (sv->tauRRaw > 0.0) ? dTauR : 0.0;
            dDist += (dTauLRaw + dTauRRaw) * (sv->sr / sv->speedOfSound);
            dSin += 0.5 * (dTauLRaw - dTauRRaw) * (sv->headRadius * sv->sr / sv->speedOfSound);

            if (!sv->poleClamped) {
                dDist += dPole * (sv->airAbsorp * sv->expAir);
            }

            const double dSinRaw = sv->sinClamped ? 0.0 : dSin;
            std::array<double, 3> dUVec = {
                dSinRaw * sv->rUnit[0],
                dSinRaw * sv->rUnit[1],
                dSinRaw * sv->rUnit[2],
            };
            const double uDotDu = sv->uVec[0] * dUVec[0] + sv->uVec[1] * dUVec[1] + sv->uVec[2] * dUVec[2];
            std::array<double, 3> dDVec{};
            for (int k = 0; k < 3; ++k) {
                dDVec[k] = dDist * sv->uVec[k] + (dUVec[k] - uDotDu * sv->uVec[k]) / sv->dist;
            }

            auto accumVec3 = [&](int slotId, const float g[3], int rows, int cols) {
                const auto* dst = tapeSt.slots[slotId].value;
                const brotensor::Device dstDev = dst ? dst->device : dev;
                brotensor::Tensor t = brotensor::Tensor::from_host_on(dstDev, g, rows, cols);
                if (dst && dst->dtype != brotensor::Dtype::FP32) {
                    tapeSt.accumulateGrad(slotId, brotensor::cast(t, dst->dtype));
                } else {
                    tapeSt.accumulateGrad(slotId, t);
                }
            };
            if (tapeSt.slots[sv->srcSlot].requiresGrad) {
                float gs[3] = {static_cast<float>(dDVec[0]), static_cast<float>(dDVec[1]), static_cast<float>(dDVec[2])};
                accumVec3(sv->srcSlot, gs, sv->srcRows, sv->srcCols);
            }
            if (tapeSt.slots[sv->lisSlot].requiresGrad) {
                float gl[3] = {static_cast<float>(-dDVec[0]), static_cast<float>(-dDVec[1]), static_cast<float>(-dDVec[2])};
                accumVec3(sv->lisSlot, gl, sv->lisRows, sv->lisCols);
            }
            if (sv->rightSlot >= 0 && tapeSt.slots[sv->rightSlot].requiresGrad) {
                std::array<double, 3> dRUnit = {
                    dSinRaw * sv->uVec[0],
                    dSinRaw * sv->uVec[1],
                    dSinRaw * sv->uVec[2],
                };
                const double rDotDr = sv->rUnit[0] * dRUnit[0] + sv->rUnit[1] * dRUnit[1] + sv->rUnit[2] * dRUnit[2];
                float gr[3];
                for (int k = 0; k < 3; ++k) {
                    gr[k] = static_cast<float>((dRUnit[k] - rDotDr * sv->rUnit[k]) / sv->rNorm);
                }
                accumVec3(sv->rightSlot, gr, sv->rightRows, sv->rightCols);
            }
            return true;
        };
        st->ops.push_back(std::move(op));
    }

    ev::ObjectBuilder out;
    out.set("stereo", stereoJs.get());
    out.set("left", leftJs.get());
    out.set("right", rightOutJs.get());
    return out.get();
}

}  // namespace

void registerDiffTapeSpatialAudioMethods(ev::ObjectBuilder& b) {
    b.def("spatializeAudio", 4, js_tapeSpatializeAudio);
}

}  // namespace bro::bronze_host::diff_tape_detail
