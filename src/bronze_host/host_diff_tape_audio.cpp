// Differentiable GPU-resident physical modal impact synthesizer (`tape.modalSynth`)
// and perceptual Bark/STFT + LTAS + decay-envelope critic (`tape.audioPerceptualLoss`)
// matching `bro.ear.compare` & `bro.ear.loudness` on `DiffTape`.

#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

constexpr int kBarkBands = 48;

static const char* kAudioModalSrc = R"BK(
@kernel @grid(1)
pub fn modal_synth_fwd(
    g: grid<1>,
    modes: read_store<f32, 1>,
    out_wave: write_store<f32, 1>,
    num_modes: i32,
    num_samples: i32,
    inv_sr: f32,
    inv_tau: f32
) {
    let n: i32 = g.x();
    if n >= num_samples { return; }
    let t: f32 = (n as f32) * inv_sr;
    let onset: f32 = 1.0 - exp(-t * inv_tau);
    var acc: f32 = 0.0;
    for (var m: i32 = 0; m < num_modes; m += 1) {
        let b: i32 = m * 4;
        let freq: f32 = max(modes[b + 0], 1.0);
        let t60: f32 = max(modes[b + 1], 1.0e-3);
        let gain: f32 = modes[b + 2];
        let phase: f32 = modes[b + 3];
        let alpha: f32 = 6.90775528 / t60;
        let env: f32 = exp(-min(alpha * t, 40.0));
        acc = acc + gain * env * sin(6.283185307 * freq * t + phase);
    }
    out_wave[n] = onset * acc;
}

@kernel @grid(1)
pub fn modal_synth_bwd(
    g: grid<1>,
    modes: read_store<f32, 1>,
    d_wave: read_store<f32, 1>,
    d_modes: write_store<f32, 1>,
    num_modes: i32,
    num_samples: i32,
    inv_sr: f32,
    inv_tau: f32
) {
    let m: i32 = g.x();
    if m >= num_modes { return; }
    let b: i32 = m * 4;
    let freq_raw: f32 = modes[b + 0];
    let t60_raw: f32 = modes[b + 1];
    let gain: f32 = modes[b + 2];
    let phase: f32 = modes[b + 3];
    let freq: f32 = max(freq_raw, 1.0);
    let t60: f32 = max(t60_raw, 1.0e-3);
    let alpha: f32 = 6.90775528 / t60;
    var freq_active: f32 = 0.0;
    if freq_raw > 1.0 { freq_active = 1.0; }
    var t60_active: f32 = 0.0;
    if t60_raw > 1.0e-3 { t60_active = 1.0; }

    var g_freq: f32 = 0.0;
    var g_t60: f32 = 0.0;
    var g_gain: f32 = 0.0;
    var g_phase: f32 = 0.0;
    for (var n: i32 = 0; n < num_samples; n += 1) {
        let t: f32 = (n as f32) * inv_sr;
        let onset: f32 = 1.0 - exp(-t * inv_tau);
        let w: f32 = d_wave[n] * onset;
        let at: f32 = alpha * t;
        let clamped_at: f32 = min(at, 40.0);
        let env: f32 = exp(-clamped_at);
        let ang: f32 = 6.283185307 * freq * t + phase;
        let s: f32 = sin(ang);
        let c: f32 = cos(ang);
        let we: f32 = w * env;
        g_gain = g_gain + we * s;
        g_phase = g_phase + we * gain * c;
        g_freq = g_freq + freq_active * we * gain * c * (6.283185307 * t);
        if at < 40.0 {
            g_t60 = g_t60 + t60_active * we * gain * s * (at / t60);
        }
    }
    d_modes[b + 0] = g_freq;
    d_modes[b + 1] = g_t60;
    d_modes[b + 2] = g_gain;
    d_modes[b + 3] = g_phase;
}
)BK";

static const char* kAudioCriticSrc = R"BK(
// The Hann-windowed DFT of each frame at bins 0..num_bins-1 (bin j at j * sr / win), for each
// `(frame, bin)` pair in parallel. (The angle is reduced to whole turns in integers first.)
@kernel @grid(1)
pub fn audio_frame_dft_fwd(
    g: grid<1>,
    wave: read_store<f32, 1>,
    re_out: write_store<f32, 1>,
    im_out: write_store<f32, 1>,
    num_frames: i32,
    num_bins: i32,
    win: i32,
    hop: i32
) {
    let idx: i32 = g.x();
    if idx >= num_frames * num_bins { return; }
    let f: i32 = idx / num_bins;
    let j: i32 = idx - f * num_bins;
    let start: i32 = f * hop;
    let inv_wm1: f32 = 6.283185307 / max((win as f32) - 1.0, 1.0);
    let turn: f32 = 6.283185307 / (win as f32);
    var re: f32 = 0.0;
    var im: f32 = 0.0;
    for (var k: i32 = 0; k < win; k += 1) {
        let hw: f32 = 0.5 - 0.5 * cos(inv_wm1 * (k as f32));
        let s: f32 = wave[start + k] * hw;
        let ang: f32 = turn * (((j * k) % win) as f32);
        re = re + s * cos(ang);
        im = im - s * sin(ang);
    }
    re_out[idx] = re;
    im_out[idx] = im;
}

// Each Bark band's power: the power of every bin it overlaps (bin j spans j - 0.5 .. j + 0.5; `edges`
// holds the num_bands + 1 band edges in bins), so a band is measured over all of its width; then
// compressed as heard (log-Bark in dB blended with Zwicker specific loudness E^0.23).
@kernel @grid(1)
pub fn audio_band_fwd(
    g: grid<1>,
    re_in: read_store<f32, 1>,
    im_in: read_store<f32, 1>,
    edges: read_store<f32, 1>,
    spec_out: write_store<f32, 1>,
    pwr_out: write_store<f32, 1>,
    num_frames: i32,
    num_bins: i32,
    num_bands: i32,
    norm: f32
) {
    let idx: i32 = g.x();
    if idx >= num_frames * num_bands { return; }
    let f: i32 = idx / num_bands;
    let b: i32 = idx - f * num_bands;
    let lo: f32 = edges[b];
    let hi: f32 = edges[b + 1];
    let j0: i32 = max(0, (lo - 0.5) as i32);
    let j1: i32 = min(num_bins - 1, (hi + 0.5) as i32);
    var p: f32 = 0.0;
    for (var j: i32 = j0; j <= j1; j += 1) {
        let jf: f32 = j as f32;
        let ov: f32 = max(0.0, min(hi, jf + 0.5) - max(lo, jf - 0.5));
        let at: i32 = f * num_bins + j;
        p = p + ov * (re_in[at] * re_in[at] + im_in[at] * im_in[at]);
    }
    let pwr: f32 = p * norm;
    pwr_out[idx] = pwr;
    spec_out[idx] = 0.15 * log(pwr + 1.0e-6) + exp(0.23 * log(pwr + 1.0e-7));
}

// d_spec -> each bin's re and im, for each `(frame, bin)` pair.
@kernel @grid(1)
pub fn audio_band_bwd(
    g: grid<1>,
    d_spec: read_store<f32, 1>,
    pwr_in: read_store<f32, 1>,
    edges: read_store<f32, 1>,
    re_in: read_store<f32, 1>,
    im_in: read_store<f32, 1>,
    d_re: write_store<f32, 1>,
    d_im: write_store<f32, 1>,
    num_frames: i32,
    num_bins: i32,
    num_bands: i32,
    norm: f32
) {
    let idx: i32 = g.x();
    if idx >= num_frames * num_bins { return; }
    let f: i32 = idx / num_bins;
    let j: i32 = idx - f * num_bins;
    let jf: f32 = j as f32;
    var d_bin: f32 = 0.0;
    for (var b: i32 = 0; b < num_bands; b += 1) {
        let ov: f32 = max(0.0, min(edges[b + 1], jf + 0.5) - max(edges[b], jf - 0.5));
        if ov > 0.0 {
            let at: i32 = f * num_bands + b;
            let pwr: f32 = pwr_in[at];
            d_bin = d_bin + ov * d_spec[at] * (0.15 / (pwr + 1.0e-6) + 0.23 * exp(-0.77 * log(pwr + 1.0e-7)));
        }
    }
    d_re[idx] = 2.0 * norm * d_bin * re_in[idx];
    d_im[idx] = 2.0 * norm * d_bin * im_in[idx];
}

// Per-sample lock-free reverse pass from each frame's d_re / d_im -> d_wave (each sample touches <= win/hop frames).
@kernel @grid(1)
pub fn audio_frame_dft_bwd(
    g: grid<1>,
    d_re: read_store<f32, 1>,
    d_im: read_store<f32, 1>,
    d_wave: rw_store<f32, 1>,
    num_samples: i32,
    num_frames: i32,
    num_bins: i32,
    win: i32,
    hop: i32
) {
    let n: i32 = g.x();
    if n >= num_samples { return; }
    let f_min: i32 = max(0, (n - win + hop) / hop);
    let f_max: i32 = min(num_frames - 1, n / hop);
    if f_min > f_max { return; }
    let inv_wm1: f32 = 6.283185307 / max((win as f32) - 1.0, 1.0);
    let turn: f32 = 6.283185307 / (win as f32);
    var acc: f32 = 0.0;
    for (var f: i32 = f_min; f <= f_max; f += 1) {
        let k: i32 = n - f * hop;
        if k >= 0 && k < win {
            let hw: f32 = 0.5 - 0.5 * cos(inv_wm1 * (k as f32));
            let fbase: i32 = f * num_bins;
            var s: f32 = 0.0;
            for (var j: i32 = 0; j < num_bins; j += 1) {
                let ang: f32 = turn * (((j * k) % win) as f32);
                s = s + d_re[fbase + j] * cos(ang) - d_im[fbase + j] * sin(ang);
            }
            acc = acc + hw * s;
        }
    }
    d_wave[n] = d_wave[n] + acc;
}

// Compute Charbonnier L1 distance on time-frequency Bark spectra + LTAS + d_spec_p / d_spec_t
@kernel @grid(1)
pub fn audio_spec_loss_bwd(
    g: grid<1>,
    spec_p: read_store<f32, 1>,
    spec_t: read_store<f32, 1>,
    ltas_p: read_store<f32, 1>,
    ltas_t: read_store<f32, 1>,
    d_spec_p: write_store<f32, 1>,
    d_spec_t: write_store<f32, 1>,
    loss_terms: write_store<f32, 1>,
    num_frames: i32,
    num_bands: i32,
    w_tf: f32,
    w_ltas: f32
) {
    let idx: i32 = g.x();
    let total: i32 = num_frames * num_bands;
    if idx >= total { return; }
    let b: i32 = idx - (idx / num_bands) * num_bands;
    let eps: f32 = 1.0e-4;

    let diff_tf: f32 = spec_p[idx] - spec_t[idx];
    let r_tf: f32 = sqrt(diff_tf * diff_tf + eps * eps);
    let inv_tot: f32 = 1.0 / (total as f32);
    let g_tf: f32 = (w_tf * inv_tot) * (diff_tf / r_tf);

    let diff_lt: f32 = ltas_p[b] - ltas_t[b];
    let r_lt: f32 = sqrt(diff_lt * diff_lt + eps * eps);
    let g_lt: f32 = (w_ltas * inv_tot) * (diff_lt / r_lt);

    d_spec_p[idx] = g_tf + g_lt;
    d_spec_t[idx] = -(g_tf + g_lt);
    loss_terms[idx] = (w_tf * r_tf + w_ltas * r_lt) * inv_tot;
}

@kernel @grid(1)
pub fn audio_ltas_mean(
    g: grid<1>,
    spec: read_store<f32, 1>,
    ltas_out: write_store<f32, 1>,
    num_frames: i32,
    num_bands: i32
) {
    let b: i32 = g.x();
    if b >= num_bands { return; }
    var acc: f32 = 0.0;
    for (var f: i32 = 0; f < num_frames; f += 1) {
        acc = acc + spec[f * num_bands + b];
    }
    ltas_out[b] = acc / (num_frames as f32);
}

// Temporal log-RMS decay envelope loss (directly aligns modal t60 decays)
@kernel @grid(1)
pub fn audio_env_fwd(
    g: grid<1>,
    wave_p: read_store<f32, 1>,
    wave_t: read_store<f32, 1>,
    env_p_out: write_store<f32, 1>,
    env_t_out: write_store<f32, 1>,
    loss_out: write_store<f32, 1>,
    num_frames: i32,
    win: i32,
    hop: i32,
    w_env: f32
) {
    let f: i32 = g.x();
    if f >= num_frames { return; }
    let start: i32 = f * hop;
    var sp: f32 = 0.0;
    var st: f32 = 0.0;
    for (var k: i32 = 0; k < win; k += 1) {
        let vp: f32 = wave_p[start + k];
        let vt: f32 = wave_t[start + k];
        sp = sp + vp * vp;
        st = st + vt * vt;
    }
    let inv_w: f32 = 1.0 / (win as f32);
    let ep: f32 = sp * inv_w;
    let et: f32 = st * inv_w;
    env_p_out[f] = ep;
    env_t_out[f] = et;
    let diff: f32 = 0.25 * (log(ep + 1.0e-5) - log(et + 1.0e-5));
    loss_out[f] = (w_env / (num_frames as f32)) * sqrt(diff * diff + 1.0e-8);
}

@kernel @grid(1)
pub fn audio_env_bwd(
    g: grid<1>,
    wave_p: read_store<f32, 1>,
    wave_t: read_store<f32, 1>,
    env_p: read_store<f32, 1>,
    env_t: read_store<f32, 1>,
    d_wave_p: rw_store<f32, 1>,
    d_wave_t: rw_store<f32, 1>,
    num_samples: i32,
    num_frames: i32,
    win: i32,
    hop: i32,
    w_env: f32
) {
    let n: i32 = g.x();
    if n >= num_samples { return; }
    let f_min: i32 = max(0, (n - win + hop) / hop);
    let f_max: i32 = min(num_frames - 1, n / hop);
    if f_min > f_max { return; }

    let scale: f32 = (w_env / (num_frames as f32)) * (0.5 / (win as f32));
    var gp: f32 = 0.0;
    var gt: f32 = 0.0;
    for (var f: i32 = f_min; f <= f_max; f += 1) {
        let k: i32 = n - f * hop;
        if k >= 0 && k < win {
            let ep: f32 = env_p[f];
            let et: f32 = env_t[f];
            let diff: f32 = 0.25 * (log(ep + 1.0e-5) - log(et + 1.0e-5));
            let sgn: f32 = diff / sqrt(diff * diff + 1.0e-8);
            gp = gp + scale * sgn * (wave_p[n] / (ep + 1.0e-5));
            gt = gt - scale * sgn * (wave_t[n] / (et + 1.0e-5));
        }
    }
    d_wave_p[n] = d_wave_p[n] + gp;
    d_wave_t[n] = d_wave_t[n] + gt;
}

@kernel @grid(1)
pub fn audio_sum_f32(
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

struct AudioKernelSet {
    std::shared_ptr<const brokernel::CompileResult> modalMod;
    std::shared_ptr<const brokernel::CompileResult> criticMod;
    const brokernel::CompiledKernel* modalFwd = nullptr;
    const brokernel::CompiledKernel* modalBwd = nullptr;
    const brokernel::CompiledKernel* dftFwd = nullptr;
    const brokernel::CompiledKernel* dftBwd = nullptr;
    const brokernel::CompiledKernel* bandFwd = nullptr;
    const brokernel::CompiledKernel* bandBwd = nullptr;
    const brokernel::CompiledKernel* ltasMean = nullptr;
    const brokernel::CompiledKernel* specLossBwd = nullptr;
    const brokernel::CompiledKernel* envFwd = nullptr;
    const brokernel::CompiledKernel* envBwd = nullptr;
    const brokernel::CompiledKernel* sumF32 = nullptr;
};

const AudioKernelSet* getAudioKernels(std::string* err) {
    static std::mutex s_mu;
    static AudioKernelSet s_set;
    static bool s_ready = false;
    std::lock_guard<std::mutex> lk(s_mu);
    if (s_ready) return &s_set;

    brokernel::Compiler compiler;
    brokernel::CompileOptions copts;
    copts.compile_cpu = true;
    copts.compile_all_functions = true;

    auto mmod = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kAudioModalSrc, "diff_tape_audio_modal.bk", copts));
    if (!mmod->ok) {
        if (err) *err = "modal_synth compile failed: " + mmod->diagnostics.format_all();
        return nullptr;
    }
    auto cmod = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kAudioCriticSrc, "diff_tape_audio_critic.bk", copts));
    if (!cmod->ok) {
        if (err) *err = "audio_critic compile failed: " + cmod->diagnostics.format_all();
        return nullptr;
    }

    s_set.modalFwd = mmod->find_kernel("modal_synth_fwd");
    s_set.modalBwd = mmod->find_kernel("modal_synth_bwd");
    s_set.dftFwd = cmod->find_kernel("audio_frame_dft_fwd");
    s_set.dftBwd = cmod->find_kernel("audio_frame_dft_bwd");
    s_set.bandFwd = cmod->find_kernel("audio_band_fwd");
    s_set.bandBwd = cmod->find_kernel("audio_band_bwd");
    s_set.ltasMean = cmod->find_kernel("audio_ltas_mean");
    s_set.specLossBwd = cmod->find_kernel("audio_spec_loss_bwd");
    s_set.envFwd = cmod->find_kernel("audio_env_fwd");
    s_set.envBwd = cmod->find_kernel("audio_env_bwd");
    s_set.sumF32 = cmod->find_kernel("audio_sum_f32");
    if (!s_set.modalFwd || !s_set.modalBwd || !s_set.dftFwd || !s_set.dftBwd || !s_set.bandFwd || !s_set.bandBwd || !s_set.ltasMean ||
        !s_set.specLossBwd || !s_set.envFwd || !s_set.envBwd || !s_set.sumF32) {
        if (err) *err = "missing audio critic kernel entry point";
        return nullptr;
    }
    s_set.modalMod = std::move(mmod);
    s_set.criticMod = std::move(cmod);
    s_ready = true;
    return &s_set;
}

// The edges of the Bark bands, in bins of a `win`-sample DFT: band centres evenly spaced in Bark from
// ~60 Hz to min(12000 Hz, 0.45 * sr), each band reaching halfway to its neighbours. Also how many bins
// reach the top edge.
std::vector<float> buildBarkEdges(float sampleRate, int win, int* numBins) {
    const float maxHz = std::min(12000.0f, 0.45f * sampleRate);
    const float zMin = 0.6f; // ~60 Hz
    const float zMax = 13.0f * std::atan(0.00076f * maxHz) + 3.5f * std::atan(std::pow(maxHz / 7500.0f, 2.0f));
    const float dz = (zMax - zMin) / static_cast<float>(kBarkBands - 1);
    std::vector<float> edges(kBarkBands + 1);
    for (int e = 0; e <= kBarkBands; ++e) {
        // Traunmueller inverse Bark approximation
        const float hz = std::clamp(600.0f * std::sinh((zMin + (static_cast<float>(e) - 0.5f) * dz) / 6.0f), 0.0f, 0.5f * sampleRate);
        edges[static_cast<size_t>(e)] = hz * static_cast<float>(win) / sampleRate;
    }
    *numBins = std::min(win / 2 + 1, static_cast<int>(std::ceil(edges.back() + 0.5f)) + 1);
    return edges;
}

// What turns a band's summed bin power into its share of the signal's power: 2 / (win * sum(hann^2)),
// so white noise of variance v puts v * (band width) / (sr / 2) in each band.
float bandNorm(int win) {
    double s = 0.0;
    for (int k = 0; k < win; ++k) {
        const double h = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979323846 * k / std::max(1, win - 1));
        s += h * h;
    }
    return static_cast<float>(2.0 / (static_cast<double>(win) * s));
}

} // namespace

Value js_tapeModalSynth(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "modalSynth");
    if (!st) return ev::undefined();
    if (args.size() < 2) {
        return ev::throwTypeError("DiffTape.modalSynth(modesTensor, numSamples, opts?) requires 2 args");
    }
    brotensor::Tensor* modes = requireTapeTensor(args[0], "modalSynth");
    if (!modes) return ev::undefined();
    if (modes->cols != 4 || modes->rows <= 0 || modes->rows > 64 || modes->dtype != brotensor::Dtype::FP32) {
        return ev::throwTypeError("DiffTape.modalSynth: modesTensor must be (M, 4) FP32 with 1 <= M <= 64");
    }
    const int numSamples = static_cast<int>(ev::toDouble(args[1]));
    if (numSamples < 16 || numSamples > 480000) {
        return ev::throwRangeError("DiffTape.modalSynth: numSamples must be in [16, 480000]");
    }
    const ev::Options opts(args.size() >= 3 ? args[2] : ev::undefined(), "DiffTape.modalSynth", {"sampleRate", "contactSec"});
    const float sampleRate = static_cast<float>(std::max(1000.0, readOptDouble(opts, "sampleRate", 48000.0)));
    const float contactSec = static_cast<float>(std::max(1e-5, readOptDouble(opts, "contactSec", 0.0015)));

    std::string err;
    const AudioKernelSet* ks = getAudioKernels(&err);
    if (!ks) return ev::throwError("DiffTape.modalSynth: " + err);

    try {
        const brotensor::Device dev = modes->device;
        st->lastDevice = dev;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(dev, numSamples, 1, brotensor::Dtype::FP32, outPtr);

        auto data = std::make_shared<ModalSynthOpData>();
        data->numModes = modes->rows;
        data->numSamples = numSamples;
        data->invSampleRate = 1.0f / sampleRate;
        data->invContactTau = 1.0f / contactSec;

        auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
        auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
        auto fItem = [](float v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };

        const std::array<KernelDispatchItem, 6> items = {
            tItem(modes), tItem(outPtr), iItem(data->numModes), iItem(numSamples),
            fItem(data->invSampleRate), fItem(data->invContactTau),
        };
        if (!dispatchCompiledKernelOnTensors(*ks->modalFwd, brokernel::GridShape(static_cast<uint32_t>(numSamples)), items, false, &err)) {
            return ev::throwError("DiffTape.modalSynth: forward failed: " + err);
        }

        const int inSlot = st->ensureSlot(args[0], modes);
        const int outSlot = st->ensureSlot(outVal, outPtr, st->slots[inSlot].requiresGrad);
        TapeOp op;
        op.kind = OpKind::ModalSynth;
        op.in0 = inSlot;
        op.outSlot = outSlot;
        op.modalData = std::move(data);
        if (st->recording) st->ops.push_back(std::move(op));
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.modalSynth: ") + ex.what());
    }
}

bool backwardModalSynthOp(DiffTapeState& st, const TapeOp& op, std::string* err) {
    if (op.outSlot < 0 || op.in0 < 0 || !op.modalData) return true;
    if (!st.slots[op.outSlot].hasGrad || !st.slots[op.in0].requiresGrad) return true;

    const AudioKernelSet* ks = getAudioKernels(err);
    if (!ks) return false;

    const ModalSynthOpData& data = *op.modalData;
    brotensor::Tensor* modes = st.slots[op.in0].value;
    brotensor::Tensor& dOutWave = st.slots[op.outSlot].grad;
    brotensor::Tensor dModes = brotensor::Tensor::zeros_on(modes->device, data.numModes, 4, brotensor::Dtype::FP32);

    auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
    auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    auto fItem = [](float v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };

    const std::array<KernelDispatchItem, 7> bwdItems = {
        tItem(modes), tItem(&dOutWave), tItem(&dModes), iItem(data.numModes), iItem(data.numSamples),
        fItem(data.invSampleRate), fItem(data.invContactTau),
    };
    if (!dispatchCompiledKernelOnTensors(*ks->modalBwd, brokernel::GridShape(static_cast<uint32_t>(data.numModes)), bwdItems, false, err)) {
        return false;
    }
    st.accumulateGrad(op.in0, dModes);
    return true;
}

Value js_tapeAudioPerceptualLoss(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "audioPerceptualLoss");
    if (!st) return ev::undefined();
    if (args.size() < 2) {
        return ev::throwTypeError("DiffTape.audioPerceptualLoss(predWave, targetWave, opts?) requires 2 tensors");
    }
    brotensor::Tensor* pred = requireTapeTensor(args[0], "audioPerceptualLoss");
    brotensor::Tensor* target = requireTapeTensor(args[1], "audioPerceptualLoss");
    if (!pred || !target) return ev::undefined();
    const int nSamples = pred->size();
    if (nSamples != target->size() || nSamples < 256 ||
        pred->dtype != brotensor::Dtype::FP32 || target->dtype != brotensor::Dtype::FP32) {
        return ev::throwTypeError("DiffTape.audioPerceptualLoss: matching FP32 waveform tensors (>= 256 samples) required");
    }

    const ev::Options opts(args.size() >= 3 ? args[2] : ev::undefined(), "DiffTape.audioPerceptualLoss",
                           {"sampleRate", "envWeight", "barkWeight", "ltasWeight"});
    const float sampleRate = static_cast<float>(std::max(1000.0, readOptDouble(opts, "sampleRate", 48000.0)));
    const float wEnv = static_cast<float>(std::max(0.0, readOptDouble(opts, "envWeight", 0.35)));
    const float wBark = static_cast<float>(std::max(0.0, readOptDouble(opts, "barkWeight", 0.45)));
    const float wLtas = static_cast<float>(std::max(0.0, readOptDouble(opts, "ltasWeight", 0.20)));

    std::string err;
    const AudioKernelSet* ks = getAudioKernels(&err);
    if (!ks) return ev::throwError("DiffTape.audioPerceptualLoss: " + err);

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

        brotensor::Tensor dWaveP = brotensor::Tensor::zeros_on(dev, pred->rows, pred->cols, brotensor::Dtype::FP32);
        brotensor::Tensor dWaveT = brotensor::Tensor::zeros_on(dev, target->rows, target->cols, brotensor::Dtype::FP32);
        brotensor::Tensor sumBuf = brotensor::Tensor::zeros_on(dev, 1, 1, brotensor::Dtype::FP32);
        double totalLoss = 0.0;

        // Multi-resolution Bark STFT + LTAS (transient W=256 + modal W=1024 when signal fits)
        struct ResSpec { int win; int hop; float scale; };
        std::vector<ResSpec> scales;
        if (nSamples >= 1024) {
            scales.push_back({256, 128, 0.45f});
            scales.push_back({1024, 256, 0.55f});
        } else {
            scales.push_back({256, 64, 1.0f});
        }

        if (wBark > 0.0f || wLtas > 0.0f) {
            for (const ResSpec& rs : scales) {
                const int nFrames = (nSamples - rs.win) / rs.hop + 1;
                if (nFrames <= 0) continue;
                const int nPairs = nFrames * kBarkBands;
                int nBins = 0;
                const std::vector<float> edgesHost = buildBarkEdges(sampleRate, rs.win, &nBins);
                const float norm = bandNorm(rs.win);
                const int nCells = nFrames * nBins;
                brotensor::Tensor edgesT = brotensor::Tensor::from_host_on(dev, edgesHost.data(), kBarkBands + 1, 1);

                auto zeros = [&](int r, int c) { return brotensor::Tensor::zeros_on(dev, r, c, brotensor::Dtype::FP32); };
                brotensor::Tensor specP = zeros(nFrames, kBarkBands), pwrP = zeros(nFrames, kBarkBands), reP = zeros(nFrames, nBins), imP = zeros(nFrames, nBins);
                brotensor::Tensor specT = zeros(nFrames, kBarkBands), pwrT = zeros(nFrames, kBarkBands), reT = zeros(nFrames, nBins), imT = zeros(nFrames, nBins);

                for (auto [wave, re, im, spec, pwr] : {std::tuple{pred, &reP, &imP, &specP, &pwrP}, std::tuple{target, &reT, &imT, &specT, &pwrT}}) {
                    const std::array<KernelDispatchItem, 7> dft = {
                        tItem(wave), tItem(re), tItem(im), iItem(nFrames), iItem(nBins), iItem(rs.win), iItem(rs.hop),
                    };
                    const std::array<KernelDispatchItem, 9> band = {
                        tItem(re), tItem(im), tItem(&edgesT), tItem(spec), tItem(pwr), iItem(nFrames), iItem(nBins), iItem(kBarkBands), fItem(norm),
                    };
                    if (!dispatchCompiledKernelOnTensors(*ks->dftFwd, brokernel::GridShape(static_cast<uint32_t>(nCells)), dft, false, &err) ||
                        !dispatchCompiledKernelOnTensors(*ks->bandFwd, brokernel::GridShape(static_cast<uint32_t>(nPairs)), band, false, &err)) {
                        return ev::throwError("DiffTape.audioPerceptualLoss: band spectrum failed: " + err);
                    }
                }

                brotensor::Tensor ltasP = brotensor::Tensor::zeros_on(dev, kBarkBands, 1, brotensor::Dtype::FP32);
                brotensor::Tensor ltasT = brotensor::Tensor::zeros_on(dev, kBarkBands, 1, brotensor::Dtype::FP32);
                const std::array<KernelDispatchItem, 4> ltP = {tItem(&specP), tItem(&ltasP), iItem(nFrames), iItem(kBarkBands)};
                const std::array<KernelDispatchItem, 4> ltT = {tItem(&specT), tItem(&ltasT), iItem(nFrames), iItem(kBarkBands)};
                if (!dispatchCompiledKernelOnTensors(*ks->ltasMean, brokernel::GridShape(static_cast<uint32_t>(kBarkBands)), ltP, false, &err) ||
                    !dispatchCompiledKernelOnTensors(*ks->ltasMean, brokernel::GridShape(static_cast<uint32_t>(kBarkBands)), ltT, false, &err)) {
                    return ev::throwError("DiffTape.audioPerceptualLoss: ltasMean failed: " + err);
                }

                brotensor::Tensor dSpecP = brotensor::Tensor::zeros_on(dev, nFrames, kBarkBands, brotensor::Dtype::FP32);
                brotensor::Tensor dSpecT = brotensor::Tensor::zeros_on(dev, nFrames, kBarkBands, brotensor::Dtype::FP32);
                brotensor::Tensor terms = brotensor::Tensor::zeros_on(dev, nPairs, 1, brotensor::Dtype::FP32);
                const std::array<KernelDispatchItem, 11> slItems = {
                    tItem(&specP), tItem(&specT), tItem(&ltasP), tItem(&ltasT),
                    tItem(&dSpecP), tItem(&dSpecT), tItem(&terms),
                    iItem(nFrames), iItem(kBarkBands), fItem(wBark * rs.scale), fItem(wLtas * rs.scale),
                };
                if (!dispatchCompiledKernelOnTensors(*ks->specLossBwd, brokernel::GridShape(static_cast<uint32_t>(nPairs)), slItems, false, &err)) {
                    return ev::throwError("DiffTape.audioPerceptualLoss: specLossBwd failed: " + err);
                }

                const std::array<KernelDispatchItem, 3> sumItems = {tItem(&terms), tItem(&sumBuf), iItem(nPairs)};
                if (!dispatchCompiledKernelOnTensors(*ks->sumF32, brokernel::GridShape(1u), sumItems, false, &err)) {
                    return ev::throwError("DiffTape.audioPerceptualLoss: sum failed: " + err);
                }
                brotensor::sync(dev);
                totalLoss += static_cast<double>(sumBuf.to_host_vector()[0]);

                for (auto [need, dSpec, pwr, re, im, dWave] : {std::tuple{needGradP, &dSpecP, &pwrP, &reP, &imP, &dWaveP}, std::tuple{needGradT, &dSpecT, &pwrT, &reT, &imT, &dWaveT}}) {
                    if (!need) continue;
                    brotensor::Tensor dRe = zeros(nFrames, nBins), dIm = zeros(nFrames, nBins);
                    const std::array<KernelDispatchItem, 11> band = {
                        tItem(dSpec), tItem(pwr), tItem(&edgesT), tItem(re), tItem(im), tItem(&dRe), tItem(&dIm),
                        iItem(nFrames), iItem(nBins), iItem(kBarkBands), fItem(norm),
                    };
                    const std::array<KernelDispatchItem, 8> dft = {
                        tItem(&dRe), tItem(&dIm), tItem(dWave), iItem(nSamples), iItem(nFrames), iItem(nBins), iItem(rs.win), iItem(rs.hop),
                    };
                    if (!dispatchCompiledKernelOnTensors(*ks->bandBwd, brokernel::GridShape(static_cast<uint32_t>(nCells)), band, false, &err) ||
                        !dispatchCompiledKernelOnTensors(*ks->dftBwd, brokernel::GridShape(static_cast<uint32_t>(nSamples)), dft, false, &err)) {
                        return ev::throwError("DiffTape.audioPerceptualLoss: band spectrum gradient failed: " + err);
                    }
                }
            }
        }

        // Temporal log-RMS decay envelope loss
        if (wEnv > 0.0f) {
            const int envWin = 256;
            const int envHop = 128;
            const int nEnvFrames = (nSamples - envWin) / envHop + 1;
            if (nEnvFrames > 0) {
                brotensor::Tensor envP = brotensor::Tensor::zeros_on(dev, nEnvFrames, 1, brotensor::Dtype::FP32);
                brotensor::Tensor envT = brotensor::Tensor::zeros_on(dev, nEnvFrames, 1, brotensor::Dtype::FP32);
                brotensor::Tensor envTerms = brotensor::Tensor::zeros_on(dev, nEnvFrames, 1, brotensor::Dtype::FP32);
                const std::array<KernelDispatchItem, 9> eFwd = {
                    tItem(pred), tItem(target), tItem(&envP), tItem(&envT), tItem(&envTerms),
                    iItem(nEnvFrames), iItem(envWin), iItem(envHop), fItem(wEnv),
                };
                if (!dispatchCompiledKernelOnTensors(*ks->envFwd, brokernel::GridShape(static_cast<uint32_t>(nEnvFrames)), eFwd, false, &err)) {
                    return ev::throwError("DiffTape.audioPerceptualLoss: envFwd failed: " + err);
                }
                const std::array<KernelDispatchItem, 3> sumItems = {tItem(&envTerms), tItem(&sumBuf), iItem(nEnvFrames)};
                if (!dispatchCompiledKernelOnTensors(*ks->sumF32, brokernel::GridShape(1u), sumItems, false, &err)) {
                    return ev::throwError("DiffTape.audioPerceptualLoss: env sum failed: " + err);
                }
                brotensor::sync(dev);
                totalLoss += static_cast<double>(sumBuf.to_host_vector()[0]);

                if (needGradP || needGradT) {
                    const std::array<KernelDispatchItem, 11> eBwd = {
                        tItem(pred), tItem(target), tItem(&envP), tItem(&envT), tItem(&dWaveP), tItem(&dWaveT),
                        iItem(nSamples), iItem(nEnvFrames), iItem(envWin), iItem(envHop), fItem(wEnv),
                    };
                    if (!dispatchCompiledKernelOnTensors(*ks->envBwd, brokernel::GridShape(static_cast<uint32_t>(nSamples)), eBwd, false, &err)) {
                        return ev::throwError("DiffTape.audioPerceptualLoss: envBwd failed: " + err);
                    }
                }
            }
        }

        if (needGradP || needGradT) {
            TapeOp op;
            op.kind = OpKind::AsymmetricGradLoss;
            op.in0 = pSlot;
            op.in1 = tSlot;
            if (needGradP) op.cachedGrad = std::move(dWaveP);
            if (needGradT) {
                op.cachedGrad1 = std::move(dWaveT);
                op.hasCachedGrad1 = true;
            }
            if (st->recording) st->ops.push_back(std::move(op));
        }

        return ev::fromDouble(totalLoss);
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.audioPerceptualLoss: ") + ex.what());
    }
}

} // namespace bro::bronze_host::diff_tape_detail
