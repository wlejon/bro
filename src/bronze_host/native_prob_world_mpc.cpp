// Analytical Contact-Aware Box3D Receding-Horizon MPC (`bro.prob.createMpcFromWorld`):
// Pulls exact substep-unrolled contact, friction (sticking & sliding), gyroscopic,
// and rigid-joint Jacobians (A_t, B_t) directly from `bro::dynamics::World::diffStepJacobian`
// (box3d/diff.h) while auto-compiling stage & terminal costs via `bro.ad` (`compileHvp`),
// with Box-QP control bounds and non-destructive world state save/restore.

#include "bronze_host/native_prob_internal.h"
#include "bronze_host/native_dynamics_internal.h"
#include "dynamics/world.h"

#include "embed/embed_object_builder.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::prob_detail {

namespace {

using namespace bronze::autodiff;
using bro::dynamics::World;

enum class ControlMode : uint8_t { Force = 0, Torque = 1, Wrench = 2 };

struct CostModel {
    ev::Persistent stageFn, termFn;
    std::shared_ptr<CompiledJsAd> stageAd, termAd;
    int stageNumParams = 2;
    int nx = 0, nu = 0;

    CostModel(Value stFn, Value tmFn, int stateDim, int ctrlDim)
        : stageFn(stFn), termFn(tmFn), nx(stateDim), nu(ctrlDim) {
        std::string err;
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
            if (c && c->ok && !c->isVectorOutput && c->hvpThunk.is_valid()) stageAd = std::move(c);
        }
        {
            JsAdOptions opts;
            opts.paramKinds = {JsParamKind::Float64Array};
            opts.compileHvp = true;
            opts.nanSafe = true;
            auto c = tryCompileJsAdFunction(tmFn, opts, err);
            if (c && c->ok && !c->isVectorOutput && c->hvpThunk.is_valid()) termAd = std::move(c);
        }
    }

    bool usedJitCosts() const { return stageAd && termAd; }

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

void readWorldStateVec(World& world, const std::vector<uint32_t>& bodyIds, std::vector<double>& xOut) {
    const size_t B = bodyIds.size();
    xOut.assign(B * 13, 0.0);
    for (size_t i = 0; i < B; ++i) {
        const auto p = world.pose(bodyIds[i]);
        float lin[3] = {}, ang[3] = {};
        world.velocity(bodyIds[i], lin, ang);
        const size_t o = i * 13;
        for (int k = 0; k < 3; ++k) xOut[o + k] = p.p[k];
        for (int k = 0; k < 4; ++k) xOut[o + 3 + k] = p.q[k];
        for (int k = 0; k < 3; ++k) xOut[o + 7 + k] = lin[k];
        for (int k = 0; k < 3; ++k) xOut[o + 10 + k] = ang[k];
    }
}

void writeWorldStateVec(World& world, const std::vector<uint32_t>& bodyIds, const std::vector<double>& x) {
    const size_t B = bodyIds.size();
    for (size_t i = 0; i < B; ++i) {
        const size_t o = i * 13;
        bro::dynamics::Pose p;
        for (int k = 0; k < 3; ++k) p.p[k] = static_cast<float>(x[o + k]);
        for (int k = 0; k < 4; ++k) p.q[k] = static_cast<float>(x[o + 3 + k]);
        float lin[3], ang[3];
        for (int k = 0; k < 3; ++k) {
            lin[k] = static_cast<float>(x[o + 7 + k]);
            ang[k] = static_cast<float>(x[o + 10 + k]);
        }
        world.setPose(bodyIds[i], p);
        world.setVelocity(bodyIds[i], lin, ang);
    }
}

void splitControlToWrench(const std::vector<double>& u, int B, ControlMode mode,
                          std::vector<float>& fOut, std::vector<float>& tOut) {
    fOut.assign(static_cast<size_t>(B * 3), 0.0f);
    tOut.assign(static_cast<size_t>(B * 3), 0.0f);
    if (mode == ControlMode::Force) {
        for (int k = 0; k < B * 3; ++k) fOut[k] = static_cast<float>(u[k]);
    } else if (mode == ControlMode::Torque) {
        for (int k = 0; k < B * 3; ++k) tOut[k] = static_cast<float>(u[k]);
    } else {
        for (int b = 0; b < B; ++b) {
            for (int k = 0; k < 3; ++k) fOut[b * 3 + k] = static_cast<float>(u[b * 6 + k]);
            for (int k = 0; k < 3; ++k) tOut[b * 3 + k] = static_cast<float>(u[b * 6 + 3 + k]);
        }
    }
}

struct WorldMpcState {
    ev::Persistent worldJs;
    std::vector<uint32_t> bodyIds;
    ControlMode mode = ControlMode::Force;
    CostModel costs;
    IlqrSolveConfig cfg;
    int horizon = 16;
    float dt = 1.0f / 60.0f;
    int substeps = 4;
    float kktReg = 1e-5f;
    std::vector<std::vector<double>> warmU;

    WorldMpcState(Value wJs, std::vector<uint32_t> ids, ControlMode m,
                  Value stFn, Value tmFn, int T, int nx, int nu)
        : worldJs(wJs), bodyIds(std::move(ids)), mode(m), costs(stFn, tmFn, nx, nu),
          horizon(T), warmU(T, std::vector<double>(nu, 0.0)) {}
};

bool readBodyIdsMpc(Value v, std::vector<uint32_t>& out) {
    out.clear();
    if (ev::isNumber(v)) {
        int32_t id = static_cast<int32_t>(ev::toDouble(v));
        if (id >= 0) out.push_back(dynamics_detail::rawId(id));
        return !out.empty();
    }
    if (!ev::isObject(v)) return false;
    ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return false;
    const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV)));
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        int32_t id = static_cast<int32_t>(ev::toDouble(ev::getElement(arr.get(), i)));
        if (id < 0) return false;
        out.push_back(dynamics_detail::rawId(id));
    }
    return !out.empty();
}

}  // namespace

Value js_probCreateMpcFromWorld(Value, std::span<const Value> args) {
    // expects (world, bodyIds, stageCostFn, termCostFn, opts?)
    if (args.size() < 4 || !ev::isFunction(args[2]) || !ev::isFunction(args[3])) {
        return ev::throwTypeError(
            "bro.prob.createMpcFromWorld: expects (world, bodyIds, stageCostFn, termCostFn, opts?)");
    }
    auto* hw = static_cast<dynamics_detail::HostDynamicsWorld*>(dynamics_detail::g_dynamicsWorldClass.unwrap(args[0]));
    if (!hw || !dynamics_detail::worldOf(hw->worldId)) {
        return ev::throwTypeError("bro.prob.createMpcFromWorld: invalid dynamics world");
    }
    std::vector<uint32_t> bodyIds;
    if (!readBodyIdsMpc(args[1], bodyIds)) {
        return ev::throwTypeError("bro.prob.createMpcFromWorld: invalid bodyIds");
    }

    int T = 16, substeps = 4, maxIters = 15;
    float dt = 1.0f / 60.0f, kktReg = 1e-5f;
    ControlMode mode = ControlMode::Force;
    if (args.size() >= 5 && ev::isObject(args[4])) {
        ev::Persistent oP(args[4]);
        auto ri = [&](const char* k, int def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? static_cast<int>(ev::toDouble(v)) : def; };
        auto rd = [&](const char* k, double def) { Value v = ev::getProperty(oP.get(), k); return ev::isNumber(v) ? ev::toDouble(v) : def; };
        T = std::max(1, ri("horizon", 16));
        substeps = std::clamp(ri("substeps", 4), 1, 16);
        maxIters = std::max(1, ri("maxIters", 15));
        dt = static_cast<float>(std::max(1e-4, rd("dt", 1.0 / 60.0)));
        kktReg = static_cast<float>(std::max(1e-8, rd("reg", 1e-5)));
        Value cmV = ev::getProperty(oP.get(), "controlMode");
        if (ev::isString(cmV)) {
            const std::string s = ev::toUtf8(cmV);
            if (s == "torque") mode = ControlMode::Torque;
            else if (s == "wrench") mode = ControlMode::Wrench;
        }
    }

    const int B = static_cast<int>(bodyIds.size());
    const int nx = 13 * B;
    const int nu = (mode == ControlMode::Wrench ? 6 : 3) * B;

    auto st = std::make_shared<WorldMpcState>(args[0], std::move(bodyIds), mode, args[2], args[3], T, nx, nu);
    st->dt = dt;
    st->substeps = substeps;
    st->kktReg = kktReg;
    st->cfg.maxIters = maxIters;
    if (args.size() >= 5) parseBoundsAndOpts(args[4], nu, st->cfg);

    ev::ObjectBuilder handle;
    handle.set("horizon", ev::fromDouble(T));
    handle.set("stateDim", ev::fromDouble(nx));
    handle.set("controlDim", ev::fromDouble(nu));
    handle.set("usedAnalyticalBox3d", ev::fromBool(true));
    handle.set("usedJitCosts", ev::fromBool(st->costs.usedJitCosts()));

    handle.set("solve", ev::makeFunction([st](Value, std::span<const Value> callArgs) -> Value {
        auto* hwLive = static_cast<dynamics_detail::HostDynamicsWorld*>(
            dynamics_detail::g_dynamicsWorldClass.unwrap(st->worldJs.get()));
        World* worldPtr = hwLive ? dynamics_detail::worldOf(hwLive->worldId) : nullptr;
        if (!worldPtr) {
            return ev::throwError("WorldMpc.solve: dynamics world is no longer alive");
        }
        World& world = *worldPtr;
        const int B = static_cast<int>(st->bodyIds.size());
        const int nx = st->costs.nx;
        const int nu = st->costs.nu;
        const int T = st->horizon;

        IlqrSolveConfig cfg = st->cfg;
        if (!callArgs.empty()) parseBoundsAndOpts(callArgs[0], nu, cfg);

        // Save initial world state so .solve() never mutates the live simulation!
        std::vector<double> x0;
        readWorldStateVec(world, st->bodyIds, x0);

        std::vector<std::vector<double>> U = st->warmU;
        if (cfg.hasBounds) {
            for (int t = 0; t < T; ++t)
                for (int i = 0; i < nu; ++i) U[t][i] = std::clamp(U[t][i], cfg.uMin[i], cfg.uMax[i]);
        }

        auto rollout = [&](const std::vector<std::vector<double>>& uSeq,
                           std::vector<std::vector<double>>& xSeq,
                           std::vector<World::DiffStepPtr>& recs,
                           World::DiffStepStats& totalStats,
                           double& cost) -> bool {
            writeWorldStateVec(world, st->bodyIds, x0);
            xSeq.assign(T + 1, std::vector<double>(nx, 0.0));
            xSeq[0] = x0;
            recs.clear();
            recs.reserve(T);
            totalStats = {};
            cost = 0.0;

            std::vector<float> fBuf, tBuf;
            std::vector<float> pOut(B * 3), qOut(B * 4), vOut(B * 3), aOut(B * 3);
            for (int t = 0; t < T; ++t) {
                double sc = 0.0;
                if (!st->costs.callStage(xSeq[t], uSeq[t], t, sc)) return false;
                cost += sc;

                splitControlToWrench(uSeq[t], B, st->mode, fBuf, tBuf);
                const float* fPtr = (st->mode != ControlMode::Torque) ? fBuf.data() : nullptr;
                const float* tPtr = (st->mode != ControlMode::Force) ? tBuf.data() : nullptr;
                World::DiffStepStats sStats;
                auto rec = world.diffCaptureStep(st->bodyIds.data(), static_cast<size_t>(B),
                                                 st->dt, st->substeps, fPtr, tPtr,
                                                 pOut.data(), qOut.data(), vOut.data(), aOut.data(), &sStats);
                totalStats.contactPoints += sStats.contactPoints;
                totalStats.stickingManifolds += sStats.stickingManifolds;
                totalStats.slidingManifolds += sStats.slidingManifolds;
                totalStats.joints += sStats.joints;
                recs.push_back(std::move(rec));

                for (int b = 0; b < B; ++b) {
                    const int o = b * 13;
                    for (int k = 0; k < 3; ++k) xSeq[t + 1][o + k] = pOut[b * 3 + k];
                    for (int k = 0; k < 4; ++k) xSeq[t + 1][o + 3 + k] = qOut[b * 4 + k];
                    for (int k = 0; k < 3; ++k) xSeq[t + 1][o + 7 + k] = vOut[b * 3 + k];
                    for (int k = 0; k < 3; ++k) xSeq[t + 1][o + 10 + k] = aOut[b * 3 + k];
                }
            }
            double tc = 0.0;
            if (!st->costs.callTerm(xSeq[T], tc)) return false;
            cost += tc;
            return std::isfinite(cost);
        };

        std::vector<std::vector<double>> X;
        std::vector<World::DiffStepPtr> records;
        World::DiffStepStats stats;
        double curCost = 0.0;
        if (!rollout(U, X, records, stats, curCost)) {
            writeWorldStateVec(world, st->bodyIds, x0);
            return ev::throwError("WorldMpc.solve: initial Box3D rollout failed");
        }
        const double initCost = curCost;
        double reg = 1e-3;
        int itersRun = 0;
        std::vector<std::vector<double>> kFF(T, std::vector<double>(nu, 0.0));
        std::vector<std::vector<double>> KFB(T, std::vector<double>(static_cast<size_t>(nu) * nx, 0.0));

        std::vector<double> A(static_cast<size_t>(nx) * nx);
        std::vector<double> BForce(static_cast<size_t>(nx) * (B * 3));
        std::vector<double> BTorque(static_cast<size_t>(nx) * (B * 3));
        std::vector<double> Bmat(static_cast<size_t>(nx) * nu);

        for (int it = 0; it < cfg.maxIters; ++it) {
            itersRun = it + 1;
            std::vector<double> Vx, Vxx;
            if (!st->costs.termDerivs(X[T], cfg.fdEps, Vx, Vxx)) break;

            bool bwdOk = true;
            for (int t = T - 1; t >= 0; --t) {
                World::diffStepJacobian(
                    *records[t], st->kktReg, A.data(),
                    st->mode != ControlMode::Torque ? BForce.data() : nullptr,
                    st->mode != ControlMode::Force ? BTorque.data() : nullptr);

                if (st->mode == ControlMode::Force) {
                    Bmat = BForce;
                } else if (st->mode == ControlMode::Torque) {
                    Bmat = BTorque;
                } else {
                    for (int r = 0; r < nx; ++r) {
                        for (int b = 0; b < B; ++b) {
                            for (int k = 0; k < 3; ++k) {
                                Bmat[r * nu + b * 6 + k] = BForce[r * (B * 3) + b * 3 + k];
                                Bmat[r * nu + b * 6 + 3 + k] = BTorque[r * (B * 3) + b * 3 + k];
                            }
                        }
                    }
                }

                std::vector<double> lx, lu, lxx, lux, luu;
                if (!st->costs.stageDerivs(X[t], U[t], t, cfg.fdEps, lx, lu, lxx, lux, luu)) {
                    bwdOk = false; break;
                }

                std::vector<double> VxxReg = Vxx;
                for (int i = 0; i < nx; ++i) VxxReg[i * nx + i] += reg;

                std::vector<double> Qx = lx, Qu = lu;
                for (int i = 0; i < nx; ++i)
                    for (int r = 0; r < nx; ++r) Qx[i] += A[r * nx + i] * Vx[r];
                for (int i = 0; i < nu; ++i)
                    for (int r = 0; r < nx; ++r) Qu[i] += Bmat[r * nu + i] * Vx[r];

                std::vector<double> VxxA(static_cast<size_t>(nx) * nx, 0.0);
                std::vector<double> VxxB(static_cast<size_t>(nx) * nu, 0.0);
                for (int i = 0; i < nx; ++i)
                    for (int j = 0; j < nx; ++j)
                        for (int r = 0; r < nx; ++r) VxxA[i * nx + j] += VxxReg[i * nx + r] * A[r * nx + j];
                for (int i = 0; i < nx; ++i)
                    for (int j = 0; j < nu; ++j)
                        for (int r = 0; r < nx; ++r) VxxB[i * nu + j] += VxxReg[i * nx + r] * Bmat[r * nu + j];

                std::vector<double> Qxx = lxx, Quu = luu, Qux = lux;
                for (int i = 0; i < nx; ++i)
                    for (int j = 0; j < nx; ++j)
                        for (int r = 0; r < nx; ++r) Qxx[i * nx + j] += A[r * nx + i] * VxxA[r * nx + j];
                for (int i = 0; i < nu; ++i)
                    for (int j = 0; j < nu; ++j)
                        for (int r = 0; r < nx; ++r) Quu[i * nu + j] += Bmat[r * nu + i] * VxxB[r * nu + j];
                for (int i = 0; i < nu; ++i) Quu[i * nu + i] += reg;
                for (int i = 0; i < nu; ++i)
                    for (int j = 0; j < nx; ++j)
                        for (int r = 0; r < nx; ++r) Qux[i * nx + j] += Bmat[r * nu + i] * VxxA[r * nx + j];

                if (!solveBoxStep(Quu, Qu, Qux, U[t], cfg, nx, nu, kFF[t], KFB[t])) {
                    bwdOk = false; break;
                }

                std::vector<double> Quu_k(nu, 0.0);
                for (int i = 0; i < nu; ++i)
                    for (int j = 0; j < nu; ++j) Quu_k[i] += Quu[i * nu + j] * kFF[t][j];
                Vx = Qx;
                for (int i = 0; i < nx; ++i)
                    for (int r = 0; r < nu; ++r)
                        Vx[i] += KFB[t][r * nx + i] * (Quu_k[r] + Qu[r]) + Qux[r * nx + i] * kFF[t][r];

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
            for (double alpha : {1.0, 0.5, 0.25, 0.1, 0.02}) {
                writeWorldStateVec(world, st->bodyIds, x0);
                std::vector<std::vector<double>> Xnew(T + 1, std::vector<double>(nx, 0.0));
                std::vector<std::vector<double>> Unew(T, std::vector<double>(nu, 0.0));
                std::vector<World::DiffStepPtr> newRecs;
                newRecs.reserve(T);
                World::DiffStepStats newStats;
                Xnew[0] = x0;
                double newCost = 0.0;
                bool ok = true;
                std::vector<float> fBuf, tBuf;
                std::vector<float> pOut(B * 3), qOut(B * 4), vOut(B * 3), aOut(B * 3);

                for (int t = 0; t < T; ++t) {
                    for (int i = 0; i < nu; ++i) {
                        double du = alpha * kFF[t][i];
                        for (int j = 0; j < nx; ++j) du += KFB[t][i * nx + j] * (Xnew[t][j] - X[t][j]);
                        double uv = U[t][i] + du;
                        if (cfg.hasBounds) uv = std::clamp(uv, cfg.uMin[i], cfg.uMax[i]);
                        Unew[t][i] = uv;
                    }
                    double sc = 0.0;
                    if (!st->costs.callStage(Xnew[t], Unew[t], t, sc)) { ok = false; break; }
                    newCost += sc;

                    splitControlToWrench(Unew[t], B, st->mode, fBuf, tBuf);
                    const float* fPtr = (st->mode != ControlMode::Torque) ? fBuf.data() : nullptr;
                    const float* tPtr = (st->mode != ControlMode::Force) ? tBuf.data() : nullptr;
                    World::DiffStepStats sStats;
                    auto rec = world.diffCaptureStep(st->bodyIds.data(), static_cast<size_t>(B),
                                                     st->dt, st->substeps, fPtr, tPtr,
                                                     pOut.data(), qOut.data(), vOut.data(), aOut.data(), &sStats);
                    newStats.contactPoints += sStats.contactPoints;
                    newStats.stickingManifolds += sStats.stickingManifolds;
                    newStats.slidingManifolds += sStats.slidingManifolds;
                    newStats.joints += sStats.joints;
                    newRecs.push_back(std::move(rec));
                    for (int b = 0; b < B; ++b) {
                        const int o = b * 13;
                        for (int k = 0; k < 3; ++k) Xnew[t + 1][o + k] = pOut[b * 3 + k];
                        for (int k = 0; k < 4; ++k) Xnew[t + 1][o + 3 + k] = qOut[b * 4 + k];
                        for (int k = 0; k < 3; ++k) Xnew[t + 1][o + 7 + k] = vOut[b * 3 + k];
                        for (int k = 0; k < 3; ++k) Xnew[t + 1][o + 10 + k] = aOut[b * 3 + k];
                    }
                }
                double tc = 0.0;
                if (ok && st->costs.callTerm(Xnew[T], tc)) {
                    newCost += tc;
                    if (newCost < curCost - 1e-9) {
                        X = std::move(Xnew);
                        U = std::move(Unew);
                        records = std::move(newRecs);
                        stats = newStats;
                        const double relImp = (curCost - newCost) / (1.0 + std::abs(curCost));
                        curCost = newCost;
                        reg = std::max(1e-5, reg * 0.5);
                        improved = true;
                        if (relImp < 1e-6) it = cfg.maxIters;
                        break;
                    }
                }
            }
            if (!improved) {
                reg *= 10.0;
                if (reg > 1e7) break;
            }
        }

        // Restore live world back to clean initial state x0!
        writeWorldStateVec(world, st->bodyIds, x0);

        // Advance warm-start buffer
        for (int t = 0; t + 1 < T; ++t) st->warmU[t] = U[t + 1];
        st->warmU[T - 1] = U[T - 1];

        IlqrSolveResult res;
        res.ok = true;
        res.X = std::move(X);
        res.U = std::move(U);
        res.initialCost = initCost;
        res.finalCost = curCost;
        res.iterations = itersRun;

        Value jsRes = buildIlqrResultJs(res, st->costs.usedJitCosts(), true);
        ev::Persistent rp(jsRes);
        ev::setProperty(rp.get(), "usedAnalyticalBox3d", ev::fromBool(true));
        ev::setProperty(rp.get(), "activeContacts", ev::fromDouble(stats.contactPoints));
        ev::setProperty(rp.get(), "activeJoints", ev::fromDouble(stats.joints));
        return rp.get();
    }, 0));

    handle.set("reset", ev::makeFunction([st](Value, std::span<const Value>) -> Value {
        st->warmU.assign(st->horizon, std::vector<double>(st->costs.nu, 0.0));
        return ev::undefined();
    }, 0));

    return handle.get();
}

}  // namespace bro::bronze_host::prob_detail
