// bro.prob: Probabilistic Programming (HMC, slice-sampling NUTS, SVGD, Diagonal &
// Full-Rank Cholesky ADVI), Differentiable Optimal Control (JIT Box-iLQR / MPC),
// and Online Differentiable Runtime Auto-Tuning.
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/native_prob_internal.h"

#include "embed/embed.h"
#include "embed/embed_object_builder.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <random>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

using namespace prob_detail;

double kineticEnergy(const std::vector<double>& p, const std::vector<double>& invMass) {
    double k = 0.0;
    for (size_t i = 0; i < p.size(); ++i) k += 0.5 * invMass[i] * p[i] * p[i];
    return k;
}

bool noUTurn(const std::vector<double>& qMinus, const std::vector<double>& qPlus,
             const std::vector<double>& pMinus, const std::vector<double>& pPlus,
             const std::vector<double>& invMass) {
    double dotMinus = 0.0, dotPlus = 0.0;
    for (size_t i = 0; i < qMinus.size(); ++i) {
        double dq = qPlus[i] - qMinus[i];
        dotMinus += dq * (invMass[i] * pMinus[i]);
        dotPlus += dq * (invMass[i] * pPlus[i]);
    }
    return dotMinus >= 0.0 && dotPlus >= 0.0;
}

// ---- 1. Hamiltonian Monte Carlo (`bro.prob.hmc`) ---------------------------
Value js_probHmc(Value, std::span<const Value> args) {
    if (args.size() < 2 || !ev::isFunction(args[0])) {
        return ev::throwTypeError("bro.prob.hmc: expects (logProbFn, q0, opts?)");
    }
    ProbLogProbEval evaluator(args[0]);
    std::vector<double> q;
    if (!readDoubleVec(args[1], q) || q.empty()) {
        return ev::throwTypeError("bro.prob.hmc: q0 must be a non-empty Array or TypedArray");
    }
    int numSamples = 200, warmup = 100, numLeapfrog = 8;
    double stepSize = 0.1;
    uint32_t seed = 42;
    if (args.size() >= 3 && ev::isObject(args[2])) {
        ev::Persistent oP(args[2]);
        auto ri = [&](const char* k, int def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? static_cast<int>(ev::toDouble(v)) : def; };
        auto rd = [&](const char* k, double def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? ev::toDouble(v) : def; };
        numSamples = std::max(1, ri("numSamples", 200));
        warmup = std::max(0, ri("warmup", 100));
        numLeapfrog = std::max(1, ri("numLeapfrog", 8));
        stepSize = std::max(1e-5, rd("stepSize", 0.1));
        seed = static_cast<uint32_t>(ri("seed", 42));
    }

    const size_t D = q.size();
    std::mt19937_64 rng(seed);
    std::normal_distribution<double> normDist(0.0, 1.0);
    std::uniform_real_distribution<double> uniDist(0.0, 1.0);

    double curLp = 0.0;
    std::vector<double> curG(D);
    if (!evaluator.eval(q, curLp, curG)) {
        return ev::throwError("bro.prob.hmc: logProbFn must be a pure numeric function or return { value, grad }");
    }

    std::vector<std::vector<double>> samples;
    samples.reserve(numSamples);
    int accepted = 0;
    const int totalIters = warmup + numSamples;

    for (int it = 0; it < totalIters; ++it) {
        std::vector<double> p(D), qProp = q, gProp = curG;
        double kin0 = 0.0;
        for (size_t i = 0; i < D; ++i) {
            p[i] = normDist(rng);
            kin0 += 0.5 * p[i] * p[i];
        }

        double lpProp = curLp;
        bool valid = true;
        for (size_t i = 0; i < D; ++i) p[i] += 0.5 * stepSize * gProp[i];
        for (int lf = 0; lf < numLeapfrog; ++lf) {
            for (size_t i = 0; i < D; ++i) qProp[i] += stepSize * p[i];
            if (!evaluator.eval(qProp, lpProp, gProp)) return ev::undefined();
            if (!std::isfinite(lpProp)) { valid = false; break; }
            double pScale = (lf + 1 < numLeapfrog) ? stepSize : (0.5 * stepSize);
            for (size_t i = 0; i < D; ++i) {
                if (!std::isfinite(gProp[i])) { valid = false; break; }
                p[i] += pScale * gProp[i];
            }
            if (!valid) break;
        }

        double acceptProb = 0.0;
        if (valid) {
            double kin1 = 0.0;
            for (size_t i = 0; i < D; ++i) kin1 += 0.5 * p[i] * p[i];
            double logAlpha = (lpProp - kin1) - (curLp - kin0);
            acceptProb = std::min(1.0, std::exp(std::min(0.0, logAlpha)));
            if (std::log(std::max(uniDist(rng), 1e-15)) < logAlpha) {
                q = std::move(qProp);
                curLp = lpProp;
                curG = std::move(gProp);
                if (it >= warmup) ++accepted;
            }
        }
        if (it < warmup) {
            stepSize *= std::exp(0.05 * (acceptProb - 0.72));
            stepSize = std::clamp(stepSize, 1e-4, 2.0);
        } else {
            samples.push_back(q);
        }
    }

    std::vector<double> mean(D, 0.0), stdv(D, 0.0);
    for (const auto& s : samples) for (size_t i = 0; i < D; ++i) mean[i] += s[i] / numSamples;
    for (const auto& s : samples) for (size_t i = 0; i < D; ++i) { double d = s[i] - mean[i]; stdv[i] += d * d / numSamples; }
    for (size_t i = 0; i < D; ++i) stdv[i] = std::sqrt(stdv[i]);

    ev::Persistent samplesArr(ev::makeArray(static_cast<uint32_t>(samples.size())));
    for (size_t i = 0; i < samples.size(); ++i) {
        ev::Persistent row(makeF64ArrayVal(samples[i]));
        samplesArr.set(ev::setElement(samplesArr.get(), static_cast<uint32_t>(i), row.get()));
    }
    ev::Persistent meanV(makeF64ArrayVal(mean));
    ev::Persistent stdV(makeF64ArrayVal(stdv));
    ev::ObjectBuilder out;
    out.set("samples", samplesArr.get());
    out.set("mean", meanV.get());
    out.set("std", stdV.get());
    out.set("acceptRate", ev::fromDouble(static_cast<double>(accepted) / numSamples));
    out.set("stepSize", ev::fromDouble(stepSize));
    out.set("usedJitAd", ev::fromBool(evaluator.usedJitAd));
    return out.get();
}

// ---- 2. No-U-Turn Sampler (`bro.prob.nuts`) ---------------------------------
// Hoffman & Gelman (2014), Algorithm 3/6: a slice variable picks among the
// trajectory's states (Stan instead samples them multinomially).
struct NutsSubtree {
    std::vector<double> qMinus, pMinus, gMinus;
    std::vector<double> qPlus, pPlus, gPlus;
    std::vector<double> qProp, gProp;
    double lpProp = 0.0;
    int n = 0;
    bool s = false;
    bool diverged = false;
    double alpha = 0.0;
    int nAlpha = 0;
    bool fatalError = false;
};

NutsSubtree buildNutsTree(const ProbLogProbEval& evaluator,
                          const std::vector<double>& q, const std::vector<double>& p,
                          const std::vector<double>& g, double logU, int dir, int depth,
                          double eps, double H0, const std::vector<double>& invMass,
                          std::mt19937_64& rng) {
    const size_t D = q.size();
    if (depth == 0) {
        NutsSubtree t;
        const double step = static_cast<double>(dir) * eps;
        std::vector<double> p1 = p, q1 = q, g1(D, 0.0);
        for (size_t i = 0; i < D; ++i) p1[i] += 0.5 * step * g[i];
        for (size_t i = 0; i < D; ++i) q1[i] += step * invMass[i] * p1[i];
        double lp1 = 0.0;
        if (!evaluator.eval(q1, lp1, g1)) { t.fatalError = true; return t; }
        bool finite = std::isfinite(lp1);
        for (size_t i = 0; i < D && finite; ++i) {
            if (!std::isfinite(g1[i]) || !std::isfinite(q1[i])) finite = false;
            else p1[i] += 0.5 * step * g1[i];
        }
        t.qMinus = t.qPlus = t.qProp = q1;
        t.pMinus = t.pPlus = p1;
        t.gMinus = t.gPlus = t.gProp = g1;
        t.lpProp = lp1;
        if (!finite) {
            t.n = 0; t.s = false; t.diverged = true; t.alpha = 0.0; t.nAlpha = 1;
            return t;
        }
        const double H1 = -lp1 + kineticEnergy(p1, invMass);
        const double negH1 = -H1;
        t.n = (logU <= negH1) ? 1 : 0;
        t.diverged = (logU > negH1 + 1000.0);
        t.s = !t.diverged;
        t.alpha = std::min(1.0, std::exp(std::clamp(H0 - H1, -700.0, 0.0)));
        t.nAlpha = 1;
        return t;
    }

    NutsSubtree t1 = buildNutsTree(evaluator, q, p, g, logU, dir, depth - 1, eps, H0, invMass, rng);
    if (t1.fatalError || !t1.s) return t1;

    NutsSubtree t2 = (dir == -1)
        ? buildNutsTree(evaluator, t1.qMinus, t1.pMinus, t1.gMinus, logU, dir, depth - 1, eps, H0, invMass, rng)
        : buildNutsTree(evaluator, t1.qPlus, t1.pPlus, t1.gPlus, logU, dir, depth - 1, eps, H0, invMass, rng);
    if (t2.fatalError) { t1.fatalError = true; return t1; }

    if (dir == -1) {
        t1.qMinus = std::move(t2.qMinus);
        t1.pMinus = std::move(t2.pMinus);
        t1.gMinus = std::move(t2.gMinus);
    } else {
        t1.qPlus = std::move(t2.qPlus);
        t1.pPlus = std::move(t2.pPlus);
        t1.gPlus = std::move(t2.gPlus);
    }

    const int nTotal = t1.n + t2.n;
    std::uniform_real_distribution<double> uni(0.0, 1.0);
    if (nTotal > 0 && uni(rng) < static_cast<double>(t2.n) / static_cast<double>(nTotal)) {
        t1.qProp = std::move(t2.qProp);
        t1.gProp = std::move(t2.gProp);
        t1.lpProp = t2.lpProp;
    }
    t1.alpha += t2.alpha;
    t1.nAlpha += t2.nAlpha;
    t1.diverged = t1.diverged || t2.diverged;
    t1.s = t2.s && noUTurn(t1.qMinus, t1.qPlus, t1.pMinus, t1.pPlus, invMass);
    t1.n = nTotal;
    return t1;
}

Value js_probNuts(Value, std::span<const Value> args) {
    if (args.size() < 2 || !ev::isFunction(args[0])) {
        return ev::throwTypeError("bro.prob.nuts: expects (logProbFn, q0, opts?)");
    }
    ProbLogProbEval evaluator(args[0]);
    std::vector<double> q;
    if (!readDoubleVec(args[1], q) || q.empty()) {
        return ev::throwTypeError("bro.prob.nuts: q0 must be a non-empty Array or TypedArray");
    }

    int numSamples = 400, warmup = 200, maxTreeDepth = 10;
    double stepSize = 0.1, targetAccept = 0.8;
    bool adaptMassMatrix = true;
    uint32_t seed = 42;
    if (args.size() >= 3 && ev::isObject(args[2])) {
        ev::Persistent oP(args[2]);
        auto ri = [&](const char* k, int def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? static_cast<int>(ev::toDouble(v)) : def; };
        auto rd = [&](const char* k, double def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? ev::toDouble(v) : def; };
        numSamples = std::max(1, ri("numSamples", 400));
        warmup = std::max(0, ri("warmup", 200));
        maxTreeDepth = std::clamp(ri("maxTreeDepth", 10), 1, 14);
        stepSize = std::max(1e-5, rd("stepSize", 0.1));
        targetAccept = std::clamp(rd("targetAccept", 0.8), 0.2, 0.99);
        seed = static_cast<uint32_t>(ri("seed", 42));
        Value am = ev::getProperty(oP.get(), "adaptMassMatrix");
        if (ev::isBool(am)) adaptMassMatrix = ev::toBool(am);
    }

    const size_t D = q.size();
    std::mt19937_64 rng(seed);
    std::normal_distribution<double> normDist(0.0, 1.0);
    std::uniform_real_distribution<double> uniDist(0.0, 1.0);

    double curLp = 0.0;
    std::vector<double> curG(D);
    if (!evaluator.eval(q, curLp, curG)) {
        return ev::throwError("bro.prob.nuts: logProbFn failed on initial state");
    }

    std::vector<double> invMass(D, 1.0);
    // Hoffman-Gelman dual averaging state
    double eps = stepSize;
    double mu = std::log(10.0 * eps);
    double logEpsBar = std::log(eps);
    double hBar = 0.0;
    const double gamma = 0.05, t0 = 10.0, kappa = 0.75;
    int daStep = 0;

    // Welford online variance during middle 60% of warmup
    const int massStart = warmup / 5;
    const int massEnd = (warmup * 4) / 5;
    std::vector<double> wMean(D, 0.0), wM2(D, 0.0);
    int wCount = 0;

    std::vector<std::vector<double>> samples;
    samples.reserve(numSamples);
    double sumAccept = 0.0, sumDepth = 0.0;
    int divergences = 0;

    for (int it = 0; it < warmup + numSamples; ++it) {
        std::vector<double> p0(D);
        for (size_t i = 0; i < D; ++i) p0[i] = normDist(rng) / std::sqrt(invMass[i]);
        const double H0 = -curLp + kineticEnergy(p0, invMass);
        const double logU = -H0 + std::log(std::max(uniDist(rng), 1e-15));

        std::vector<double> qMinus = q, qPlus = q, pMinus = p0, pPlus = p0, gMinus = curG, gPlus = curG;
        int n = 1, depth = 0;
        bool s = true, stepDiv = false;
        double alpha = 0.0;
        int nAlpha = 0;

        while (s && depth < maxTreeDepth) {
            const int dir = (uniDist(rng) < 0.5) ? -1 : 1;
            NutsSubtree sub = (dir == -1)
                ? buildNutsTree(evaluator, qMinus, pMinus, gMinus, logU, dir, depth, eps, H0, invMass, rng)
                : buildNutsTree(evaluator, qPlus, pPlus, gPlus, logU, dir, depth, eps, H0, invMass, rng);
            if (sub.fatalError) return ev::undefined();

            if (dir == -1) {
                qMinus = std::move(sub.qMinus);
                pMinus = std::move(sub.pMinus);
                gMinus = std::move(sub.gMinus);
            } else {
                qPlus = std::move(sub.qPlus);
                pPlus = std::move(sub.pPlus);
                gPlus = std::move(sub.gPlus);
            }

            if (sub.s && sub.n > 0) {
                const double acceptProb = std::min(1.0, static_cast<double>(sub.n) / static_cast<double>(std::max(1, n)));
                if (uniDist(rng) < acceptProb) {
                    q = std::move(sub.qProp);
                    curLp = sub.lpProp;
                    curG = std::move(sub.gProp);
                }
            }
            n += sub.n;
            alpha = sub.alpha;
            nAlpha = sub.nAlpha;
            stepDiv = stepDiv || sub.diverged;
            s = sub.s && noUTurn(qMinus, qPlus, pMinus, pPlus, invMass);
            ++depth;
        }

        const double meanAlpha = (nAlpha > 0) ? (alpha / static_cast<double>(nAlpha)) : 0.0;

        if (it < warmup) {
            ++daStep;
            const double w = 1.0 / (static_cast<double>(daStep) + t0);
            hBar = (1.0 - w) * hBar + w * (targetAccept - meanAlpha);
            const double logEps = std::clamp(mu - (std::sqrt(static_cast<double>(daStep)) / gamma) * hBar, -9.0, 2.0);
            eps = std::exp(logEps);
            const double mPow = std::pow(static_cast<double>(daStep), -kappa);
            logEpsBar = mPow * logEps + (1.0 - mPow) * logEpsBar;

            if (adaptMassMatrix && it >= massStart && it < massEnd) {
                ++wCount;
                for (size_t i = 0; i < D; ++i) {
                    const double delta = q[i] - wMean[i];
                    wMean[i] += delta / static_cast<double>(wCount);
                    wM2[i] += delta * (q[i] - wMean[i]);
                }
            }
            if (adaptMassMatrix && it == massEnd && wCount >= 10) {
                const double nW = static_cast<double>(wCount);
                for (size_t i = 0; i < D; ++i) {
                    const double sampleVar = wM2[i] / std::max(1.0, nW - 1.0);
                    const double shrunk = (nW / (nW + 5.0)) * sampleVar + (5.0 / (nW + 5.0)) * 1e-3;
                    invMass[i] = std::clamp(shrunk, 1e-4, 1e4);
                }
                // Reset dual averaging for final step-size settling window
                daStep = 0;
                hBar = 0.0;
                mu = std::log(10.0 * eps);
                logEpsBar = std::log(eps);
            }
            if (it == warmup - 1) eps = std::exp(logEpsBar);
        } else {
            samples.push_back(q);
            sumAccept += meanAlpha;
            sumDepth += static_cast<double>(depth);
            if (stepDiv) ++divergences;
        }
    }

    std::vector<double> mean(D, 0.0), stdv(D, 0.0);
    for (const auto& s : samples) for (size_t i = 0; i < D; ++i) mean[i] += s[i] / numSamples;
    for (const auto& s : samples) for (size_t i = 0; i < D; ++i) { double d = s[i] - mean[i]; stdv[i] += d * d / numSamples; }
    for (size_t i = 0; i < D; ++i) stdv[i] = std::sqrt(stdv[i]);

    ev::Persistent samplesArr(ev::makeArray(static_cast<uint32_t>(samples.size())));
    for (size_t i = 0; i < samples.size(); ++i) {
        ev::Persistent row(makeF64ArrayVal(samples[i]));
        samplesArr.set(ev::setElement(samplesArr.get(), static_cast<uint32_t>(i), row.get()));
    }
    ev::Persistent meanV(makeF64ArrayVal(mean));
    ev::Persistent stdV(makeF64ArrayVal(stdv));
    ev::Persistent imV(makeF64ArrayVal(invMass));
    ev::ObjectBuilder out;
    out.set("samples", samplesArr.get());
    out.set("mean", meanV.get());
    out.set("std", stdV.get());
    out.set("invMass", imV.get());
    out.set("stepSize", ev::fromDouble(eps));
    out.set("acceptRate", ev::fromDouble(sumAccept / numSamples));
    out.set("meanTreeDepth", ev::fromDouble(sumDepth / numSamples));
    out.set("divergences", ev::fromDouble(divergences));
    out.set("usedJitAd", ev::fromBool(evaluator.usedJitAd));
    return out.get();
}

// ---- 3. Stein Variational Gradient Descent (`bro.prob.svgd`) ---------------
Value js_probSvgd(Value, std::span<const Value> args) {
    if (args.size() < 2 || !ev::isFunction(args[0]) || !ev::isNumber(args[1])) {
        return ev::throwTypeError("bro.prob.svgd: expects (logProbFn, dim, opts?)");
    }
    ProbLogProbEval evaluator(args[0]);
    const size_t D = static_cast<size_t>(std::max(1.0, ev::toDouble(args[1])));
    size_t M = 32;
    int steps = 250;
    double lr = 0.05, fixedBandwidth = -1.0, initStd = 1.0;
    uint32_t seed = 42;
    std::vector<double> initMean(D, 0.0);
    std::vector<double> flatX;

    if (args.size() >= 3 && ev::isObject(args[2])) {
        ev::Persistent oP(args[2]);
        auto ri = [&](const char* k, int def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? static_cast<int>(ev::toDouble(v)) : def; };
        auto rd = [&](const char* k, double def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? ev::toDouble(v) : def; };
        M = static_cast<size_t>(std::max(2, ri("numParticles", 32)));
        steps = std::max(1, ri("steps", 250));
        lr = std::max(1e-5, rd("lr", 0.05));
        fixedBandwidth = rd("bandwidth", -1.0);
        initStd = std::max(1e-3, rd("initStd", 1.0));
        seed = static_cast<uint32_t>(ri("seed", 42));
        Value m0 = ev::getProperty(oP.get(), "initMean");
        if (ev::isObject(m0)) { std::vector<double> tmp; if (readDoubleVec(m0, tmp) && tmp.size() == D) initMean = tmp; }
        Value ip = ev::getProperty(oP.get(), "initParticles");
        if (ev::isObject(ip)) {
            ev::Persistent pArr(ip);
            const uint32_t nP = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(pArr.get(), "length"))));
            if (nP >= 2) {
                M = nP;
                flatX.resize(M * D);
                for (size_t i = 0; i < M; ++i) {
                    std::vector<double> row;
                    if (!readDoubleVec(ev::getElement(pArr.get(), static_cast<uint32_t>(i)), row) || row.size() != D) {
                        return ev::throwTypeError("bro.prob.svgd: invalid initParticles row");
                    }
                    std::memcpy(flatX.data() + i * D, row.data(), D * sizeof(double));
                }
            }
        }
    }

    if (flatX.empty()) {
        std::mt19937_64 rng(seed);
        std::normal_distribution<double> normDist(0.0, 1.0);
        flatX.resize(M * D);
        for (size_t i = 0; i < M; ++i) {
            for (size_t d = 0; d < D; ++d) flatX[i * D + d] = initMean[d] + initStd * normDist(rng);
        }
    }

    std::vector<double> lps(M), grads(M * D), phi(M * D);
    std::vector<double> adamM(M * D, 0.0), adamV(M * D, 0.0);
    std::vector<double> dist2(M * M, 0.0), upperD2;
    upperD2.reserve((M * (M - 1)) / 2);
    double lastBandwidth = 1.0;

    for (int t = 1; t <= steps; ++t) {
        if (!evaluator.evalBatch(flatX, M, D, lps, grads)) return ev::undefined();

        upperD2.clear();
        for (size_t i = 0; i < M; ++i) {
            dist2[i * M + i] = 0.0;
            for (size_t j = i + 1; j < M; ++j) {
                double s2 = 0.0;
                for (size_t d = 0; d < D; ++d) {
                    const double diff = flatX[i * D + d] - flatX[j * D + d];
                    s2 += diff * diff;
                }
                dist2[i * M + j] = dist2[j * M + i] = s2;
                upperD2.push_back(s2);
            }
        }

        double h = fixedBandwidth;
        if (h <= 0.0) {
            const size_t mid = upperD2.size() / 2;
            std::nth_element(upperD2.begin(), upperD2.begin() + mid, upperD2.end());
            const double med2 = upperD2[mid];
            h = std::max(med2 / std::max(std::log(static_cast<double>(M) + 1.0), 1e-6), 1e-5);
        }
        lastBandwidth = h;
        const double invH = 1.0 / h;
        const double invM = 1.0 / static_cast<double>(M);

        std::fill(phi.begin(), phi.end(), 0.0);
        for (size_t i = 0; i < M; ++i) {
            for (size_t j = 0; j < M; ++j) {
                const double kji = std::exp(-dist2[j * M + i] * invH);
                const double repScale = 2.0 * invH * kji;
                for (size_t d = 0; d < D; ++d) {
                    const double gVal = std::clamp(grads[j * D + d], -1e3, 1e3);
                    phi[i * D + d] += kji * gVal + repScale * (flatX[i * D + d] - flatX[j * D + d]);
                }
            }
            for (size_t d = 0; d < D; ++d) phi[i * D + d] *= invM;
        }

        const double b1 = 0.9, b2 = 0.999, epsA = 1e-8;
        const double bc1 = 1.0 - std::pow(b1, t), bc2 = 1.0 - std::pow(b2, t);
        for (size_t idx = 0; idx < M * D; ++idx) {
            adamM[idx] = b1 * adamM[idx] + (1.0 - b1) * phi[idx];
            adamV[idx] = b2 * adamV[idx] + (1.0 - b2) * phi[idx] * phi[idx];
            flatX[idx] += lr * (adamM[idx] / bc1) / (std::sqrt(adamV[idx] / bc2) + epsA);
        }
    }

    std::vector<double> mean(D, 0.0), cov(D * D, 0.0), stdv(D, 0.0);
    for (size_t i = 0; i < M; ++i)
        for (size_t d = 0; d < D; ++d) mean[d] += flatX[i * D + d] / static_cast<double>(M);
    for (size_t i = 0; i < M; ++i) {
        for (size_t r = 0; r < D; ++r) {
            const double dr = flatX[i * D + r] - mean[r];
            for (size_t c = 0; c < D; ++c) cov[r * D + c] += dr * (flatX[i * D + c] - mean[c]) / static_cast<double>(M);
        }
    }
    for (size_t d = 0; d < D; ++d) stdv[d] = std::sqrt(std::max(0.0, cov[d * D + d]));

    ev::Persistent pArr(ev::makeArray(static_cast<uint32_t>(M)));
    for (size_t i = 0; i < M; ++i) {
        ev::Persistent row(makeF64ArrayVal(flatX.data() + i * D, D));
        pArr.set(ev::setElement(pArr.get(), static_cast<uint32_t>(i), row.get()));
    }
    ev::Persistent meanV(makeF64ArrayVal(mean)), stdV(makeF64ArrayVal(stdv)), covV(makeF64ArrayVal(cov));
    ev::ObjectBuilder out;
    out.set("particles", pArr.get());
    out.set("mean", meanV.get());
    out.set("std", stdV.get());
    out.set("covariance", covV.get());
    out.set("bandwidth", ev::fromDouble(lastBandwidth));
    out.set("usedJitAd", ev::fromBool(evaluator.usedJitAd));
    return out.get();
}

// ---- 4. Reparameterized ADVI (`bro.prob.vi`, Diagonal & Full-Rank Cholesky) --
Value js_probVi(Value, std::span<const Value> args) {
    if (args.size() < 2 || !ev::isFunction(args[0]) || !ev::isNumber(args[1])) {
        return ev::throwTypeError("bro.prob.vi: expects (logProbFn, dim, opts?)");
    }
    ProbLogProbEval evaluator(args[0]);
    const size_t D = static_cast<size_t>(std::max(1.0, ev::toDouble(args[1])));
    int steps = 200, mcSamples = 4;
    double lr = 0.05;
    uint32_t seed = 42;
    bool fullRank = false;
    std::vector<double> mu(D, 0.0), logDiag(D, -0.5);

    if (args.size() >= 3 && ev::isObject(args[2])) {
        ev::Persistent oP(args[2]);
        auto ri = [&](const char* k, int def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? static_cast<int>(ev::toDouble(v)) : def; };
        auto rd = [&](const char* k, double def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? ev::toDouble(v) : def; };
        steps = std::max(1, ri("steps", 200));
        mcSamples = std::max(1, ri("mcSamples", 4));
        lr = std::max(1e-5, rd("lr", 0.05));
        seed = static_cast<uint32_t>(ri("seed", 42));
        Value m0 = ev::getProperty(oP.get(), "initMean");
        if (ev::isObject(m0)) { std::vector<double> tmp; if (readDoubleVec(m0, tmp) && tmp.size() == D) mu = tmp; }
        Value covOpt = ev::getProperty(oP.get(), "covariance");
        if (ev::isString(covOpt) && ev::toUtf8(covOpt) == "full") fullRank = true;
    }

    std::mt19937_64 rng(seed);
    std::normal_distribution<double> normDist(0.0, 1.0);
    std::vector<double> mMu(D, 0.0), vMu(D, 0.0), mLd(D, 0.0), vLd(D, 0.0);
    std::vector<double> Llow(fullRank ? D * D : 0, 0.0);
    std::vector<double> mLow(fullRank ? D * D : 0, 0.0), vLow(fullRank ? D * D : 0, 0.0);
    std::vector<double> elboHist;
    elboHist.reserve(steps);
    constexpr double kHalfLog2PiE = 1.4189385332046727;

    for (int t = 1; t <= steps; ++t) {
        std::vector<double> gMu(D, 0.0), gLd(D, 0.0);
        std::vector<double> gLow(fullRank ? D * D : 0, 0.0);
        double elbo = 0.0;
        for (int s = 0; s < mcSamples; ++s) {
            std::vector<double> eps(D), z(D), gz(D);
            for (size_t i = 0; i < D; ++i) eps[i] = normDist(rng);
            for (size_t i = 0; i < D; ++i) {
                double val = mu[i] + std::exp(logDiag[i]) * eps[i];
                if (fullRank) {
                    for (size_t j = 0; j < i; ++j) val += Llow[i * D + j] * eps[j];
                }
                z[i] = val;
            }
            double lp = 0.0;
            if (!evaluator.eval(z, lp, gz)) return ev::undefined();
            elbo += lp / mcSamples;
            for (size_t i = 0; i < D; ++i) {
                gMu[i] += gz[i] / mcSamples;
                gLd[i] += (gz[i] * std::exp(logDiag[i]) * eps[i]) / mcSamples;
                if (fullRank) {
                    for (size_t j = 0; j < i; ++j) {
                        gLow[i * D + j] += (gz[i] * eps[j]) / mcSamples;
                    }
                }
            }
        }
        for (size_t i = 0; i < D; ++i) {
            elbo += logDiag[i] + kHalfLog2PiE;
            gLd[i] += 1.0;
        }
        elboHist.push_back(elbo);

        const double b1 = 0.9, b2 = 0.999, epsA = 1e-8;
        const double bc1 = 1.0 - std::pow(b1, t), bc2 = 1.0 - std::pow(b2, t);
        for (size_t i = 0; i < D; ++i) {
            mMu[i] = b1 * mMu[i] + (1.0 - b1) * gMu[i];
            vMu[i] = b2 * vMu[i] + (1.0 - b2) * gMu[i] * gMu[i];
            mu[i] += lr * (mMu[i] / bc1) / (std::sqrt(vMu[i] / bc2) + epsA);

            mLd[i] = b1 * mLd[i] + (1.0 - b1) * gLd[i];
            vLd[i] = b2 * vLd[i] + (1.0 - b2) * gLd[i] * gLd[i];
            logDiag[i] = std::clamp(logDiag[i] + lr * (mLd[i] / bc1) / (std::sqrt(vLd[i] / bc2) + epsA), -8.0, 4.0);

            if (fullRank) {
                for (size_t j = 0; j < i; ++j) {
                    const size_t idx = i * D + j;
                    mLow[idx] = b1 * mLow[idx] + (1.0 - b1) * gLow[idx];
                    vLow[idx] = b2 * vLow[idx] + (1.0 - b2) * gLow[idx] * gLow[idx];
                    Llow[idx] = std::clamp(Llow[idx] + lr * (mLow[idx] / bc1) / (std::sqrt(vLow[idx] / bc2) + epsA), -20.0, 20.0);
                }
            }
        }
    }

    std::vector<double> L(D * D, 0.0), cov(D * D, 0.0), stdv(D, 0.0);
    for (size_t i = 0; i < D; ++i) {
        L[i * D + i] = std::exp(logDiag[i]);
        if (fullRank) for (size_t j = 0; j < i; ++j) L[i * D + j] = Llow[i * D + j];
    }
    for (size_t i = 0; i < D; ++i) {
        for (size_t j = 0; j < D; ++j) {
            double s = 0.0;
            for (size_t k = 0; k <= std::min(i, j); ++k) s += L[i * D + k] * L[j * D + k];
            cov[i * D + j] = s;
        }
        stdv[i] = std::sqrt(std::max(0.0, cov[i * D + i]));
    }

    ev::Persistent meanV(makeF64ArrayVal(mu));
    ev::Persistent stdV(makeF64ArrayVal(stdv));
    ev::Persistent histV(makeF64ArrayVal(elboHist));
    ev::ObjectBuilder out;
    out.set("mean", meanV.get());
    out.set("std", stdV.get());
    if (fullRank) {
        ev::Persistent covV(makeF64ArrayVal(cov));
        ev::Persistent lV(makeF64ArrayVal(L));
        out.set("covariance", covV.get());
        out.set("choleskyL", lV.get());
    }
    out.set("finalElbo", ev::fromDouble(elboHist.back()));
    out.set("elboHistory", histV.get());
    out.set("usedJitAd", ev::fromBool(evaluator.usedJitAd));
    return out.get();
}

// ---- 5. Differentiable Runtime Auto-Tuner (`bro.prob.autoTune`) -------------
// Optimizes runtime knobs k in [min, max] maximizing quality(k) subject to costMs(k) <= budgetMs
// using Rockafellar augmented-Lagrangian projected Adam. Supports both `{ quality, costMs,
// gradQuality, gradCostMs }` callbacks and pure JIT-compiled `{ qualityFn, costFn }` + live
// `onUpdate(knobs)` hooks for live `.bk` @knob / engine parameter tuning.
Value js_probAutoTune(Value, std::span<const Value> args) {
    if (args.size() < 2 || (!ev::isFunction(args[0]) && !ev::isObject(args[0]))) {
        return ev::throwTypeError("bro.prob.autoTune: expects (evalFn | {qualityFn, costFn}, knobs0, opts?)");
    }
    std::vector<double> k;
    if (!readDoubleVec(args[1], k) || k.empty()) return ev::throwTypeError("bro.prob.autoTune: invalid knobs0");
    const size_t D = k.size();
    std::vector<double> lo(D, 0.0), hi(D, 1.0);
    double budgetMs = 16.6, lr = 0.05, penalty = 2.0;
    int steps = 40;
    ev::Persistent onUpdateFn(ev::undefined());
    bool hasOnUpdate = false;
    if (args.size() >= 3 && ev::isObject(args[2])) {
        ev::Persistent oP(args[2]);
        auto rd = [&](const char* key, double def) { Value v = ev::getProperty(oP.get(), key); return ev::isNumber(v) ? ev::toDouble(v) : def; };
        budgetMs = rd("budgetMs", 16.6);
        lr = std::max(1e-5, rd("lr", 0.05));
        penalty = std::max(0.1, rd("penalty", 2.0));
        Value stV = ev::getProperty(oP.get(), "steps");
        if (ev::isNumber(stV)) steps = std::max(1, static_cast<int>(ev::toDouble(stV)));
        Value loV = ev::getProperty(oP.get(), "min"), hiV = ev::getProperty(oP.get(), "max");
        if (ev::isObject(loV)) { std::vector<double> tmp; if (readDoubleVec(loV, tmp) && tmp.size() == D) lo = tmp; }
        if (ev::isObject(hiV)) { std::vector<double> tmp; if (readDoubleVec(hiV, tmp) && tmp.size() == D) hi = tmp; }
        Value updV = ev::getProperty(oP.get(), "onUpdate");
        if (ev::isFunction(updV)) { onUpdateFn.set(updV); hasOnUpdate = true; }
    }

    const bool splitObj = !ev::isFunction(args[0]) && ev::isObject(args[0]);
    ev::Persistent evalFn(splitObj ? ev::undefined() : args[0]);
    std::unique_ptr<ProbLogProbEval> qEval, cEval;
    bool usedJitAd = false;
    if (splitObj) {
        ev::Persistent spec(args[0]);
        Value qFn = ev::getProperty(spec.get(), "qualityFn");
        Value cFn = ev::getProperty(spec.get(), "costFn");
        if (!ev::isFunction(qFn) || !ev::isFunction(cFn)) {
            return ev::throwTypeError("bro.prob.autoTune: spec object requires qualityFn and costFn");
        }
        qEval = std::make_unique<ProbLogProbEval>(qFn);
        cEval = std::make_unique<ProbLogProbEval>(cFn);
        usedJitAd = qEval->usedJitAd && cEval->usedJitAd;
    }

    double lambda = 0.0, lastQ = 0.0, lastMs = 0.0;
    std::vector<double> m(D, 0.0), v(D, 0.0);
    auto evalAt = [&](const std::vector<double>& kv, double& qOut, double& msOut,
                      std::vector<double>& gQ, std::vector<double>& gMs) -> bool {
        if (splitObj) {
            return qEval->eval(kv, qOut, gQ) && cEval->eval(kv, msOut, gMs);
        }
        ev::Persistent kJ(makeF64ArrayVal(kv));
        Value a[1] = {kJ.get()};
        ev::CallResult r = ev::call(evalFn.get(), ev::undefined(), a);
        if (r.thrown) { ev::throwValue(r.value); return false; }
        if (!ev::isObject(r.value)) {
            ev::throwError("bro.prob.autoTune: evalFn must return { quality, costMs, gradQuality, gradCostMs }");
            return false;
        }
        ev::Persistent res(r.value);
        qOut = ev::toDouble(ev::getProperty(res.get(), "quality"));
        msOut = ev::toDouble(ev::getProperty(res.get(), "costMs"));
        if (!readDoubleVec(ev::getProperty(res.get(), "gradQuality"), gQ) ||
            !readDoubleVec(ev::getProperty(res.get(), "gradCostMs"), gMs) ||
            gQ.size() != D || gMs.size() != D) {
            ev::throwError("bro.prob.autoTune: evalFn must return { quality, costMs, gradQuality, gradCostMs }");
            return false;
        }
        return true;
    };

    // The multiplier approaches the budget from either side, so the last iterate can sit just
    // over it. Keep the best iterate that met the budget and return that one.
    bool haveFeasible = false;
    double bestQ = 0.0, bestMs = 0.0;
    std::vector<double> bestK;
    auto noteFeasible = [&](const std::vector<double>& kv, double q, double ms) {
        if (ms <= budgetMs && (!haveFeasible || q > bestQ)) {
            haveFeasible = true;
            bestQ = q;
            bestMs = ms;
            bestK = kv;
        }
    };

    for (int t = 1; t <= steps; ++t) {
        std::vector<double> gQ, gMs;
        if (!evalAt(k, lastQ, lastMs, gQ, gMs)) return ev::undefined();
        noteFeasible(k, lastQ, lastMs);
        double c = lastMs - budgetMs;
        double dCostCoeff = std::max(0.0, lambda + penalty * c);
        const double b1 = 0.75, b2 = 0.99, bc1 = 1.0 - std::pow(b1, t), bc2 = 1.0 - std::pow(b2, t);
        for (size_t i = 0; i < D; ++i) {
            double g = std::clamp(-gQ[i] + dCostCoeff * gMs[i], -20.0, 20.0);
            m[i] = b1 * m[i] + (1.0 - b1) * g;
            v[i] = b2 * v[i] + (1.0 - b2) * g * g;
            k[i] = std::clamp(k[i] - lr * (m[i] / bc1) / (std::sqrt(v[i] / bc2) + 1e-8), lo[i], hi[i]);
        }
        lambda = std::clamp(lambda + 0.2 * penalty * c, 0.0, 50.0);
        if (hasOnUpdate) {
            ev::Persistent kJ(makeF64ArrayVal(k));
            Value a[1] = {kJ.get()};
            ev::CallResult r = ev::call(onUpdateFn.get(), ev::undefined(), a);
            if (r.thrown) return ev::throwValue(r.value);
        }
    }
    std::vector<double> gQFin, gMsFin;
    if (!evalAt(k, lastQ, lastMs, gQFin, gMsFin)) return ev::undefined();
    noteFeasible(k, lastQ, lastMs);
    if (haveFeasible) {
        k = bestK;
        lastQ = bestQ;
        lastMs = bestMs;
    }

    ev::Persistent kOut(makeF64ArrayVal(k));
    ev::ObjectBuilder out;
    out.set("knobs", kOut.get());
    out.set("quality", ev::fromDouble(lastQ));
    out.set("costMs", ev::fromDouble(lastMs));
    out.set("budgetSatisfied", ev::fromBool(haveFeasible));
    out.set("usedJitAd", ev::fromBool(usedJitAd));
    return out.get();
}

}  // namespace

Value makeBroProbValue() {
    ev::ObjectBuilder o;
    o.set("available", ev::fromBool(true));
    o.def("hmc", 2, js_probHmc);
    o.def("nuts", 2, js_probNuts);
    o.def("svgd", 2, js_probSvgd);
    o.def("vi", 2, js_probVi);
    o.def("ilqr", 5, prob_detail::js_probIlqr);
    o.def("createMpc", 4, prob_detail::js_probCreateMpc);
    o.def("createMpcFromWorld", 4, prob_detail::js_probCreateMpcFromWorld);
    o.def("createShacTrainer", 4, prob_detail::js_probCreateShacTrainer);
    o.def("autoTune", 2, js_probAutoTune);
    return o.get();
}

}  // namespace bro::bronze_host
