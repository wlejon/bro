// Reference-free differentiable image-moment loss (`tape.eyeCriticLoss`: luma, contrast,
// colour, coverage and centroid targets; it does not call into src/eye),
// Reference-free Differentiable `bro.ear` Acoustic Critic (`tape.earCriticLoss`),
// and Closed-Loop Gradient Optimizer (`tape.fitGrad` / `bro.eye.fitGrad`).
#include "bronze_host/host_diff_tape_internal.h"
#include "bronze_host/host_diff_tape_critics_kernels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct EyeCriticKernelSet {
    std::shared_ptr<const brokernel::CompileResult> mod;
    const brokernel::CompiledKernel* statsPass = nullptr;
    const brokernel::CompiledKernel* varTvPass = nullptr;
    const brokernel::CompiledKernel* gradPass = nullptr;
};

const EyeCriticKernelSet* getEyeCriticKernels(std::string* err) {
    static std::mutex s_mu;
    static EyeCriticKernelSet s_ks;
    static bool s_ready = false;
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_ready) return &s_ks;

    brokernel::Compiler compiler;
    brokernel::CompileOptions copts;
    copts.compile_cpu = true;
    copts.compile_all_functions = true;
    auto m = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kEyeCriticBkSrc, "diff_tape_eye_critic.bk", copts));
    if (!m->ok) {
        if (err) *err = "eye_critic compile failed: " + m->diagnostics.format_all();
        return nullptr;
    }
    s_ks.statsPass = m->find_kernel("eye_stats_pass");
    s_ks.varTvPass = m->find_kernel("eye_var_tv_pass");
    s_ks.gradPass = m->find_kernel("eye_grad_pass");
    if (!s_ks.statsPass || !s_ks.varTvPass || !s_ks.gradPass) {
        if (err) *err = "missing compiled eye_critic kernel";
        return nullptr;
    }
    s_ks.mod = std::move(m);
    s_ready = true;
    return &s_ks;
}

// ---- 1. Differentiable bro.eye Lookdev / Composition / Silhouette Critic ----
struct EyeCriticOpts {
    int width = 16;
    int height = 16;
    bool hasLuma = false;     float targetLuma = 0.5f;     float wLuma = 1.0f;
    bool hasContrast = false; float targetContrast = 0.2f; float wContrast = 1.0f;
    bool hasCentroid = false; float cx = 0.5f, cy = 0.5f;  float wCentroid = 1.0f;
    bool hasCoverage = false; float targetCov = 0.35f;     float wCoverage = 1.0f;
    bool hasColor = false;    float cr = 0.5f, cg = 0.5f, cb = 0.5f; float wColor = 1.0f;
    float wTv = 0.0f;
};

bool evalEyeCriticGpu(brotensor::Tensor* img, const EyeCriticOpts& o,
                      float& lossOut, brotensor::Tensor* dImgOut, std::string* err) {
    const EyeCriticKernelSet* ks = getEyeCriticKernels(err);
    if (!ks) return false;
    const int W = o.width, H = o.height, N = W * H, cols = img->cols;
    const float invN = 1.0f / static_cast<float>(std::max(N, 1));
    const brotensor::Device dev = img->device;
    const brokernel::GridShape grid(static_cast<uint32_t>(N));

    auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
    auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    auto fItem = [](float v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };

    brotensor::Tensor stats = brotensor::Tensor::zeros_on(dev, 9, 1, brotensor::Dtype::FP32);
    const std::array<KernelDispatchItem, 5> p1 = { tItem(img), tItem(&stats), iItem(W), iItem(H), iItem(cols) };
    if (!dispatchCompiledKernelOnTensors(*ks->statsPass, grid, p1, false, err)) return false;

    float sHost[9] = {};
    stats.copy_to_host_raw(sHost, sizeof(sHost));
    const float meanL = sHost[0] * invN;
    const float totalM = sHost[1] + 1e-6f;
    const float comX = sHost[2] / totalM;
    const float comY = sHost[3] / totalM;
    const float meanCov = sHost[1] * invN;
    const float meanR = sHost[4] * invN;
    const float meanG = sHost[5] * invN;
    const float meanB = sHost[6] * invN;

    const std::array<KernelDispatchItem, 7> p2 = {
        tItem(img), tItem(&stats), iItem(W), iItem(H), iItem(cols), fItem(meanL), fItem(o.wTv),
    };
    if (!dispatchCompiledKernelOnTensors(*ks->varTvPass, grid, p2, false, err)) return false;
    stats.copy_to_host_raw(sHost, sizeof(sHost));
    const float stdL = std::sqrt(sHost[7] * invN + 1e-8f);
    const float sumTv = sHost[8];

    float loss = 0.0f;
    float gLumaConst = 0.0f, gContrastCoeff = 0.0f;
    float gCx = 0.0f, gCy = 0.0f, gCovConst = 0.0f;
    float gColR = 0.0f, gColG = 0.0f, gColB = 0.0f;
    float tvScale = (o.wTv > 0.0f && W > 1 && H > 1) ? (o.wTv * invN) : 0.0f;

    if (o.hasLuma) {
        const float e = meanL - o.targetLuma;
        loss += o.wLuma * e * e;
        gLumaConst = 2.0f * o.wLuma * e * invN;
    }
    if (o.hasContrast) {
        const float e = stdL - o.targetContrast;
        loss += o.wContrast * e * e;
        gContrastCoeff = (2.0f * o.wContrast * e * invN) / stdL;
    }
    if (o.hasCentroid) {
        const float ex = comX - o.cx, ey = comY - o.cy;
        loss += o.wCentroid * (ex * ex + ey * ey);
        gCx = 2.0f * o.wCentroid * ex / totalM;
        gCy = 2.0f * o.wCentroid * ey / totalM;
    }
    if (o.hasCoverage) {
        const float e = meanCov - o.targetCov;
        loss += o.wCoverage * e * e;
        gCovConst = 2.0f * o.wCoverage * e * invN;
    }
    if (o.hasColor) {
        const float er = meanR - o.cr, eg = meanG - o.cg, eb = meanB - o.cb;
        loss += o.wColor * (er * er + eg * eg + eb * eb);
        gColR = 2.0f * o.wColor * er * invN;
        gColG = 2.0f * o.wColor * eg * invN;
        gColB = 2.0f * o.wColor * eb * invN;
    }
    if (tvScale > 0.0f) loss += tvScale * sumTv;

    lossOut = loss;
    if (dImgOut) {
        *dImgOut = brotensor::Tensor::zeros_on(dev, img->rows, img->cols, brotensor::Dtype::FP32);
        const std::array<KernelDispatchItem, 17> p3 = {
            tItem(img), tItem(dImgOut), iItem(W), iItem(H), iItem(cols),
            fItem(meanL), fItem(comX), fItem(comY),
            fItem(gLumaConst), fItem(gContrastCoeff),
            fItem(gCx), fItem(gCy), fItem(gCovConst),
            fItem(gColR), fItem(gColG), fItem(gColB), fItem(tvScale),
        };
        if (!dispatchCompiledKernelOnTensors(*ks->gradPass, grid, p3, false, err)) return false;
    }
    return true;
}

Value js_tapeEyeCriticLoss(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.eyeCriticLoss");
    if (args.size() < 2 || !ev::isObject(args[1])) {
        return ev::throwTypeError("DiffTape.eyeCriticLoss: expects (imgTensor, opts)");
    }
    brotensor::Tensor* img = requireTapeTensor(args[0], "DiffTape.eyeCriticLoss");
    if (img->cols < 3) return ev::throwRangeError("DiffTape.eyeCriticLoss: img must have >= 3 channels (RGB/RGBA)");

    EyeCriticOpts o;
    const ev::Options oP(args[1], "DiffTape.eyeCriticLoss",
                         {"width", "height", "targetLuminance", "targetContrast", "targetCoverage", "targetCentroid",
                          "targetColor", "luminanceWeight", "contrastWeight", "centroidWeight", "coverageWeight",
                          "colorWeight", "tvWeight"});
    o.width = std::max(1, readOptInt(oP, "width", 16));
    o.height = std::max(1, readOptInt(oP, "height", 16));
    if (img->rows != o.width * o.height) {
        return ev::throwRangeError("DiffTape.eyeCriticLoss: img.rows must equal width * height");
    }
    auto readOptF = [&](const char* k, float& dst, bool& flag) {
        Value v = oP.get(k);
        if (ev::isNumber(v)) { dst = static_cast<float>(ev::toDouble(v)); flag = true; }
    };
    auto readW = [&](const char* k, float def) -> float {
        Value v = oP.get(k);
        return ev::isNumber(v) ? static_cast<float>(ev::toDouble(v)) : def;
    };
    readOptF("targetLuminance", o.targetLuma, o.hasLuma);
    readOptF("targetContrast", o.targetContrast, o.hasContrast);
    readOptF("targetCoverage", o.targetCov, o.hasCoverage);
    o.wLuma = readW("luminanceWeight", 1.0f);
    o.wContrast = readW("contrastWeight", 1.0f);
    o.wCentroid = readW("centroidWeight", 1.0f);
    o.wCoverage = readW("coverageWeight", 1.0f);
    o.wColor = readW("colorWeight", 1.0f);
    o.wTv = readW("tvWeight", 0.0f);
    Value tc = oP.get("targetCentroid");
    if (ev::isObject(tc)) {
        ev::Persistent a(tc);
        o.cx = static_cast<float>(ev::toDouble(ev::getElement(a.get(), 0)));
        o.cy = static_cast<float>(ev::toDouble(ev::getElement(a.get(), 1)));
        o.hasCentroid = true;
    }
    Value col = oP.get("targetColor");
    if (ev::isObject(col)) {
        ev::Persistent a(col);
        o.cr = static_cast<float>(ev::toDouble(ev::getElement(a.get(), 0)));
        o.cg = static_cast<float>(ev::toDouble(ev::getElement(a.get(), 1)));
        o.cb = static_cast<float>(ev::toDouble(ev::getElement(a.get(), 2)));
        o.hasColor = true;
    }

    try {
        const int slot = st->ensureSlot(args[0], img);
        const bool needGrad = st->recording && st->slots[slot].requiresGrad;
        float loss = 0.0f;
        brotensor::Tensor dImg;
        std::string gerr;
        if (!evalEyeCriticGpu(img, o, loss, needGrad ? &dImg : nullptr, &gerr)) {
            return ev::throwError("DiffTape.eyeCriticLoss: " + gerr);
        }
        if (needGrad) {
            TapeOp op;
            op.kind = OpKind::CachedGradLoss;
            op.in0 = slot;
            op.cachedGrad = std::move(dImg);
            st->ops.push_back(std::move(op));
        }
        return ev::fromDouble(static_cast<double>(loss));
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.eyeCriticLoss: ") + ex.what());
    }
}

// ---- 2. Differentiable bro.ear Acoustic / Spectral / Envelope Critic --------
struct EarCriticOpts {
    float sampleRate = 16000.0f;
    int maxBins = 128;
    bool hasRms = false;      float targetRms = 0.2f;       float wRms = 1.0f;
    bool hasCentroid = false; float targetCentroidHz = 800; float wCentroid = 1.0f;
    bool hasDecay = false;    float targetDecay = 0.35f;    float wDecay = 1.0f;
    bool hasFlatness = false; float targetFlatness = 0.1f;  float wFlatness = 1.0f;
};

float evalEarCritic(const std::vector<float>& w, const EarCriticOpts& o, std::vector<float>& dw) {
    const int N = static_cast<int>(w.size());
    dw.assign(w.size(), 0.0f);
    if (N < 4) return 0.0f;
    const float invN = 1.0f / static_cast<float>(N);
    float loss = 0.0f;

    // 1. Target RMS loudness
    if (o.hasRms) {
        double sq = 0.0;
        for (float x : w) sq += static_cast<double>(x) * x;
        float rms = std::sqrt(static_cast<float>(sq * invN) + 1e-8f);
        float err = rms - o.targetRms;
        loss += o.wRms * err * err;
        float c = (2.0f * o.wRms * err * invN) / rms;
        for (int i = 0; i < N; ++i) dw[i] += c * w[i];
    }

    // 2. Target attack/decay envelope ratio (second-half RMS / first-half RMS)
    if (o.hasDecay) {
        int half = N / 2;
        double e1 = 1e-8, e2 = 1e-8;
        for (int i = 0; i < half; ++i) e1 += static_cast<double>(w[i]) * w[i];
        for (int i = half; i < N; ++i) e2 += static_cast<double>(w[i]) * w[i];
        float r1 = std::sqrt(static_cast<float>(e1 / half));
        float r2 = std::sqrt(static_cast<float>(e2 / (N - half)));
        float ratio = r2 / (r1 + 1e-5f);
        float err = ratio - o.targetDecay;
        loss += o.wDecay * err * err;
        float dRatio = 2.0f * o.wDecay * err;
        float c2 = (dRatio / (r1 + 1e-5f)) / (static_cast<float>(N - half) * r2);
        float c1 = (-dRatio * ratio / (r1 + 1e-5f)) / (static_cast<float>(half) * r1);
        for (int i = 0; i < half; ++i) dw[i] += c1 * w[i];
        for (int i = half; i < N; ++i) dw[i] += c2 * w[i];
    }

    // 3. Differentiable DFT spectral centroid (Hz) & spectral flatness
    if (o.hasCentroid || o.hasFlatness) {
        constexpr float kTwoPi = 6.28318530718f;
        const int K = std::min(N / 2, std::max(8, o.maxBins));
        const float binHz = o.sampleRate / static_cast<float>(N);
        std::vector<float> re(K, 0.0f), im(K, 0.0f), mag(K, 0.0f), dMag(K, 0.0f);
        double magSum = 1e-6, freqMagSum = 0.0, logMagSum = 0.0;
        for (int k = 1; k < K; ++k) {
            float angStep = -kTwoPi * static_cast<float>(k) / static_cast<float>(N);
            float rAcc = 0.0f, iAcc = 0.0f;
            for (int n = 0; n < N; ++n) {
                float a = angStep * static_cast<float>(n);
                rAcc += w[n] * std::cos(a);
                iAcc += w[n] * std::sin(a);
            }
            re[k] = rAcc; im[k] = iAcc;
            float m = std::sqrt(rAcc * rAcc + iAcc * iAcc + 1e-6f);
            mag[k] = m;
            magSum += m;
            freqMagSum += static_cast<double>(k * binHz) * m;
            logMagSum += std::log(m + 1e-6f);
        }
        if (o.hasCentroid) {
            float centroid = static_cast<float>(freqMagSum / magSum);
            float scale = 1.0f / std::max(o.targetCentroidHz, 100.0f);
            float err = (centroid - o.targetCentroidHz) * scale;
            loss += o.wCentroid * err * err;
            float dCent = 2.0f * o.wCentroid * err * scale;
            for (int k = 1; k < K; ++k) {
                dMag[k] += dCent * (static_cast<float>(k) * binHz - centroid) / static_cast<float>(magSum);
            }
        }
        if (o.hasFlatness) {
            const float nBins = static_cast<float>(K - 1);
            float geo = std::exp(static_cast<float>(logMagSum) / nBins);
            float arith = static_cast<float>(magSum) / nBins;
            float flat = geo / (arith + 1e-6f);
            float err = flat - o.targetFlatness;
            loss += o.wFlatness * err * err;
            float dFlat = 2.0f * o.wFlatness * err;
            for (int k = 1; k < K; ++k) {
                float dGeo = (geo / nBins) / (mag[k] + 1e-6f);
                float dArith = 1.0f / nBins;
                dMag[k] += dFlat * (dGeo * (arith + 1e-6f) - geo * dArith) / ((arith + 1e-6f) * (arith + 1e-6f));
            }
        }
        for (int k = 1; k < K; ++k) {
            if (std::abs(dMag[k]) < 1e-12f) continue;
            float dRe = dMag[k] * (re[k] / mag[k]);
            float dIm = dMag[k] * (im[k] / mag[k]);
            float angStep = -kTwoPi * static_cast<float>(k) / static_cast<float>(N);
            for (int n = 0; n < N; ++n) {
                float a = angStep * static_cast<float>(n);
                dw[n] += dRe * std::cos(a) + dIm * std::sin(a);
            }
        }
    }
    return loss;
}

Value js_tapeEarCriticLoss(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.earCriticLoss");
    if (args.size() < 2 || !ev::isObject(args[1])) {
        return ev::throwTypeError("DiffTape.earCriticLoss: expects (waveTensor, opts)");
    }
    brotensor::Tensor* wave = requireTapeTensor(args[0], "DiffTape.earCriticLoss");

    EarCriticOpts o;
    const ev::Options oP(args[1], "DiffTape.earCriticLoss",
                         {"maxBins", "sampleRate", "targetRms", "targetCentroidHz", "targetDecay", "targetFlatness",
                          "rmsWeight", "centroidWeight", "decayWeight", "flatnessWeight"});
    o.maxBins = std::max(8, readOptInt(oP, "maxBins", 128));
    auto readOptF = [&](const char* k, float& dst, bool& flag) {
        Value v = oP.get(k);
        if (ev::isNumber(v)) { dst = static_cast<float>(ev::toDouble(v)); flag = true; }
    };
    auto readW = [&](const char* k, float def) -> float {
        Value v = oP.get(k);
        return ev::isNumber(v) ? static_cast<float>(ev::toDouble(v)) : def;
    };
    o.sampleRate = readW("sampleRate", 16000.0f);
    readOptF("targetRms", o.targetRms, o.hasRms);
    readOptF("targetCentroidHz", o.targetCentroidHz, o.hasCentroid);
    readOptF("targetDecay", o.targetDecay, o.hasDecay);
    readOptF("targetFlatness", o.targetFlatness, o.hasFlatness);
    o.wRms = readW("rmsWeight", 1.0f);
    o.wCentroid = readW("centroidWeight", 1.0f);
    o.wDecay = readW("decayWeight", 1.0f);
    o.wFlatness = readW("flatnessWeight", 1.0f);

    try {
        const int slot = st->ensureSlot(args[0], wave);
        std::vector<float> dw;
        const float loss = evalEarCritic(wave->to_host_vector(), o, dw);
        if (st->recording && st->slots[slot].requiresGrad) {
            TapeOp op;
            op.kind = OpKind::CachedGradLoss;
            op.in0 = slot;
            op.cachedGrad = brotensor::Tensor::from_host_on(wave->device, dw.data(), wave->rows, wave->cols);
            st->ops.push_back(std::move(op));
        }
        return ev::fromDouble(static_cast<double>(loss));
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.earCriticLoss: ") + ex.what());
    }
}

// ---- 3. Closed-Loop Gradient Optimizer (`tape.fitGrad` / `bro.eye.fitGrad`) -
Value runFitGrad(Value tapeVal, Value stepFnVal, Value optsVal) {
    if (!ev::isFunction(stepFnVal)) {
        return ev::throwTypeError("fitGrad: expects (buildLossFn, opts?)");
    }
    ev::Persistent tapeP(tapeVal);
    ev::Persistent fnP(stepFnVal);
    int steps = 30;
    double lr = 0.05, minLr = 1e-4, clipNorm = 0.0, targetLoss = -1.0;
    const char* stepName = "adamStep";
    if (ev::isObject(optsVal)) {
        const ev::Options oP(optsVal, "fitGrad", {"steps", "lr", "minLr", "clipGradNorm", "optimizer", "targetLoss"});
        const std::string optimizer = oP.string("optimizer", "adam");
        if (optimizer == "sgd") stepName = "sgdStep";
        else if (optimizer != "adam") return ev::throwTypeError("fitGrad: optimizer is 'adam' or 'sgd', not '" + optimizer + "'");
        steps = std::max(1, readOptInt(oP, "steps", 30));
        auto rd = [&](const char* k, double def) {
            Value v = oP.get(k);
            return ev::isNumber(v) ? ev::toDouble(v) : def;
        };
        lr = std::max(1e-7, rd("lr", 0.05));
        minLr = std::max(0.0, rd("minLr", lr * 0.05));
        clipNorm = std::max(0.0, rd("clipGradNorm", 0.0));
        targetLoss = rd("targetLoss", -1.0);
    }

    ev::Persistent beginFn(ev::getProperty(tapeP.get(), "begin"));
    ev::Persistent bwdFn(ev::getProperty(tapeP.get(), "backward"));
    ev::Persistent clipFn(ev::getProperty(tapeP.get(), "clipGradNorm"));
    ev::Persistent optStepFn(ev::getProperty(tapeP.get(), stepName));

    std::vector<double> history;
    history.reserve(steps);
    double initLoss = 0.0, finalLoss = 0.0, bestLoss = 1e30;
    bool converged = false;

    // A throw from the step function or a tape method propagates to fitGrad's caller.
    for (int s = 0; s < steps; ++s) {
        if (ev::CallResult r = ev::call(beginFn.get(), tapeP.get(), {}); r.thrown) return ev::throwValue(r.value);
        Value fnArgs[1] = {tapeP.get()};
        ev::CallResult lrRes = ev::call(fnP.get(), ev::undefined(), fnArgs);
        if (lrRes.thrown) return ev::throwValue(lrRes.value);
        const double loss = ev::toDouble(lrRes.value);
        if (s == 0) initLoss = loss;
        finalLoss = loss;
        if (loss < bestLoss) bestLoss = loss;
        history.push_back(loss);
        if (targetLoss >= 0.0 && loss <= targetLoss) {
            converged = true;
            break;
        }
        if (ev::CallResult r = ev::call(bwdFn.get(), tapeP.get(), {}); r.thrown) return ev::throwValue(r.value);
        if (clipNorm > 0.0 && ev::isFunction(clipFn.get())) {
            Value cArg[1] = {ev::fromDouble(clipNorm)};
            if (ev::CallResult r = ev::call(clipFn.get(), tapeP.get(), cArg); r.thrown) return ev::throwValue(r.value);
        }
        const double frac = (steps > 1) ? (static_cast<double>(s) / static_cast<double>(steps - 1)) : 1.0;
        const double curLr = minLr + 0.5 * (lr - minLr) * (1.0 + std::cos(3.14159265359 * frac));
        ev::ObjectBuilder aOpts;
        aOpts.set("lr", ev::fromDouble(curLr));
        ev::Persistent aOptsP(aOpts.get());
        Value aArg[1] = {aOptsP.get()};
        if (ev::CallResult r = ev::call(optStepFn.get(),tapeP.get(), aArg); r.thrown) return ev::throwValue(r.value);
    }

    ev::Persistent histArr(ev::makeArray(static_cast<uint32_t>(history.size())));
    for (size_t i = 0; i < history.size(); ++i) {
        histArr.set(ev::setElement(histArr.get(), static_cast<uint32_t>(i), ev::fromDouble(history[i])));
    }
    ev::ObjectBuilder out;
    out.set("initialLoss", ev::fromDouble(initLoss));
    out.set("finalLoss", ev::fromDouble(finalLoss));
    out.set("bestLoss", ev::fromDouble(bestLoss));
    out.set("steps", ev::fromDouble(static_cast<double>(history.size())));
    out.set("converged", ev::fromBool(converged || finalLoss < initLoss * 0.5));
    out.set("history", histArr.get());
    return out.get();
}

Value js_tapeFitGrad(Value self, std::span<const Value> args) {
    tapeOf(self, "DiffTape.fitGrad");
    if (args.empty()) return ev::throwTypeError("DiffTape.fitGrad: expects (buildLossFn, opts?)");
    return runFitGrad(self, args[0], args.size() >= 2 ? args[1] : ev::undefined());
}

}  // namespace

Value js_eyeFitGradBridge(Value, std::span<const Value> args) {
    if (args.size() < 2) return ev::throwTypeError("bro.eye.fitGrad: expects (tape, buildLossFn, opts?)");
    return runFitGrad(args[0], args[1], args.size() >= 3 ? args[2] : ev::undefined());
}

void registerDiffTapeCriticMethods(ev::ObjectBuilder& b) {
    b.def("eyeCriticLoss", 2, js_tapeEyeCriticLoss);
    b.def("earCriticLoss", 2, js_tapeEarCriticLoss);
    b.def("fitGrad", 1, js_tapeFitGrad);
}

}  // namespace bro::bronze_host::diff_tape_detail
