// Reference-free Differentiable `bro.eye` Visual Critic (`tape.eyeCriticLoss`),
// Reference-free Differentiable `bro.ear` Acoustic Critic (`tape.earCriticLoss`),
// and Closed-Loop Gradient Optimizer (`tape.fitGrad` / `bro.eye.fitGrad`).
#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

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

float evalEyeCritic(const std::vector<float>& img, int cols, const EyeCriticOpts& o,
                    std::vector<float>& dImg) {
    const int W = o.width, H = o.height, N = W * H;
    const float invN = 1.0f / static_cast<float>(std::max(N, 1));
    dImg.assign(img.size(), 0.0f);

    std::vector<float> luma(N), mass(N);
    double sumL = 0.0, sumM = 0.0, sumMx = 0.0, sumMy = 0.0;
    double sumR = 0.0, sumG = 0.0, sumB = 0.0;

    for (int y = 0; y < H; ++y) {
        float ny = (static_cast<float>(y) + 0.5f) / static_cast<float>(H);
        for (int x = 0; x < W; ++x) {
            float nx = (static_cast<float>(x) + 0.5f) / static_cast<float>(W);
            int i = y * W + x;
            float r = img[i * cols + 0];
            float g = img[i * cols + 1];
            float b = img[i * cols + 2];
            float L = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            luma[i] = L;
            float m = (cols >= 4) ? img[i * cols + 3] : L;
            mass[i] = m;
            sumL += L;
            sumM += m;
            sumMx += m * nx;
            sumMy += m * ny;
            sumR += r; sumG += g; sumB += b;
        }
    }

    float meanL = static_cast<float>(sumL * invN);
    double varAcc = 0.0;
    for (int i = 0; i < N; ++i) {
        float dl = luma[i] - meanL;
        varAcc += static_cast<double>(dl * dl);
    }
    float stdL = std::sqrt(static_cast<float>(varAcc * invN) + 1e-8f);
    float totalM = static_cast<float>(sumM) + 1e-6f;
    float comX = static_cast<float>(sumMx) / totalM;
    float comY = static_cast<float>(sumMy) / totalM;
    float meanCov = static_cast<float>(sumM * invN);
    float meanR = static_cast<float>(sumR * invN);
    float meanG = static_cast<float>(sumG * invN);
    float meanB = static_cast<float>(sumB * invN);

    float loss = 0.0f;
    std::vector<float> dLuma(N, 0.0f), dMass(N, 0.0f);

    if (o.hasLuma) {
        float err = meanL - o.targetLuma;
        loss += o.wLuma * err * err;
        float g = 2.0f * o.wLuma * err * invN;
        for (int i = 0; i < N; ++i) dLuma[i] += g;
    }
    if (o.hasContrast) {
        float err = stdL - o.targetContrast;
        loss += o.wContrast * err * err;
        float coeff = (2.0f * o.wContrast * err * invN) / stdL;
        for (int i = 0; i < N; ++i) dLuma[i] += coeff * (luma[i] - meanL);
    }
    if (o.hasCentroid) {
        float ex = comX - o.cx, ey = comY - o.cy;
        loss += o.wCentroid * (ex * ex + ey * ey);
        float gx = 2.0f * o.wCentroid * ex / totalM;
        float gy = 2.0f * o.wCentroid * ey / totalM;
        for (int y = 0; y < H; ++y) {
            float ny = (static_cast<float>(y) + 0.5f) / static_cast<float>(H);
            for (int x = 0; x < W; ++x) {
                float nx = (static_cast<float>(x) + 0.5f) / static_cast<float>(W);
                int i = y * W + x;
                dMass[i] += gx * (nx - comX) + gy * (ny - comY);
            }
        }
    }
    if (o.hasCoverage) {
        float err = meanCov - o.targetCov;
        loss += o.wCoverage * err * err;
        float g = 2.0f * o.wCoverage * err * invN;
        for (int i = 0; i < N; ++i) dMass[i] += g;
    }
    if (o.hasColor) {
        float er = meanR - o.cr, eg = meanG - o.cg, eb = meanB - o.cb;
        loss += o.wColor * (er * er + eg * eg + eb * eb);
        float gr = 2.0f * o.wColor * er * invN;
        float gg = 2.0f * o.wColor * eg * invN;
        float gb = 2.0f * o.wColor * eb * invN;
        for (int i = 0; i < N; ++i) {
            dImg[i * cols + 0] += gr;
            dImg[i * cols + 1] += gg;
            dImg[i * cols + 2] += gb;
        }
    }
    if (o.wTv > 0.0f && W > 1 && H > 1) {
        const float tvScale = o.wTv * invN;
        for (int y = 0; y < H - 1; ++y) {
            for (int x = 0; x < W - 1; ++x) {
                int i = y * W + x, ix = i + 1, iy = i + W;
                float dx = luma[ix] - luma[i];
                float dy = luma[iy] - luma[i];
                float mag = std::sqrt(dx * dx + dy * dy + 1e-6f);
                loss += tvScale * mag;
                float c = tvScale / mag;
                dLuma[ix] += c * dx;
                dLuma[iy] += c * dy;
                dLuma[i] -= c * (dx + dy);
            }
        }
    }

    for (int i = 0; i < N; ++i) {
        float dl = dLuma[i] + ((cols < 4) ? dMass[i] : 0.0f);
        dImg[i * cols + 0] += 0.2126f * dl;
        dImg[i * cols + 1] += 0.7152f * dl;
        dImg[i * cols + 2] += 0.0722f * dl;
        if (cols >= 4) dImg[i * cols + 3] += dMass[i];
    }
    return loss;
}

Value js_tapeEyeCriticLoss(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.eyeCriticLoss");
    if (args.size() < 2 || !ev::isObject(args[1])) {
        return ev::throwTypeError("DiffTape.eyeCriticLoss: expects (imgTensor, opts)");
    }
    brotensor::Tensor* img = requireTapeTensor(args[0], "DiffTape.eyeCriticLoss");
    if (img->cols < 3) return ev::throwRangeError("DiffTape.eyeCriticLoss: img must have >= 3 channels (RGB/RGBA)");

    EyeCriticOpts o;
    ev::Persistent oP(args[1]);
    o.width = std::max(1, readOptInt(oP.get(), "width", 16));
    o.height = std::max(1, readOptInt(oP.get(), "height", 16));
    if (img->rows != o.width * o.height) {
        return ev::throwRangeError("DiffTape.eyeCriticLoss: img.rows must equal width * height");
    }
    auto readOptF = [&](const char* k, float& dst, bool& flag) {
        Value v = ev::getProperty(oP.get(), k);
        if (ev::isNumber(v)) { dst = static_cast<float>(ev::toDouble(v)); flag = true; }
    };
    auto readW = [&](const char* k, float def) -> float {
        Value v = ev::getProperty(oP.get(), k);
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
    Value tc = ev::getProperty(oP.get(), "targetCentroid");
    if (ev::isObject(tc)) {
        ev::Persistent a(tc);
        o.cx = static_cast<float>(ev::toDouble(ev::getElement(a.get(), 0)));
        o.cy = static_cast<float>(ev::toDouble(ev::getElement(a.get(), 1)));
        o.hasCentroid = true;
    }
    Value col = ev::getProperty(oP.get(), "targetColor");
    if (ev::isObject(col)) {
        ev::Persistent a(col);
        o.cr = static_cast<float>(ev::toDouble(ev::getElement(a.get(), 0)));
        o.cg = static_cast<float>(ev::toDouble(ev::getElement(a.get(), 1)));
        o.cb = static_cast<float>(ev::toDouble(ev::getElement(a.get(), 2)));
        o.hasColor = true;
    }

    try {
        const int slot = st->ensureSlot(args[0], img);
        std::vector<float> dImgH;
        const float loss = evalEyeCritic(img->to_host_vector(), img->cols, o, dImgH);
        if (st->recording && st->slots[slot].requiresGrad) {
            TapeOp op;
            op.kind = OpKind::CachedGradLoss;
            op.in0 = slot;
            op.cachedGrad = brotensor::Tensor::from_host_on(img->device, dImgH.data(), img->rows, img->cols);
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
    ev::Persistent oP(args[1]);
    o.maxBins = std::max(8, readOptInt(oP.get(), "maxBins", 128));
    auto readOptF = [&](const char* k, float& dst, bool& flag) {
        Value v = ev::getProperty(oP.get(), k);
        if (ev::isNumber(v)) { dst = static_cast<float>(ev::toDouble(v)); flag = true; }
    };
    auto readW = [&](const char* k, float def) -> float {
        Value v = ev::getProperty(oP.get(), k);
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
    if (ev::isObject(optsVal)) {
        ev::Persistent oP(optsVal);
        steps = std::max(1, readOptInt(oP.get(), "steps", 30));
        auto rd = [&](const char* k, double def) {
            Value v = ev::getProperty(oP.get(), k);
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
    ev::Persistent adamFn(ev::getProperty(tapeP.get(), "adamStep"));

    std::vector<double> history;
    history.reserve(steps);
    double initLoss = 0.0, finalLoss = 0.0, bestLoss = 1e30;
    bool converged = false;

    for (int s = 0; s < steps; ++s) {
        if (ev::call(beginFn.get(), tapeP.get(), {}).thrown) return ev::undefined();
        Value fnArgs[1] = {tapeP.get()};
        ev::CallResult lrRes = ev::call(fnP.get(), ev::undefined(), fnArgs);
        if (lrRes.thrown) return ev::undefined();
        const double loss = ev::toDouble(lrRes.value);
        if (s == 0) initLoss = loss;
        finalLoss = loss;
        if (loss < bestLoss) bestLoss = loss;
        history.push_back(loss);
        if (targetLoss >= 0.0 && loss <= targetLoss) {
            converged = true;
            break;
        }
        if (ev::call(bwdFn.get(), tapeP.get(), {}).thrown) return ev::undefined();
        if (clipNorm > 0.0 && ev::isFunction(clipFn.get())) {
            Value cArg[1] = {ev::fromDouble(clipNorm)};
            if (ev::call(clipFn.get(), tapeP.get(), cArg).thrown) return ev::undefined();
        }
        const double frac = (steps > 1) ? (static_cast<double>(s) / static_cast<double>(steps - 1)) : 1.0;
        const double curLr = minLr + 0.5 * (lr - minLr) * (1.0 + std::cos(3.14159265359 * frac));
        ev::ObjectBuilder aOpts;
        aOpts.set("lr", ev::fromDouble(curLr));
        ev::Persistent aOptsP(aOpts.get());
        Value aArg[1] = {aOptsP.get()};
        if (ev::call(adamFn.get(), tapeP.get(), aArg).thrown) return ev::undefined();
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
