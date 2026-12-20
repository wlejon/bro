// bro.prob optimal control: Compiler-accelerated Box-iLQR (exact native JIT
// Jacobians/Hessians via bronze::autodiff with clean FD fallback) and
// warm-started receding-horizon MPC controller handles (`bro.prob.createMpc`).
#include "bronze_host/native_prob_internal.h"

#include "embed/embed_object_builder.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::prob_detail {

namespace {

using namespace bronze::autodiff;

struct CompiledControlModel {
    ev::Persistent stepFn, stageFn, termFn;
    std::shared_ptr<CompiledJsAd> stepAd;
    std::shared_ptr<CompiledJsAd> stageAd;
    std::shared_ptr<CompiledJsAd> termAd;
    int stageNumParams = 2;
    int nx = 0, nu = 0;

    CompiledControlModel(Value sFn, Value stFn, Value tmFn, int stateDim, int ctrlDim)
        : stepFn(sFn), stageFn(stFn), termFn(tmFn), nx(stateDim), nu(ctrlDim) {
        std::string err;
        {
            JsAdOptions opts;
            opts.paramKinds = {JsParamKind::Float64Array, JsParamKind::Float64Array};
            opts.nanSafe = true;
            auto c = tryCompileJsAdFunction(sFn, opts, err);
            if (c && c->ok && c->isVectorOutput && c->fixedOutputDim == static_cast<size_t>(nx)) {
                stepAd = std::move(c);
            }
        }
        {
            Value lenV = ev::getProperty(stageFn.get(), "length");
            stageNumParams = ev::isNumber(lenV) ? static_cast<int>(ev::toDouble(lenV)) : 2;
            JsAdOptions opts;
            opts.paramKinds = (stageNumParams >= 3)
                ? std::vector<JsParamKind>{JsParamKind::Float64Array, JsParamKind::Float64Array, JsParamKind::ScalarF64}
                : std::vector<JsParamKind>{JsParamKind::Float64Array, JsParamKind::Float64Array};
            opts.compileHvp = true;
            opts.nanSafe = true;
            auto c = tryCompileJsAdFunction(stFn, opts, err);
            if (c && c->ok && !c->isVectorOutput && c->hvpThunk.is_valid()) {
                stageAd = std::move(c);
            }
        }
        {
            JsAdOptions opts;
            opts.paramKinds = {JsParamKind::Float64Array};
            opts.compileHvp = true;
            opts.nanSafe = true;
            auto c = tryCompileJsAdFunction(tmFn, opts, err);
            if (c && c->ok && !c->isVectorOutput && c->hvpThunk.is_valid()) {
                termAd = std::move(c);
            }
        }
    }

    bool usedJitAd() const { return stepAd && stageAd && termAd; }

    bool callStep(const std::vector<double>& x, const std::vector<double>& u, std::vector<double>& xNext) const {
        if (stepAd) {
            xNext.assign(nx, 0.0);
            uint64_t a[2] = {
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(x.data())),
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(u.data())),
            };
            int32_t l[2] = {nx, nu};
            stepAd->evalPrimalVec(a, l, xNext.data());
            return true;
        }
        ev::Persistent xJ(makeF64ArrayVal(x)), uJ(makeF64ArrayVal(u));
        Value a[2] = {xJ.get(), uJ.get()};
        ev::CallResult r = ev::call(stepFn.get(), ev::undefined(), a);
        return !r.thrown && readDoubleVec(r.value, xNext) && static_cast<int>(xNext.size()) == nx;
    }

    bool callStage(const std::vector<double>& x, const std::vector<double>& u, int t, double& c) const {
        if (stageAd) {
            uint64_t a[3] = {
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(x.data())),
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(u.data())),
                std::bit_cast<uint64_t>(static_cast<double>(t)),
            };
            int32_t l[3] = {nx, nu, 0};
            c = stageAd->evalPrimal(a, l);
            return std::isfinite(c);
        }
        ev::Persistent xJ(makeF64ArrayVal(x)), uJ(makeF64ArrayVal(u));
        Value a[3] = {xJ.get(), uJ.get(), ev::fromDouble(t)};
        ev::CallResult r = ev::call(stageFn.get(), ev::undefined(), a);
        if (r.thrown || !ev::isNumber(r.value)) return false;
        c = ev::toDouble(r.value);
        return std::isfinite(c);
    }

    bool callTerm(const std::vector<double>& x, double& c) const {
        if (termAd) {
            uint64_t a[1] = {static_cast<uint64_t>(reinterpret_cast<uintptr_t>(x.data()))};
            int32_t l[1] = {nx};
            c = termAd->evalPrimal(a, l);
            return std::isfinite(c);
        }
        ev::Persistent xJ(makeF64ArrayVal(x));
        Value a[1] = {xJ.get()};
        ev::CallResult r = ev::call(termFn.get(), ev::undefined(), a);
        if (r.thrown || !ev::isNumber(r.value)) return false;
        c = ev::toDouble(r.value);
        return std::isfinite(c);
    }

    bool stepJacobian(const std::vector<double>& x, const std::vector<double>& u, double fdEps,
                      std::vector<double>& A, std::vector<double>& B) const {
        A.assign(static_cast<size_t>(nx) * nx, 0.0);
        B.assign(static_cast<size_t>(nx) * nu, 0.0);
        if (stepAd) {
            uint64_t a[2] = {
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(x.data())),
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(u.data())),
            };
            int32_t l[2] = {nx, nu};
            std::vector<double> outVal, jac;
            stepAd->evalJacobian(a, l, static_cast<size_t>(nx), outVal, jac);
            const size_t stride = static_cast<size_t>(nx + nu);
            for (int i = 0; i < nx; ++i) {
                for (int j = 0; j < nx; ++j) A[i * nx + j] = jac[i * stride + j];
                for (int j = 0; j < nu; ++j) B[i * nu + j] = jac[i * stride + nx + j];
            }
            return true;
        }
        for (int j = 0; j < nx; ++j) {
            auto xp = x, xm = x; xp[j] += fdEps; xm[j] -= fdEps;
            std::vector<double> fp, fm;
            if (!callStep(xp, u, fp) || !callStep(xm, u, fm)) return false;
            for (int i = 0; i < nx; ++i) A[i * nx + j] = (fp[i] - fm[i]) / (2.0 * fdEps);
        }
        for (int j = 0; j < nu; ++j) {
            auto up = u, um = u; up[j] += fdEps; um[j] -= fdEps;
            std::vector<double> fp, fm;
            if (!callStep(x, up, fp) || !callStep(x, um, fm)) return false;
            for (int i = 0; i < nx; ++i) B[i * nu + j] = (fp[i] - fm[i]) / (2.0 * fdEps);
        }
        return true;
    }

    bool stageDerivs(const std::vector<double>& x, const std::vector<double>& u, int t, double fdEps,
                     std::vector<double>& lx, std::vector<double>& lu,
                     std::vector<double>& lxx, std::vector<double>& lux, std::vector<double>& luu) const {
        lx.assign(nx, 0.0);
        lu.assign(nu, 0.0);
        lxx.assign(static_cast<size_t>(nx) * nx, 0.0);
        lux.assign(static_cast<size_t>(nu) * nx, 0.0);
        luu.assign(static_cast<size_t>(nu) * nu, 0.0);
        if (stageAd) {
            uint64_t a[3] = {
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(x.data())),
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(u.data())),
                std::bit_cast<uint64_t>(static_cast<double>(t)),
            };
            int32_t l[3] = {nx, nu, 0};
            std::vector<double> g, H;
            stageAd->evalHessian(a, l, g, H);
            const size_t dim = g.size();
            for (int i = 0; i < nx; ++i) lx[i] = g[i];
            for (int i = 0; i < nu; ++i) lu[i] = g[nx + i];
            for (int i = 0; i < nx; ++i)
                for (int j = 0; j < nx; ++j) lxx[i * nx + j] = H[i * dim + j];
            for (int i = 0; i < nu; ++i)
                for (int j = 0; j < nx; ++j) lux[i * nx + j] = H[(nx + i) * dim + j];
            for (int i = 0; i < nu; ++i)
                for (int j = 0; j < nu; ++j) luu[i * nu + j] = H[(nx + i) * dim + (nx + j)];
            return true;
        }
        double c0 = 0.0;
        if (!callStage(x, u, t, c0)) return false;
        for (int i = 0; i < nx; ++i) {
            auto xp = x, xm = x; xp[i] += fdEps; xm[i] -= fdEps;
            double cp = 0, cm = 0;
            if (!callStage(xp, u, t, cp) || !callStage(xm, u, t, cm)) return false;
            lx[i] = (cp - cm) / (2.0 * fdEps);
            lxx[i * nx + i] = std::max(0.0, (cp - 2.0 * c0 + cm) / (fdEps * fdEps));
        }
        for (int i = 0; i < nu; ++i) {
            auto up = u, um = u; up[i] += fdEps; um[i] -= fdEps;
            double cp = 0, cm = 0;
            if (!callStage(x, up, t, cp) || !callStage(x, um, t, cm)) return false;
            lu[i] = (cp - cm) / (2.0 * fdEps);
            luu[i * nu + i] = std::max(1e-6, (cp - 2.0 * c0 + cm) / (fdEps * fdEps));
        }
        return true;
    }

    bool termDerivs(const std::vector<double>& x, double fdEps,
                    std::vector<double>& Vx, std::vector<double>& Vxx) const {
        Vx.assign(nx, 0.0);
        Vxx.assign(static_cast<size_t>(nx) * nx, 0.0);
        if (termAd) {
            uint64_t a[1] = {static_cast<uint64_t>(reinterpret_cast<uintptr_t>(x.data()))};
            int32_t l[1] = {nx};
            termAd->evalHessian(a, l, Vx, Vxx);
            return true;
        }
        double c0 = 0.0;
        if (!callTerm(x, c0)) return false;
        for (int i = 0; i < nx; ++i) {
            auto xp = x, xm = x; xp[i] += fdEps; xm[i] -= fdEps;
            double cp = 0, cm = 0;
            if (!callTerm(xp, cp) || !callTerm(xm, cm)) return false;
            Vx[i] = (cp - cm) / (2.0 * fdEps);
            Vxx[i * nx + i] = std::max(1e-6, (cp - 2.0 * c0 + cm) / (fdEps * fdEps));
        }
        return true;
    }
};

struct IlqrSolveConfig {
    int maxIters = 30;
    double fdEps = 1e-4;
    bool hasBounds = false;
    std::vector<double> uMin;
    std::vector<double> uMax;
};

struct IlqrSolveResult {
    bool ok = false;
    std::vector<std::vector<double>> X;
    std::vector<std::vector<double>> U;
    double initialCost = 0.0;
    double finalCost = 0.0;
    int iterations = 0;
};

// Projected-Newton Box-QP solver for min_{du in [lo, hi]} 0.5 du^T Quu du + Qu^T du
// plus feedback gain K_FF = -Quu_FF^{-1} Qux_F (Tassa et al. 2014 Control-Limited DDP).
bool solveBoxStep(const std::vector<double>& Quu, const std::vector<double>& Qu,
                  const std::vector<double>& Qux, const std::vector<double>& uCur,
                  const IlqrSolveConfig& cfg, int nx, int nu,
                  std::vector<double>& kOut, std::vector<double>& KOut) {
    // First ensure full Quu is SPD (for regularization check)
    std::vector<double> Lfull;
    if (!choleskyDecompose(Quu, nu, Lfull)) return false;

    if (!cfg.hasBounds) {
        std::vector<double> negQu(nu);
        for (int i = 0; i < nu; ++i) negQu[i] = -Qu[i];
        choleskySolve(Lfull, negQu, nu, kOut);
        KOut.assign(static_cast<size_t>(nu) * nx, 0.0);
        std::vector<double> rhs(nu), col(nu);
        for (int j = 0; j < nx; ++j) {
            for (int i = 0; i < nu; ++i) rhs[i] = -Qux[i * nx + j];
            choleskySolve(Lfull, rhs, nu, col);
            for (int i = 0; i < nu; ++i) KOut[i * nx + j] = col[i];
        }
        return true;
    }

    std::vector<double> dLo(nu), dHi(nu);
    for (int i = 0; i < nu; ++i) {
        dLo[i] = cfg.uMin[i] - uCur[i];
        dHi[i] = cfg.uMax[i] - uCur[i];
    }

    // Active-set projected Newton on kOut in [dLo, dHi]
    kOut.assign(nu, 0.0);
    std::vector<uint8_t> clamped(nu, 0);
    for (int pass = 0; pass < 4; ++pass) {
        // Gradient at current kOut: g = Qu + Quu * kOut
        std::vector<double> g = Qu;
        for (int i = 0; i < nu; ++i)
            for (int j = 0; j < nu; ++j) g[i] += Quu[i * nu + j] * kOut[j];

        std::vector<int> freeIdx;
        for (int i = 0; i < nu; ++i) {
            const bool atLo = (kOut[i] <= dLo[i] + 1e-9) && (g[i] > 0.0);
            const bool atHi = (kOut[i] >= dHi[i] - 1e-9) && (g[i] < 0.0);
            clamped[i] = (atLo || atHi) ? 1 : 0;
            if (!clamped[i]) freeIdx.push_back(i);
        }
        const int nf = static_cast<int>(freeIdx.size());
        if (nf == 0) break;

        std::vector<double> Hff(static_cast<size_t>(nf) * nf, 0.0), negGf(nf, 0.0);
        for (int a = 0; a < nf; ++a) {
            negGf[a] = -g[freeIdx[a]];
            for (int b = 0; b < nf; ++b) Hff[a * nf + b] = Quu[freeIdx[a] * nu + freeIdx[b]];
        }
        std::vector<double> Lff, stepF;
        if (!choleskyDecompose(Hff, nf, Lff)) return false;
        choleskySolve(Lff, negGf, nf, stepF);

        double maxStep = 0.0;
        for (int a = 0; a < nf; ++a) {
            const int idx = freeIdx[a];
            const double next = std::clamp(kOut[idx] + stepF[a], dLo[idx], dHi[idx]);
            maxStep = std::max(maxStep, std::abs(next - kOut[idx]));
            kOut[idx] = next;
        }
        if (maxStep < 1e-9) break;
    }

    // Recompute final free indices and solve K_FF = -Quu_FF^{-1} Qux_F
    std::vector<int> freeIdx;
    for (int i = 0; i < nu; ++i) {
        if (!clamped[i]) freeIdx.push_back(i);
    }
    KOut.assign(static_cast<size_t>(nu) * nx, 0.0);
    const int nf = static_cast<int>(freeIdx.size());
    if (nf > 0) {
        std::vector<double> Hff(static_cast<size_t>(nf) * nf, 0.0), Lff;
        for (int a = 0; a < nf; ++a)
            for (int b = 0; b < nf; ++b) Hff[a * nf + b] = Quu[freeIdx[a] * nu + freeIdx[b]];
        if (!choleskyDecompose(Hff, nf, Lff)) return false;
        std::vector<double> rhs(nf), col(nf);
        for (int j = 0; j < nx; ++j) {
            for (int a = 0; a < nf; ++a) rhs[a] = -Qux[freeIdx[a] * nx + j];
            choleskySolve(Lff, rhs, nf, col);
            for (int a = 0; a < nf; ++a) KOut[freeIdx[a] * nx + j] = col[a];
        }
    }
    return true;
}

IlqrSolveResult runBoxIlqr(const CompiledControlModel& model, const std::vector<double>& x0,
                           std::vector<std::vector<double>> U, const IlqrSolveConfig& cfg) {
    IlqrSolveResult res;
    const int T = static_cast<int>(U.size());
    const int nx = model.nx;
    const int nu = model.nu;

    if (cfg.hasBounds) {
        for (int t = 0; t < T; ++t)
            for (int i = 0; i < nu; ++i) U[t][i] = std::clamp(U[t][i], cfg.uMin[i], cfg.uMax[i]);
    }

    auto rollout = [&](const std::vector<std::vector<double>>& uSeq,
                       std::vector<std::vector<double>>& xSeq, double& cost) -> bool {
        xSeq.assign(T + 1, std::vector<double>(nx, 0.0));
        xSeq[0] = x0;
        cost = 0.0;
        for (int t = 0; t < T; ++t) {
            double sc = 0.0;
            if (!model.callStage(xSeq[t], uSeq[t], t, sc) || !model.callStep(xSeq[t], uSeq[t], xSeq[t + 1])) return false;
            cost += sc;
        }
        double tc = 0.0;
        if (!model.callTerm(xSeq[T], tc)) return false;
        cost += tc;
        return std::isfinite(cost);
    };

    std::vector<std::vector<double>> X;
    double curCost = 0.0;
    if (!rollout(U, X, curCost)) return res;
    res.initialCost = curCost;

    double reg = 1e-4;
    std::vector<std::vector<double>> kFF(T, std::vector<double>(nu, 0.0));
    std::vector<std::vector<double>> KFB(T, std::vector<double>(static_cast<size_t>(nu) * nx, 0.0));

    for (int it = 0; it < cfg.maxIters; ++it) {
        res.iterations = it + 1;
        std::vector<double> Vx, Vxx;
        if (!model.termDerivs(X[T], cfg.fdEps, Vx, Vxx)) return res;

        bool bwdOk = true;
        for (int t = T - 1; t >= 0; --t) {
            std::vector<double> A, B, lx, lu, lxx, lux, luu;
            if (!model.stepJacobian(X[t], U[t], cfg.fdEps, A, B)) return res;
            if (!model.stageDerivs(X[t], U[t], t, cfg.fdEps, lx, lu, lxx, lux, luu)) return res;

            // Regularize Vxx slightly to maintain convexity on nonlinear dynamics
            std::vector<double> VxxReg = Vxx;
            for (int i = 0; i < nx; ++i) VxxReg[i * nx + i] += reg;

            std::vector<double> Qx = lx, Qu = lu;
            for (int i = 0; i < nx; ++i)
                for (int r = 0; r < nx; ++r) Qx[i] += A[r * nx + i] * Vx[r];
            for (int i = 0; i < nu; ++i)
                for (int r = 0; r < nx; ++r) Qu[i] += B[r * nu + i] * Vx[r];

            std::vector<double> VxxA(static_cast<size_t>(nx) * nx, 0.0);
            std::vector<double> VxxB(static_cast<size_t>(nx) * nu, 0.0);
            for (int i = 0; i < nx; ++i)
                for (int j = 0; j < nx; ++j)
                    for (int r = 0; r < nx; ++r) VxxA[i * nx + j] += VxxReg[i * nx + r] * A[r * nx + j];
            for (int i = 0; i < nx; ++i)
                for (int j = 0; j < nu; ++j)
                    for (int r = 0; r < nx; ++r) VxxB[i * nu + j] += VxxReg[i * nx + r] * B[r * nu + j];

            std::vector<double> Qxx = lxx, Quu = luu, Qux = lux;
            for (int i = 0; i < nx; ++i)
                for (int j = 0; j < nx; ++j)
                    for (int r = 0; r < nx; ++r) Qxx[i * nx + j] += A[r * nx + i] * VxxA[r * nx + j];
            for (int i = 0; i < nu; ++i)
                for (int j = 0; j < nu; ++j)
                    for (int r = 0; r < nx; ++r) Quu[i * nu + j] += B[r * nu + i] * VxxB[r * nu + j];
            for (int i = 0; i < nu; ++i) Quu[i * nu + i] += reg;
            for (int i = 0; i < nu; ++i)
                for (int j = 0; j < nx; ++j)
                    for (int r = 0; r < nx; ++r) Qux[i * nx + j] += B[r * nu + i] * VxxA[r * nx + j];

            if (!solveBoxStep(Quu, Qu, Qux, U[t], cfg, nx, nu, kFF[t], KFB[t])) {
                bwdOk = false;
                break;
            }

            // General symmetric value-function recursion (exact under active box constraints!):
            //   Vx  = Qx  + K^T Quu k + K^T Qu  + Qux^T k
            //   Vxx = Qxx + K^T Quu K + K^T Qux + Qux^T K
            std::vector<double> Quu_k(nu, 0.0);
            for (int i = 0; i < nu; ++i)
                for (int j = 0; j < nu; ++j) Quu_k[i] += Quu[i * nu + j] * kFF[t][j];
            Vx = Qx;
            for (int i = 0; i < nx; ++i) {
                for (int r = 0; r < nu; ++r) {
                    Vx[i] += KFB[t][r * nx + i] * (Quu_k[r] + Qu[r]) + Qux[r * nx + i] * kFF[t][r];
                }
            }

            std::vector<double> QuuK(static_cast<size_t>(nu) * nx, 0.0);
            for (int r = 0; r < nu; ++r)
                for (int j = 0; j < nx; ++j)
                    for (int s = 0; s < nu; ++s) QuuK[r * nx + j] += Quu[r * nu + s] * KFB[t][s * nx + j];

            Vxx = Qxx;
            for (int i = 0; i < nx; ++i) {
                for (int j = 0; j < nx; ++j) {
                    double acc = 0.0;
                    for (int r = 0; r < nu; ++r) {
                        acc += KFB[t][r * nx + i] * QuuK[r * nx + j]
                             + KFB[t][r * nx + i] * Qux[r * nx + j]
                             + Qux[r * nx + i] * KFB[t][r * nx + j];
                    }
                    Vxx[i * nx + j] += acc;
                }
            }
            for (int i = 0; i < nx; ++i)
                for (int j = i + 1; j < nx; ++j) {
                    const double sym = 0.5 * (Vxx[i * nx + j] + Vxx[j * nx + i]);
                    Vxx[i * nx + j] = Vxx[j * nx + i] = sym;
                }
        }

        if (!bwdOk) {
            reg *= 10.0;
            if (reg > 1e7) break;
            continue;
        }

        bool improved = false;
        for (double alpha : {1.0, 0.5, 0.25, 0.1, 0.02, 0.005}) {
            std::vector<std::vector<double>> Xnew(T + 1, std::vector<double>(nx, 0.0));
            std::vector<std::vector<double>> Unew(T, std::vector<double>(nu, 0.0));
            Xnew[0] = x0;
            double newCost = 0.0;
            bool ok = true;
            for (int t = 0; t < T; ++t) {
                for (int i = 0; i < nu; ++i) {
                    double du = alpha * kFF[t][i];
                    for (int j = 0; j < nx; ++j) du += KFB[t][i * nx + j] * (Xnew[t][j] - X[t][j]);
                    double uVal = U[t][i] + du;
                    if (cfg.hasBounds) uVal = std::clamp(uVal, cfg.uMin[i], cfg.uMax[i]);
                    Unew[t][i] = uVal;
                }
                double sc = 0.0;
                if (!model.callStage(Xnew[t], Unew[t], t, sc) || !model.callStep(Xnew[t], Unew[t], Xnew[t + 1])) {
                    ok = false;
                    break;
                }
                newCost += sc;
            }
            double tc = 0.0;
            if (ok && model.callTerm(Xnew[T], tc)) {
                newCost += tc;
                if (newCost < curCost - 1e-9) {
                    X = std::move(Xnew);
                    U = std::move(Unew);
                    const double relImp = (curCost - newCost) / (1.0 + std::abs(curCost));
                    curCost = newCost;
                    reg = std::max(1e-6, reg * 0.5);
                    improved = true;
                    if (relImp < 1e-7) it = cfg.maxIters;
                    break;
                }
            }
        }
        if (!improved) {
            reg *= 10.0;
            if (reg > 1e7) break;
        }
    }

    res.ok = true;
    res.X = std::move(X);
    res.U = std::move(U);
    res.finalCost = curCost;
    return res;
}

void parseBoundsAndOpts(Value optsVal, int nu, IlqrSolveConfig& cfg) {
    if (!ev::isObject(optsVal)) return;
    ev::Persistent oP(optsVal);
    Value mi = ev::getProperty(oP.get(), "maxIters");
    if (ev::isNumber(mi)) cfg.maxIters = std::max(1, static_cast<int>(ev::toDouble(mi)));
    Value ep = ev::getProperty(oP.get(), "eps");
    if (ev::isNumber(ep)) cfg.fdEps = std::max(1e-7, ev::toDouble(ep));
    Value loV = ev::getProperty(oP.get(), "uMin");
    Value hiV = ev::getProperty(oP.get(), "uMax");
    std::vector<double> lo, hi;
    const bool hasLo = ev::isObject(loV) && readDoubleVec(loV, lo) && static_cast<int>(lo.size()) == nu;
    const bool hasHi = ev::isObject(hiV) && readDoubleVec(hiV, hi) && static_cast<int>(hi.size()) == nu;
    if (hasLo || hasHi) {
        cfg.hasBounds = true;
        cfg.uMin = hasLo ? std::move(lo) : std::vector<double>(nu, -1e9);
        cfg.uMax = hasHi ? std::move(hi) : std::vector<double>(nu, 1e9);
    }
}

Value buildIlqrResultJs(const IlqrSolveResult& r, bool usedJitAd, bool includeAction) {
    ev::Persistent statesArr(ev::makeArray(static_cast<uint32_t>(r.X.size())));
    for (size_t t = 0; t < r.X.size(); ++t) {
        ev::Persistent row(makeF64ArrayVal(r.X[t]));
        statesArr.set(ev::setElement(statesArr.get(), static_cast<uint32_t>(t), row.get()));
    }
    ev::Persistent ctrlsArr(ev::makeArray(static_cast<uint32_t>(r.U.size())));
    for (size_t t = 0; t < r.U.size(); ++t) {
        ev::Persistent row(makeF64ArrayVal(r.U[t]));
        ctrlsArr.set(ev::setElement(ctrlsArr.get(), static_cast<uint32_t>(t), row.get()));
    }
    ev::ObjectBuilder out;
    if (includeAction && !r.U.empty()) {
        ev::Persistent act(makeF64ArrayVal(r.U[0]));
        out.set("action", act.get());
    }
    out.set("states", statesArr.get());
    out.set("controls", ctrlsArr.get());
    out.set("initialCost", ev::fromDouble(r.initialCost));
    out.set("finalCost", ev::fromDouble(r.finalCost));
    out.set("iterations", ev::fromDouble(r.iterations));
    out.set("usedJitAd", ev::fromBool(usedJitAd));
    return out.get();
}

}  // namespace

Value js_probIlqr(Value, std::span<const Value> args) {
    if (args.size() < 5 || !ev::isFunction(args[0]) || !ev::isFunction(args[1]) || !ev::isFunction(args[2])) {
        return ev::throwTypeError("bro.prob.ilqr: expects (stepFn, stageCostFn, terminalCostFn, x0, uInit, opts?)");
    }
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

    CompiledControlModel model(args[0], args[1], args[2], nx, nu);
    IlqrSolveConfig cfg;
    if (args.size() >= 6) parseBoundsAndOpts(args[5], nu, cfg);

    IlqrSolveResult r = runBoxIlqr(model, x0, std::move(U), cfg);
    if (!r.ok) return ev::throwError("bro.prob.ilqr: trajectory optimization failed");
    return buildIlqrResultJs(r, model.usedJitAd(), false);
}

Value js_probCreateMpc(Value, std::span<const Value> args) {
    // expects (stepFn, stageCostFn, termCostFn, opts: { horizon, stateDim, controlDim, uMin?, uMax?, maxIters? })
    if (args.size() < 4 || !ev::isFunction(args[0]) || !ev::isFunction(args[1]) ||
        !ev::isFunction(args[2]) || !ev::isObject(args[3])) {
        return ev::throwTypeError("bro.prob.createMpc: expects (stepFn, stageCostFn, termCostFn, opts)");
    }
    ev::Persistent oP(args[3]);
    auto ri = [&](const char* k, int def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? static_cast<int>(ev::toDouble(v)) : def; };
    const int T = std::max(1, ri("horizon", 20));
    const int nx = std::max(1, ri("stateDim", 2));
    const int nu = std::max(1, ri("controlDim", 1));

    struct MpcState {
        CompiledControlModel model;
        IlqrSolveConfig cfg;
        int horizon;
        std::vector<std::vector<double>> warmU;
        MpcState(Value sFn, Value stFn, Value tmFn, int nx_, int nu_, int T_)
            : model(sFn, stFn, tmFn, nx_, nu_), horizon(T_), warmU(T_, std::vector<double>(nu_, 0.0)) {}
    };

    auto st = std::make_shared<MpcState>(args[0], args[1], args[2], nx, nu, T);
    st->cfg.maxIters = 15;
    parseBoundsAndOpts(args[3], nu, st->cfg);

    ev::ObjectBuilder handle;
    handle.set("horizon", ev::fromDouble(T));
    handle.set("stateDim", ev::fromDouble(nx));
    handle.set("controlDim", ev::fromDouble(nu));
    handle.set("usedJitAd", ev::fromBool(st->model.usedJitAd()));
    handle.set("solve", ev::makeFunction([st](Value, std::span<const Value> callArgs) -> Value {
        if (callArgs.empty()) return ev::throwTypeError("Mpc.solve: expects (xCur, opts?)");
        std::vector<double> xCur;
        if (!readDoubleVec(callArgs[0], xCur) || static_cast<int>(xCur.size()) != st->model.nx) {
            return ev::throwTypeError("Mpc.solve: xCur length mismatch");
        }
        IlqrSolveConfig cfg = st->cfg;
        if (callArgs.size() >= 2) parseBoundsAndOpts(callArgs[1], st->model.nu, cfg);

        IlqrSolveResult r = runBoxIlqr(st->model, xCur, st->warmU, cfg);
        if (!r.ok) return ev::throwError("Mpc.solve: Box-iLQR failed");
        // Receding-horizon warm-start shift
        for (int t = 0; t + 1 < st->horizon; ++t) st->warmU[t] = r.U[t + 1];
        st->warmU[st->horizon - 1] = r.U[st->horizon - 1];
        return buildIlqrResultJs(r, st->model.usedJitAd(), true);
    }, 1));
    handle.set("reset", ev::makeFunction([st](Value, std::span<const Value> callArgs) -> Value {
        if (!callArgs.empty() && ev::isObject(callArgs[0])) {
            ev::Persistent arr(callArgs[0]);
            const int len = static_cast<int>(ev::toDouble(ev::getProperty(arr.get(), "length")));
            if (len == st->horizon) {
                for (int t = 0; t < st->horizon; ++t) {
                    std::vector<double> row;
                    if (readDoubleVec(ev::getElement(arr.get(), t), row) && static_cast<int>(row.size()) == st->model.nu) {
                        st->warmU[t] = std::move(row);
                    }
                }
                return ev::undefined();
            }
        }
        st->warmU.assign(st->horizon, std::vector<double>(st->model.nu, 0.0));
        return ev::undefined();
    }, 0));
    return handle.get();
}

}  // namespace bro::bronze_host::prob_detail
