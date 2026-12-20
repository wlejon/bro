// bro.prob: Probabilistic Programming (HMC, Variational Inference), Differentiable
// Optimal Control (iLQR / MPC), and Online Differentiable Runtime Auto-Tuning.
#include "bronze_host/host_bro_namespaces.h"

#include "embed/embed.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

bool readDoubleVec(Value v, std::vector<double>& out) {
    out.clear();
    if (auto ta = ev::typedArrayInfo(v)) {
        out.resize(ta.elementCount);
        if (ta.elementKind == ev::elements::Float64) {
            std::memcpy(out.data(), ta.data, ta.byteLength);
        } else if (ta.elementKind == ev::elements::Float32) {
            const float* fp = reinterpret_cast<const float*>(ta.data);
            for (uint32_t i = 0; i < ta.elementCount; ++i) out[i] = fp[i];
        } else {
            return false;
        }
        return true;
    }
    if (!ev::isObject(v)) return false;
    ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return false;
    const uint32_t n = static_cast<uint32_t>(ev::toDouble(lenV));
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) out.push_back(ev::toDouble(ev::getElement(arr.get(), i)));
    return true;
}

Value makeF64ArrayVal(const std::vector<double>& v) {
    ev::Persistent ta(ev::createTypedArray(ev::elements::Float64, static_cast<uint32_t>(v.size())));
    if (!v.empty()) {
        ev::fillTypedArray(ta.get(), {reinterpret_cast<const uint8_t*>(v.data()), v.size() * sizeof(double)});
    }
    return ta.get();
}

// Calls JS callback `fn(Float64Array(q))` -> `{ value, grad }` (matches `bro.ad.valueAndGrad`).
bool evalLogProbAndGrad(Value fnVal, const std::vector<double>& q, double& outVal, std::vector<double>& outGrad) {
    ev::Persistent qJs(makeF64ArrayVal(q));
    Value arg[1] = {qJs.get()};
    ev::CallResult r = ev::call(fnVal, ev::undefined(), arg);
    if (r.thrown || !ev::isObject(r.value)) return false;
    ev::Persistent res(r.value);
    Value vV = ev::getProperty(res.get(), "value");
    Value gV = ev::getProperty(res.get(), "grad");
    if (!ev::isNumber(vV)) return false;
    outVal = ev::toDouble(vV);
    if (ev::isNumber(gV)) {
        outGrad.assign(1, ev::toDouble(gV));
        return outGrad.size() == q.size();
    }
    return readDoubleVec(gV, outGrad) && outGrad.size() == q.size();
}

// ---- 1. Hamiltonian Monte Carlo (`bro.prob.hmc`) ---------------------------
Value js_probHmc(Value, std::span<const Value> args) {
    if (args.size() < 2 || !ev::isFunction(args[0])) {
        return ev::throwTypeError("bro.prob.hmc: expects (logProbAndGradFn, q0, opts?)");
    }
    ev::Persistent fnP(args[0]);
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
    if (!evalLogProbAndGrad(fnP.get(), q, curLp, curG)) {
        return ev::throwError("bro.prob.hmc: logProbAndGradFn must return { value, grad }");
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

        // Symplectic leapfrog integration
        double lpProp = curLp;
        bool valid = true;
        for (size_t i = 0; i < D; ++i) p[i] += 0.5 * stepSize * gProp[i];
        for (int lf = 0; lf < numLeapfrog; ++lf) {
            for (size_t i = 0; i < D; ++i) qProp[i] += stepSize * p[i];
            if (!evalLogProbAndGrad(fnP.get(), qProp, lpProp, gProp)) return ev::undefined();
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
        // Simple Robbins-Monro step-size adaptation during warmup targeting 0.72 acceptance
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
    return out.get();
}

// ---- 2. Reparameterized Mean-Field Variational Inference (`bro.prob.vi`) ----
Value js_probVi(Value, std::span<const Value> args) {
    if (args.size() < 2 || !ev::isFunction(args[0]) || !ev::isNumber(args[1])) {
        return ev::throwTypeError("bro.prob.vi: expects (logProbAndGradFn, dim, opts?)");
    }
    ev::Persistent fnP(args[0]);
    const size_t D = static_cast<size_t>(std::max(1.0, ev::toDouble(args[1])));
    int steps = 200, mcSamples = 4;
    double lr = 0.05;
    uint32_t seed = 42;
    std::vector<double> mu(D, 0.0), logStd(D, -0.5);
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
    }

    std::mt19937_64 rng(seed);
    std::normal_distribution<double> normDist(0.0, 1.0);
    std::vector<double> mMu(D, 0.0), vMu(D, 0.0), mLs(D, 0.0), vLs(D, 0.0);
    std::vector<double> elboHist;
    elboHist.reserve(steps);
    constexpr double kHalfLog2PiE = 1.4189385332046727;

    for (int t = 1; t <= steps; ++t) {
        std::vector<double> gMu(D, 0.0), gLs(D, 0.0);
        double elbo = 0.0;
        for (int s = 0; s < mcSamples; ++s) {
            std::vector<double> eps(D), z(D), gz(D);
            for (size_t i = 0; i < D; ++i) {
                eps[i] = normDist(rng);
                z[i] = mu[i] + std::exp(logStd[i]) * eps[i];
            }
            double lp = 0.0;
            if (!evalLogProbAndGrad(fnP.get(), z, lp, gz)) return ev::undefined();
            elbo += lp / mcSamples;
            for (size_t i = 0; i < D; ++i) {
                gMu[i] += gz[i] / mcSamples;
                gLs[i] += (gz[i] * std::exp(logStd[i]) * eps[i]) / mcSamples;
            }
        }
        // Add entropy H(q) = sum_i (logStd_i + 0.5*log(2*pi*e)), dH/d(logStd_i) = +1
        for (size_t i = 0; i < D; ++i) {
            elbo += logStd[i] + kHalfLog2PiE;
            gLs[i] += 1.0;
        }
        elboHist.push_back(elbo);

        // Adam ascent on ELBO
        const double b1 = 0.9, b2 = 0.999, epsA = 1e-8;
        const double bc1 = 1.0 - std::pow(b1, t), bc2 = 1.0 - std::pow(b2, t);
        for (size_t i = 0; i < D; ++i) {
            mMu[i] = b1 * mMu[i] + (1.0 - b1) * gMu[i];
            vMu[i] = b2 * vMu[i] + (1.0 - b2) * gMu[i] * gMu[i];
            mu[i] += lr * (mMu[i] / bc1) / (std::sqrt(vMu[i] / bc2) + epsA);

            mLs[i] = b1 * mLs[i] + (1.0 - b1) * gLs[i];
            vLs[i] = b2 * vLs[i] + (1.0 - b2) * gLs[i] * gLs[i];
            logStd[i] = std::clamp(logStd[i] + lr * (mLs[i] / bc1) / (std::sqrt(vLs[i] / bc2) + epsA), -8.0, 4.0);
        }
    }

    std::vector<double> stdv(D);
    for (size_t i = 0; i < D; ++i) stdv[i] = std::exp(logStd[i]);
    ev::Persistent meanV(makeF64ArrayVal(mu));
    ev::Persistent stdV(makeF64ArrayVal(stdv));
    ev::Persistent histV(makeF64ArrayVal(elboHist));
    ev::ObjectBuilder out;
    out.set("mean", meanV.get());
    out.set("std", stdV.get());
    out.set("finalElbo", ev::fromDouble(elboHist.back()));
    out.set("elboHistory", histV.get());
    return out.get();
}

// ---- 3. iLQR / Differentiable MPC Trajectory Optimizer (`bro.prob.ilqr`) ----
// Tiny dense linear solver Ax = b (Gaussian elimination with partial pivoting) for small control dims.
bool solveDense(std::vector<double> A, std::vector<double> b, int n, std::vector<double>& x) {
    x.assign(n, 0.0);
    for (int col = 0; col < n; ++col) {
        int piv = col;
        double best = std::abs(A[col * n + col]);
        for (int r = col + 1; r < n; ++r) {
            if (std::abs(A[r * n + col]) > best) { best = std::abs(A[r * n + col]); piv = r; }
        }
        if (best < 1e-12) return false;
        if (piv != col) {
            for (int c = col; c < n; ++c) std::swap(A[col * n + c], A[piv * n + c]);
            std::swap(b[col], b[piv]);
        }
        double inv = 1.0 / A[col * n + col];
        for (int r = col + 1; r < n; ++r) {
            double f = A[r * n + col] * inv;
            for (int c = col; c < n; ++c) A[r * n + c] -= f * A[col * n + c];
            b[r] -= f * b[col];
        }
    }
    for (int r = n - 1; r >= 0; --r) {
        double sum = b[r];
        for (int c = r + 1; c < n; ++c) sum -= A[r * n + c] * x[c];
        x[r] = sum / A[r * n + r];
    }
    return true;
}

Value js_probIlqr(Value, std::span<const Value> args) {
    // expects (stepFn(x, u) -> xNext, stageCostFn(x, u, t) -> scalar, terminalCostFn(x) -> scalar, x0, uInit[T][m], opts?)
    if (args.size() < 5 || !ev::isFunction(args[0]) || !ev::isFunction(args[1]) || !ev::isFunction(args[2])) {
        return ev::throwTypeError("bro.prob.ilqr: expects (stepFn, stageCostFn, terminalCostFn, x0, uInit, opts?)");
    }
    ev::Persistent stepFn(args[0]), stageFn(args[1]), termFn(args[2]);
    std::vector<double> x0;
    if (!readDoubleVec(args[3], x0) || x0.empty()) return ev::throwTypeError("bro.prob.ilqr: invalid x0");
    if (!ev::isObject(args[4])) return ev::throwTypeError("bro.prob.ilqr: uInit must be an array of control vectors");
    ev::Persistent uArr(args[4]);
    const int T = static_cast<int>(ev::toDouble(ev::getProperty(uArr.get(), "length")));
    if (T <= 0) return ev::throwRangeError("bro.prob.ilqr: horizon T must be > 0");
    std::vector<std::vector<double>> U(T);
    for (int t = 0; t < T; ++t) {
        if (!readDoubleVec(ev::getElement(uArr.get(), t), U[t]) || U[t].empty()) {
            return ev::throwTypeError("bro.prob.ilqr: invalid uInit[t]");
        }
    }
    const int nx = static_cast<int>(x0.size());
    const int nu = static_cast<int>(U[0].size());
    int maxIters = 25;
    double fdEps = 1e-4;
    if (args.size() >= 6 && ev::isObject(args[5])) {
        ev::Persistent oP(args[5]);
        Value mi = ev::getProperty(oP.get(), "maxIters");
        if (ev::isNumber(mi)) maxIters = std::max(1, static_cast<int>(ev::toDouble(mi)));
        Value ep = ev::getProperty(oP.get(), "eps");
        if (ev::isNumber(ep)) fdEps = std::max(1e-7, ev::toDouble(ep));
    }

    auto callStep = [&](const std::vector<double>& x, const std::vector<double>& u, std::vector<double>& xNext) -> bool {
        ev::Persistent xJ(makeF64ArrayVal(x)), uJ(makeF64ArrayVal(u));
        Value a[2] = {xJ.get(), uJ.get()};
        ev::CallResult r = ev::call(stepFn.get(), ev::undefined(), a);
        return !r.thrown && readDoubleVec(r.value, xNext) && static_cast<int>(xNext.size()) == nx;
    };
    auto callStage = [&](const std::vector<double>& x, const std::vector<double>& u, int t, double& c) -> bool {
        ev::Persistent xJ(makeF64ArrayVal(x)), uJ(makeF64ArrayVal(u));
        Value a[3] = {xJ.get(), uJ.get(), ev::fromDouble(t)};
        ev::CallResult r = ev::call(stageFn.get(), ev::undefined(), a);
        if (r.thrown || !ev::isNumber(r.value)) return false;
        c = ev::toDouble(r.value);
        return true;
    };
    auto callTerm = [&](const std::vector<double>& x, double& c) -> bool {
        ev::Persistent xJ(makeF64ArrayVal(x));
        Value a[1] = {xJ.get()};
        ev::CallResult r = ev::call(termFn.get(), ev::undefined(), a);
        if (r.thrown || !ev::isNumber(r.value)) return false;
        c = ev::toDouble(r.value);
        return true;
    };

    auto rollout = [&](const std::vector<std::vector<double>>& uSeq, std::vector<std::vector<double>>& xSeq, double& cost) -> bool {
        xSeq.assign(T + 1, std::vector<double>(nx, 0.0));
        xSeq[0] = x0;
        cost = 0.0;
        for (int t = 0; t < T; ++t) {
            double sc = 0.0;
            if (!callStage(xSeq[t], uSeq[t], t, sc) || !callStep(xSeq[t], uSeq[t], xSeq[t + 1])) return false;
            cost += sc;
        }
        double tc = 0.0;
        if (!callTerm(xSeq[T], tc)) return false;
        cost += tc;
        return true;
    };

    std::vector<std::vector<double>> X;
    double curCost = 0.0;
    if (!rollout(U, X, curCost)) return ev::throwError("bro.prob.ilqr: initial rollout failed");
    const double initCost = curCost;
    double reg = 1e-4;
    int itersRun = 0;

    std::vector<std::vector<double>> kFF(T, std::vector<double>(nu, 0.0));
    std::vector<std::vector<double>> KFB(T, std::vector<double>(nu * nx, 0.0));

    for (int it = 0; it < maxIters; ++it) {
        itersRun = it + 1;
        // Terminal derivatives Vx, Vxx via central FD
        std::vector<double> Vx(nx, 0.0), Vxx(nx * nx, 0.0);
        double cT0 = 0.0; callTerm(X[T], cT0);
        for (int i = 0; i < nx; ++i) {
            auto xp = X[T], xm = X[T]; xp[i] += fdEps; xm[i] -= fdEps;
            double cp = 0, cm = 0; callTerm(xp, cp); callTerm(xm, cm);
            Vx[i] = (cp - cm) / (2.0 * fdEps);
            Vxx[i * nx + i] = std::max(1e-6, (cp - 2.0 * cT0 + cm) / (fdEps * fdEps));
        }

        // Backward Riccati pass
        bool bwdOk = true;
        for (int t = T - 1; t >= 0; --t) {
            // Linearize dynamics A [nx*nx], B [nx*nu]
            std::vector<double> A(nx * nx, 0.0), B(nx * nu, 0.0);
            for (int j = 0; j < nx; ++j) {
                auto xp = X[t], xm = X[t]; xp[j] += fdEps; xm[j] -= fdEps;
                std::vector<double> fp, fm;
                if (!callStep(xp, U[t], fp) || !callStep(xm, U[t], fm)) return ev::undefined();
                for (int i = 0; i < nx; ++i) A[i * nx + j] = (fp[i] - fm[i]) / (2.0 * fdEps);
            }
            for (int j = 0; j < nu; ++j) {
                auto up = U[t], um = U[t]; up[j] += fdEps; um[j] -= fdEps;
                std::vector<double> fp, fm;
                if (!callStep(X[t], up, fp) || !callStep(X[t], um, fm)) return ev::undefined();
                for (int i = 0; i < nx; ++i) B[i * nu + j] = (fp[i] - fm[i]) / (2.0 * fdEps);
            }
            // Stage cost derivatives lx, lu, lxx (diag), luu (diag)
            double c0 = 0.0; callStage(X[t], U[t], t, c0);
            std::vector<double> lx(nx, 0.0), lu(nu, 0.0), lxx(nx * nx, 0.0), luu(nu * nu, 0.0);
            for (int i = 0; i < nx; ++i) {
                auto xp = X[t], xm = X[t]; xp[i] += fdEps; xm[i] -= fdEps;
                double cp = 0, cm = 0; callStage(xp, U[t], t, cp); callStage(xm, U[t], t, cm);
                lx[i] = (cp - cm) / (2.0 * fdEps);
                lxx[i * nx + i] = std::max(0.0, (cp - 2.0 * c0 + cm) / (fdEps * fdEps));
            }
            for (int i = 0; i < nu; ++i) {
                auto up = U[t], um = U[t]; up[i] += fdEps; um[i] -= fdEps;
                double cp = 0, cm = 0; callStage(X[t], up, t, cp); callStage(X[t], um, t, cm);
                lu[i] = (cp - cm) / (2.0 * fdEps);
                luu[i * nu + i] = std::max(1e-6, (cp - 2.0 * c0 + cm) / (fdEps * fdEps));
            }

            // Qx = lx + A^T Vx, Qu = lu + B^T Vx
            std::vector<double> Qx = lx, Qu = lu;
            for (int i = 0; i < nx; ++i) for (int r = 0; r < nx; ++r) Qx[i] += A[r * nx + i] * Vx[r];
            for (int i = 0; i < nu; ++i) for (int r = 0; r < nx; ++r) Qu[i] += B[r * nu + i] * Vx[r];

            // Qxx = lxx + A^T Vxx A, Quu = luu + B^T Vxx B + reg*I, Qux = B^T Vxx A
            std::vector<double> VxxA(nx * nx, 0.0), VxxB(nx * nu, 0.0);
            for (int i = 0; i < nx; ++i) for (int j = 0; j < nx; ++j)
                for (int r = 0; r < nx; ++r) VxxA[i * nx + j] += Vxx[i * nx + r] * A[r * nx + j];
            for (int i = 0; i < nx; ++i) for (int j = 0; j < nu; ++j)
                for (int r = 0; r < nx; ++r) VxxB[i * nu + j] += Vxx[i * nx + r] * B[r * nu + j];

            std::vector<double> Qxx = lxx, Quu = luu, Qux(nu * nx, 0.0);
            for (int i = 0; i < nx; ++i) for (int j = 0; j < nx; ++j)
                for (int r = 0; r < nx; ++r) Qxx[i * nx + j] += A[r * nx + i] * VxxA[r * nx + j];
            for (int i = 0; i < nu; ++i) for (int j = 0; j < nu; ++j)
                for (int r = 0; r < nx; ++r) Quu[i * nu + j] += B[r * nu + i] * VxxB[r * nu + j];
            for (int i = 0; i < nu; ++i) Quu[i * nu + i] += reg;
            for (int i = 0; i < nu; ++i) for (int j = 0; j < nx; ++j)
                for (int r = 0; r < nx; ++r) Qux[i * nx + j] += B[r * nu + i] * VxxA[r * nx + j];

            // Solve Quu * k = -Qu and Quu * K[:,j] = -Qux[:,j]
            std::vector<double> negQu(nu);
            for (int i = 0; i < nu; ++i) negQu[i] = -Qu[i];
            if (!solveDense(Quu, negQu, nu, kFF[t])) { bwdOk = false; break; }
            for (int j = 0; j < nx; ++j) {
                std::vector<double> rhs(nu), col(nu);
                for (int i = 0; i < nu; ++i) rhs[i] = -Qux[i * nx + j];
                if (!solveDense(Quu, rhs, nu, col)) { bwdOk = false; break; }
                for (int i = 0; i < nu; ++i) KFB[t][i * nx + j] = col[i];
            }
            if (!bwdOk) break;

            // Update Vx = Qx + K^T Quu k + K^T Qu + Qux^T k, Vxx = Qxx + K^T Quu K + K^T Qux + Qux^T K
            Vx = Qx;
            for (int i = 0; i < nx; ++i) {
                for (int r = 0; r < nu; ++r) Vx[i] += Qux[r * nx + i] * kFF[t][r];
            }
            Vxx = Qxx;
            for (int i = 0; i < nx; ++i) for (int j = 0; j < nx; ++j) {
                for (int r = 0; r < nu; ++r) Vxx[i * nx + j] += Qux[r * nx + i] * KFB[t][r * nx + j];
            }
        }

        if (!bwdOk) { reg *= 10.0; continue; }

        // Forward line search
        bool improved = false;
        for (double alpha : {1.0, 0.5, 0.25, 0.1, 0.02}) {
            std::vector<std::vector<double>> Xnew(T + 1, std::vector<double>(nx, 0.0));
            std::vector<std::vector<double>> Unew(T, std::vector<double>(nu, 0.0));
            Xnew[0] = x0;
            double newCost = 0.0;
            bool ok = true;
            for (int t = 0; t < T; ++t) {
                for (int i = 0; i < nu; ++i) {
                    double du = alpha * kFF[t][i];
                    for (int j = 0; j < nx; ++j) du += KFB[t][i * nx + j] * (Xnew[t][j] - X[t][j]);
                    Unew[t][i] = U[t][i] + du;
                }
                double sc = 0.0;
                if (!callStage(Xnew[t], Unew[t], t, sc) || !callStep(Xnew[t], Unew[t], Xnew[t + 1])) { ok = false; break; }
                newCost += sc;
            }
            double tc = 0.0;
            if (ok && callTerm(Xnew[T], tc)) {
                newCost += tc;
                if (newCost < curCost - 1e-9) {
                    X = std::move(Xnew);
                    U = std::move(Unew);
                    double relImp = (curCost - newCost) / (1.0 + std::abs(curCost));
                    curCost = newCost;
                    reg = std::max(1e-6, reg * 0.5);
                    improved = true;
                    if (relImp < 1e-7) it = maxIters;
                    break;
                }
            }
        }
        if (!improved) {
            reg *= 10.0;
            if (reg > 1e6) break;
        }
    }

    ev::Persistent statesArr(ev::makeArray(static_cast<uint32_t>(X.size())));
    for (size_t t = 0; t < X.size(); ++t) {
        ev::Persistent row(makeF64ArrayVal(X[t]));
        statesArr.set(ev::setElement(statesArr.get(), static_cast<uint32_t>(t), row.get()));
    }
    ev::Persistent ctrlsArr(ev::makeArray(static_cast<uint32_t>(U.size())));
    for (size_t t = 0; t < U.size(); ++t) {
        ev::Persistent row(makeF64ArrayVal(U[t]));
        ctrlsArr.set(ev::setElement(ctrlsArr.get(), static_cast<uint32_t>(t), row.get()));
    }
    ev::ObjectBuilder out;
    out.set("states", statesArr.get());
    out.set("controls", ctrlsArr.get());
    out.set("initialCost", ev::fromDouble(initCost));
    out.set("finalCost", ev::fromDouble(curCost));
    out.set("iterations", ev::fromDouble(itersRun));
    return out.get();
}

// ---- 4. Differentiable Runtime Auto-Tuner (`bro.prob.autoTune`) -------------
// Optimizes runtime knobs k in [min, max] maximizing quality(k) subject to costMs(k) <= budgetMs
// using augmented-Lagrangian projected Adam with exact gradients!
Value js_probAutoTune(Value, std::span<const Value> args) {
    if (args.size() < 2 || !ev::isFunction(args[0])) {
        return ev::throwTypeError("bro.prob.autoTune: expects (evalFn, knobs0, opts?)");
    }
    ev::Persistent evalFn(args[0]);
    std::vector<double> k;
    if (!readDoubleVec(args[1], k) || k.empty()) return ev::throwTypeError("bro.prob.autoTune: invalid knobs0");
    const size_t D = k.size();
    std::vector<double> lo(D, 0.0), hi(D, 1.0);
    double budgetMs = 16.6, lr = 0.05, penalty = 2.0;
    int steps = 40;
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
    }

    double lambda = 0.0, lastQ = 0.0, lastMs = 0.0;
    std::vector<double> m(D, 0.0), v(D, 0.0);
    auto evalAt = [&](const std::vector<double>& kv, double& qOut, double& msOut,
                      std::vector<double>& gQ, std::vector<double>& gMs) -> bool {
        ev::Persistent kJ(makeF64ArrayVal(kv));
        Value a[1] = {kJ.get()};
        ev::CallResult r = ev::call(evalFn.get(), ev::undefined(), a);
        if (r.thrown || !ev::isObject(r.value)) return false;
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
    for (int t = 1; t <= steps; ++t) {
        std::vector<double> gQ, gMs;
        if (!evalAt(k, lastQ, lastMs, gQ, gMs)) return ev::undefined();
        // Smooth Rockafellar augmented Lagrangian for inequality c(k) = costMs - budgetMs <= 0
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
    }
    std::vector<double> gQFin, gMsFin;
    if (!evalAt(k, lastQ, lastMs, gQFin, gMsFin)) return ev::undefined();

    ev::Persistent kOut(makeF64ArrayVal(k));
    ev::ObjectBuilder out;
    out.set("knobs", kOut.get());
    out.set("quality", ev::fromDouble(lastQ));
    out.set("costMs", ev::fromDouble(lastMs));
    out.set("budgetSatisfied", ev::fromBool(lastMs <= budgetMs * 1.02));
    return out.get();
}

}  // namespace

Value makeBroProbValue() {
    ev::ObjectBuilder o;
    o.set("available", ev::fromBool(true));
    o.def("hmc", 2, js_probHmc);
    o.def("vi", 2, js_probVi);
    o.def("ilqr", 5, js_probIlqr);
    o.def("autoTune", 2, js_probAutoTune);
    return o.get();
}

}  // namespace bro::bronze_host
