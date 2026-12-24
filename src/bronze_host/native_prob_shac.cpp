// Short-Horizon Actor-Critic (SHAC) Differentiable Physics RL over Live Box3D
// (`bro.prob.createShacTrainer(world, bodyIds, rewardFn, opts?)`):
//   - Rolls out a neural actor policy `u_t = actionScale * pi_theta(x_t)` through
//     live Box3D physics (`World::diffCaptureStep`) for horizon `H`
//   - Backpropagates exact first-order policy gradients through contacts, friction,
//     gyroscopic torque, and rigid joints via `World::diffBackwardStep` + target
//     critic bootstrap `gamma^H * grad_x V_target(x_H)`
//   - Trains value critic `V_phi(x)` via TD(lambda) returns + Polyak target updates
//   - Non-destructively saves/restores the entire Box3D world motion state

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

enum class ShacCtrlMode : uint8_t { Force = 0, Torque = 1, Wrench = 2 };

// Deterministic LCG PRNG for repeatable initialization
struct TinyRng {
    uint64_t state = 0x9E3779B97F4A7C15ull;
    explicit TinyRng(uint64_t seed) : state(seed ? seed : 1ull) {}
    double uniform() {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<double>((state >> 11) & 0x1FFFFFFFFFFFFFull) / static_cast<double>(1ull << 53);
    }
    double sym(double scale) { return (uniform() * 2.0 - 1.0) * scale; }
};

// Compact 2-layer tanh MLP with analytical forward, input-Jacobian, param-VJP, and Adam
struct Mlp2 {
    int inDim = 0, hidDim = 0, outDim = 0;
    bool tanhOut = false;
    std::vector<double> W1, b1, W2, b2;
    std::vector<double> gW1, gb1, gW2, gb2;
    std::vector<double> mW1, mb1, mW2, mb2;
    std::vector<double> vW1, vb1, vW2, vb2;
    int stepCount = 0;

    void init(int inD, int hidD, int outD, bool useTanhOut, TinyRng& rng, double outGain = 0.25) {
        inDim = inD; hidDim = hidD; outDim = outD; tanhOut = useTanhOut;
        W1.resize(static_cast<size_t>(hidD) * inD);
        b1.assign(hidD, 0.0);
        W2.resize(static_cast<size_t>(outD) * hidD);
        b2.assign(outD, 0.0);
        const double s1 = std::sqrt(2.0 / std::max(1, inD + hidD));
        const double s2 = outGain * std::sqrt(2.0 / std::max(1, hidD + outD));
        for (double& w : W1) w = rng.sym(s1);
        for (double& w : W2) w = rng.sym(s2);
        gW1.assign(W1.size(), 0.0); gb1.assign(b1.size(), 0.0);
        gW2.assign(W2.size(), 0.0); gb2.assign(b2.size(), 0.0);
        mW1.assign(W1.size(), 0.0); mb1.assign(b1.size(), 0.0);
        mW2.assign(W2.size(), 0.0); mb2.assign(b2.size(), 0.0);
        vW1.assign(W1.size(), 0.0); vb1.assign(b1.size(), 0.0);
        vW2.assign(W2.size(), 0.0); vb2.assign(b2.size(), 0.0);
    }

    void copyWeightsFrom(const Mlp2& other) {
        W1 = other.W1; b1 = other.b1; W2 = other.W2; b2 = other.b2;
    }

    void polyakUpdateFrom(const Mlp2& src, double tau) {
        const double keep = 1.0 - tau;
        for (size_t i = 0; i < W1.size(); ++i) W1[i] = keep * W1[i] + tau * src.W1[i];
        for (size_t i = 0; i < b1.size(); ++i) b1[i] = keep * b1[i] + tau * src.b1[i];
        for (size_t i = 0; i < W2.size(); ++i) W2[i] = keep * W2[i] + tau * src.W2[i];
        for (size_t i = 0; i < b2.size(); ++i) b2[i] = keep * b2[i] + tau * src.b2[i];
    }

    void zeroGrad() {
        std::fill(gW1.begin(), gW1.end(), 0.0);
        std::fill(gb1.begin(), gb1.end(), 0.0);
        std::fill(gW2.begin(), gW2.end(), 0.0);
        std::fill(gb2.begin(), gb2.end(), 0.0);
    }

    void resetAdam() {
        std::fill(mW1.begin(), mW1.end(), 0.0);
        std::fill(mb1.begin(), mb1.end(), 0.0);
        std::fill(mW2.begin(), mW2.end(), 0.0);
        std::fill(mb2.begin(), mb2.end(), 0.0);
        std::fill(vW1.begin(), vW1.end(), 0.0);
        std::fill(vb1.begin(), vb1.end(), 0.0);
        std::fill(vW2.begin(), vW2.end(), 0.0);
        std::fill(vb2.begin(), vb2.end(), 0.0);
        stepCount = 0;
    }

    void forward(const std::vector<double>& x, std::vector<double>& h, std::vector<double>& y) const {
        h.resize(hidDim);
        for (int i = 0; i < hidDim; ++i) {
            double s = b1[i];
            const double* row = &W1[static_cast<size_t>(i) * inDim];
            for (int j = 0; j < inDim; ++j) s += row[j] * x[j];
            h[i] = std::tanh(s);
        }
        y.resize(outDim);
        for (int o = 0; o < outDim; ++o) {
            double s = b2[o];
            const double* row = &W2[static_cast<size_t>(o) * hidDim];
            for (int i = 0; i < hidDim; ++i) s += row[i] * h[i];
            y[o] = tanhOut ? std::tanh(s) : s;
        }
    }

    // Backprop upstream dL/dy -> accumulates param grads (if accumParams) and returns dL/dx
    void backward(const std::vector<double>& x, const std::vector<double>& h, const std::vector<double>& y,
                  const std::vector<double>& dY, std::vector<double>& dX, bool accumParams) {
        std::vector<double> dZ2(outDim, 0.0);
        for (int o = 0; o < outDim; ++o) {
            dZ2[o] = tanhOut ? dY[o] * (1.0 - y[o] * y[o]) : dY[o];
        }
        std::vector<double> dH(hidDim, 0.0);
        for (int o = 0; o < outDim; ++o) {
            const double g = dZ2[o];
            if (accumParams) gb2[o] += g;
            double* gwRow = &gW2[static_cast<size_t>(o) * hidDim];
            const double* wRow = &W2[static_cast<size_t>(o) * hidDim];
            for (int i = 0; i < hidDim; ++i) {
                if (accumParams) gwRow[i] += g * h[i];
                dH[i] += g * wRow[i];
            }
        }
        dX.assign(inDim, 0.0);
        for (int i = 0; i < hidDim; ++i) {
            const double dz1 = dH[i] * (1.0 - h[i] * h[i]);
            if (accumParams) gb1[i] += dz1;
            double* gwRow = &gW1[static_cast<size_t>(i) * inDim];
            const double* wRow = &W1[static_cast<size_t>(i) * inDim];
            for (int j = 0; j < inDim; ++j) {
                if (accumParams) gwRow[j] += dz1 * x[j];
                dX[j] += dz1 * wRow[j];
            }
        }
    }

    double adamStep(double lr, double gradClip, double sign = -1.0) {
        // sign = -1.0 minimizes loss; sign = +1.0 maximizes objective
        double norm2 = 0.0;
        for (double g : gW1) norm2 += g * g;
        for (double g : gb1) norm2 += g * g;
        for (double g : gW2) norm2 += g * g;
        for (double g : gb2) norm2 += g * g;
        const double gNorm = std::sqrt(norm2);
        const double clipScale = (gradClip > 0.0 && gNorm > gradClip) ? (gradClip / gNorm) : 1.0;

        ++stepCount;
        const double b1c = 0.9, b2c = 0.999, eps = 1e-8;
        const double bc1 = 1.0 - std::pow(b1c, static_cast<double>(stepCount));
        const double bc2 = 1.0 - std::pow(b2c, static_cast<double>(stepCount));
        auto upd = [&](std::vector<double>& w, const std::vector<double>& g,
                       std::vector<double>& m, std::vector<double>& v) {
            for (size_t i = 0; i < w.size(); ++i) {
                const double gi = g[i] * clipScale;
                m[i] = b1c * m[i] + (1.0 - b1c) * gi;
                v[i] = b2c * v[i] + (1.0 - b2c) * gi * gi;
                w[i] += sign * lr * (m[i] / bc1) / (std::sqrt(v[i] / bc2) + eps);
            }
        };
        upd(W1, gW1, mW1, vW1);
        upd(b1, gb1, mb1, vb1);
        upd(W2, gW2, mW2, vW2);
        upd(b2, gb2, mb2, vb2);
        return gNorm;
    }
};

struct ShacRewardModel {
    ev::Persistent fn;
    std::shared_ptr<CompiledJsAd> ad;
    int numParams = 2;
    int nx = 0, nu = 0;

    ShacRewardModel(Value f, int stateDim, int ctrlDim) : fn(f), nx(stateDim), nu(ctrlDim) {
        Value lenV = ev::getProperty(fn.get(), "length");
        numParams = ev::isNumber(lenV) ? static_cast<int>(ev::toDouble(lenV)) : 2;
        JsAdOptions opts;
        opts.paramKinds = (numParams >= 3)
            ? std::vector<JsParamKind>{JsParamKind::Float64Array, JsParamKind::Float64Array, JsParamKind::ScalarF64}
            : std::vector<JsParamKind>{JsParamKind::Float64Array, JsParamKind::Float64Array};
        opts.compileHvp = false;
        opts.nanSafe = true;
        std::string err;
        auto c = tryCompileJsAdFunction(f, opts, err);
        if (c && c->ok && !c->isVectorOutput) ad = std::move(c);
    }

    bool call(const std::vector<double>& x, const std::vector<double>& u, int t, double& out) const {
        if (ad) {
            uint64_t a[3] = {
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(x.data())),
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(u.data())),
                std::bit_cast<uint64_t>(static_cast<double>(t)),
            };
            int32_t l[3] = {nx, nu, 0};
            out = ad->evalPrimal(a, l);
            return std::isfinite(out);
        }
        ev::Persistent xJ(makeF64ArrayVal(x)), uJ(makeF64ArrayVal(u));
        Value a[3] = {xJ.get(), uJ.get(), ev::fromDouble(t)};
        auto r = ev::call(fn.get(), ev::undefined(), a);
        if (r.thrown || !ev::isNumber(r.value)) return false;
        out = ev::toDouble(r.value);
        return std::isfinite(out);
    }

    bool grad(const std::vector<double>& x, const std::vector<double>& u, int t,
              std::vector<double>& rx, std::vector<double>& ru) const {
        rx.assign(nx, 0.0);
        ru.assign(nu, 0.0);
        if (ad && ad->vjpThunk.is_valid()) {
            uint64_t a[3] = {
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(x.data())),
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(u.data())),
                std::bit_cast<uint64_t>(static_cast<double>(t)),
            };
            int32_t l[3] = {nx, nu, 0};
            double dummyT = 0.0;
            void* g[3] = {rx.data(), ru.data(), &dummyT};
            ad->evalVjp(a, l, 1.0, g);
            return true;
        }
        const double eps = 1e-4;
        for (int i = 0; i < nx; ++i) {
            auto xp = x, xm = x; xp[i] += eps; xm[i] -= eps;
            double rp = 0.0, rm = 0.0;
            if (!call(xp, u, t, rp) || !call(xm, u, t, rm)) return false;
            rx[i] = (rp - rm) / (2.0 * eps);
        }
        for (int i = 0; i < nu; ++i) {
            auto up = u, um = u; up[i] += eps; um[i] -= eps;
            double rp = 0.0, rm = 0.0;
            if (!call(x, up, t, rp) || !call(x, um, t, rm)) return false;
            ru[i] = (rp - rm) / (2.0 * eps);
        }
        return true;
    }
};

void readShacState(World& world, const std::vector<uint32_t>& bodyIds, std::vector<double>& xOut) {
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

void splitActionToWrench(const std::vector<double>& u, int B, ShacCtrlMode mode,
                         std::vector<float>& fOut, std::vector<float>& tOut) {
    fOut.assign(static_cast<size_t>(B * 3), 0.0f);
    tOut.assign(static_cast<size_t>(B * 3), 0.0f);
    if (mode == ShacCtrlMode::Force) {
        for (int k = 0; k < B * 3; ++k) fOut[k] = static_cast<float>(u[k]);
    } else if (mode == ShacCtrlMode::Torque) {
        for (int k = 0; k < B * 3; ++k) tOut[k] = static_cast<float>(u[k]);
    } else {
        for (int b = 0; b < B; ++b) {
            for (int k = 0; k < 3; ++k) fOut[b * 3 + k] = static_cast<float>(u[b * 6 + k]);
            for (int k = 0; k < 3; ++k) tOut[b * 3 + k] = static_cast<float>(u[b * 6 + 3 + k]);
        }
    }
}

struct MotionRestoreGuard {
    World& world;
    std::vector<std::uint8_t> savedSnap;
    bool active = false;

    explicit MotionRestoreGuard(World& w) : world(w) {
        active = world.takeWorldSnapshot(savedSnap);
    }
    ~MotionRestoreGuard() {
        if (active && !savedSnap.empty()) {
            world.restoreWorldSnapshot(savedSnap.data(), savedSnap.size());
        }
    }
    void restoreNow() {
        if (active && !savedSnap.empty()) {
            world.restoreWorldSnapshot(savedSnap.data(), savedSnap.size());
            active = false;
        }
    }
    MotionRestoreGuard(const MotionRestoreGuard&) = delete;
    MotionRestoreGuard& operator=(const MotionRestoreGuard&) = delete;
};

Value exportMlpJs(const Mlp2& net) {
    auto toArr = [](const std::vector<double>& v) -> Value {
        ev::Persistent a(ev::makeArray(static_cast<uint32_t>(v.size())));
        for (size_t i = 0; i < v.size(); ++i) {
            a.set(ev::setElement(a.get(), static_cast<uint32_t>(i), ev::fromDouble(v[i])));
        }
        return a.get();
    };
    ev::Persistent w1(toArr(net.W1)), b1(toArr(net.b1)), w2(toArr(net.W2)), b2(toArr(net.b2));
    ev::ObjectBuilder o;
    o.set("inDim", ev::fromDouble(net.inDim));
    o.set("hidDim", ev::fromDouble(net.hidDim));
    o.set("outDim", ev::fromDouble(net.outDim));
    o.set("W1", w1.get());
    o.set("b1", b1.get());
    o.set("W2", w2.get());
    o.set("b2", b2.get());
    return o.get();
}

bool parseMlpWeights(Value obj, const Mlp2& shape, const char* label,
                     std::vector<double>& w1, std::vector<double>& b1,
                     std::vector<double>& w2, std::vector<double>& b2,
                     std::string& err) {
    if (!ev::isObject(obj)) {
        err = std::string(label) + " must be an object";
        return false;
    }
    ev::Persistent op(obj);
    auto readField = [&](const char* key, size_t expected, std::vector<double>& dst) -> bool {
        Value v = ev::getProperty(op.get(), key);
        if (!ev::isObject(v)) {
            err = std::string(label) + "." + key + " must be an array";
            return false;
        }
        dst.clear();
        readDoubleVec(v, dst);
        if (dst.size() != expected) {
            err = std::string(label) + "." + key + " length mismatch (expected " +
                  std::to_string(expected) + ", got " + std::to_string(dst.size()) + ")";
            return false;
        }
        for (double x : dst) {
            if (!std::isfinite(x)) {
                err = std::string(label) + "." + key + " contains non-finite weight";
                return false;
            }
        }
        return true;
    };
    return readField("W1", shape.W1.size(), w1) &&
           readField("b1", shape.b1.size(), b1) &&
           readField("W2", shape.W2.size(), w2) &&
           readField("b2", shape.b2.size(), b2);
}

constexpr int kLook = 5;   // updates, in train(), from one look at how a whole episode goes to the next

struct ShacState {
    ev::Persistent worldJs;
    std::vector<uint32_t> bodyIds;
    ShacCtrlMode mode = ShacCtrlMode::Force;
    ShacRewardModel reward;
    Mlp2 actor, critic, targetCritic;
    int horizon = 16;
    float dt = 1.0f / 60.0f;
    int substeps = 2;
    float kktReg = 1e-5f;
    double actionScale = 15.0;
    double gamma = 0.99;
    double tdLambda = 0.95;
    double actorLr = 3e-3;
    double criticLr = 5e-3;
    double polyak = 0.05;
    double gradClip = 5.0;
    int criticIters = 4;
    // Each update's window starts where the last one ended (SHAC's short windows along one long
    // trajectory), so the critic sees, and the actor learns from, the states it leads to. An episode
    // starts from the live world and ends after `episodeLength` steps or a non-finite state.
    int episodeLength = 64;
    int episodeStep = 0;
    std::vector<std::uint8_t> carried;

    ShacState(Value wJs, std::vector<uint32_t> ids, ShacCtrlMode m, Value rewFn,
              int nx, int nu, int hid, uint64_t seed)
        : worldJs(wJs), bodyIds(std::move(ids)), mode(m), reward(rewFn, nx, nu) {
        TinyRng rng(seed);
        actor.init(nx, hid, nu, true, rng, 0.25);
        critic.init(nx, hid, 1, false, rng, 0.1);
        targetCritic.init(nx, hid, 1, false, rng, 0.1);
        targetCritic.copyWeightsFrom(critic);
    }

    World* getWorld() const {
        auto* hw = static_cast<dynamics_detail::HostDynamicsWorld*>(
            dynamics_detail::g_dynamicsWorldClass.unwrap(worldJs.get()));
        return hw ? dynamics_detail::worldOf(hw->worldId) : nullptr;
    }

    bool runOneShacStep(double& outEpReward, double& outActorGradNorm,
                        double& outCriticLoss, double& outTermVal, std::string& err) {
        World* wPtr = getWorld();
        if (!wPtr) { err = "dynamics world is no longer alive"; return false; }
        World& world = *wPtr;
        const int B = static_cast<int>(bodyIds.size());
        const int nx = actor.inDim;
        const int nu = actor.outDim;
        const int H = horizon;

        MotionRestoreGuard guard(world);
        const bool hasCarried = !carried.empty();
        if (hasCarried) world.restoreWorldSnapshot(carried.data(), carried.size());
        const int t0 = hasCarried ? episodeStep : 0;
        if (!hasCarried) episodeStep = 0;

        std::vector<std::vector<double>> X(H + 1), Hact(H), Yact(H), U(H);
        std::vector<double> R(H, 0.0);
        std::vector<World::DiffStepPtr> recs;
        recs.reserve(H);

        readShacState(world, bodyIds, X[0]);
        std::vector<float> fBuf, tBuf;
        std::vector<float> pOut(B * 3), qOut(B * 4), vOut(B * 3), aOut(B * 3);

        double epReward = 0.0;
        for (int t = 0; t < H; ++t) {
            actor.forward(X[t], Hact[t], Yact[t]);
            U[t].resize(nu);
            for (int i = 0; i < nu; ++i) U[t][i] = actionScale * Yact[t][i];

            if (!reward.call(X[t], U[t], t0 + t, R[t])) {
                carried.clear();
                episodeStep = 0;
                err = "reward callback failed or returned non-finite";
                return false;
            }
            epReward += R[t];

            splitActionToWrench(U[t], B, mode, fBuf, tBuf);
            const float* fPtr = (mode != ShacCtrlMode::Torque) ? fBuf.data() : nullptr;
            const float* tPtr = (mode != ShacCtrlMode::Force) ? tBuf.data() : nullptr;
            auto rec = world.diffCaptureStep(bodyIds.data(), static_cast<size_t>(B),
                                             dt, substeps, fPtr, tPtr,
                                             pOut.data(), qOut.data(), vOut.data(), aOut.data(), nullptr);
            recs.push_back(std::move(rec));
            X[t + 1].assign(nx, 0.0);
            for (int b = 0; b < B; ++b) {
                const int o = b * 13;
                for (int k = 0; k < 3; ++k) X[t + 1][o + k] = pOut[b * 3 + k];
                for (int k = 0; k < 4; ++k) X[t + 1][o + 3 + k] = qOut[b * 4 + k];
                for (int k = 0; k < 3; ++k) X[t + 1][o + 7 + k] = vOut[b * 3 + k];
                for (int k = 0; k < 3; ++k) X[t + 1][o + 10 + k] = aOut[b * 3 + k];
            }
        }
        // Carry the window's end state into the next update, unless the episode is over; then
        // put the live world back as it was.
        bool finite = true;
        for (double v : X[H]) finite = finite && std::isfinite(v);
        episodeStep = t0 + H;
        if (finite && episodeStep < episodeLength) world.takeWorldSnapshot(carried);
        else { carried.clear(); episodeStep = 0; }
        guard.restoreNow();

        // Terminal value bootstrap via target critic
        std::vector<double> hTerm, yTerm, dXTerm;
        targetCritic.forward(X[H], hTerm, yTerm);
        outTermVal = yTerm[0];
        const double gammaH = std::pow(gamma, static_cast<double>(H));
        targetCritic.backward(X[H], hTerm, yTerm, {gammaH}, dXTerm, false);

        // Reverse-mode exact policy gradient sweep through Box3D diffBackwardStep
        actor.zeroGrad();
        std::vector<double> lambdaX = dXTerm;
        std::vector<World::DiffBodyGrad> bGrads(B);

        for (int t = H - 1; t >= 0; --t) {
            for (int b = 0; b < B; ++b) {
                const int o = b * 13;
                for (int k = 0; k < 3; ++k) bGrads[b].dPos[k] = static_cast<float>(lambdaX[o + k]);
                for (int k = 0; k < 4; ++k) bGrads[b].dQuat[k] = static_cast<float>(lambdaX[o + 3 + k]);
                for (int k = 0; k < 3; ++k) bGrads[b].dLinVel[k] = static_cast<float>(lambdaX[o + 7 + k]);
                for (int k = 0; k < 3; ++k) bGrads[b].dAngVel[k] = static_cast<float>(lambdaX[o + 10 + k]);
            }
            std::vector<float> dForce(B * 3), dTorque(B * 3);   // (it adds to what is in them)
            World::diffBackwardStep(*recs[t], kktReg, bGrads.data(),
                                    mode != ShacCtrlMode::Torque ? dForce.data() : nullptr,
                                    mode != ShacCtrlMode::Force ? dTorque.data() : nullptr);

            std::vector<double> rx, ru;
            if (!reward.grad(X[t], U[t], t0 + t, rx, ru)) {
                err = "reward gradient evaluation failed";
                return false;
            }
            const double gammaT = std::pow(gamma, static_cast<double>(t));

            // dJ/du_t = gamma^t * dR/du_t + B_t^T * lambda_{t+1}
            std::vector<double> dU(nu, 0.0);
            for (int i = 0; i < nu; ++i) dU[i] = gammaT * ru[i];
            if (mode == ShacCtrlMode::Force) {
                for (int i = 0; i < B * 3; ++i) dU[i] += static_cast<double>(dForce[i]);
            } else if (mode == ShacCtrlMode::Torque) {
                for (int i = 0; i < B * 3; ++i) dU[i] += static_cast<double>(dTorque[i]);
            } else {
                for (int b = 0; b < B; ++b) {
                    for (int k = 0; k < 3; ++k) dU[b * 6 + k] += static_cast<double>(dForce[b * 3 + k]);
                    for (int k = 0; k < 3; ++k) dU[b * 6 + 3 + k] += static_cast<double>(dTorque[b * 3 + k]);
                }
            }

            // Backprop dJ/du_t through actor u_t = actionScale * pi(x_t)
            std::vector<double> dY(nu);
            for (int i = 0; i < nu; ++i) dY[i] = dU[i] * actionScale;
            std::vector<double> dXAct;
            actor.backward(X[t], Hact[t], Yact[t], dY, dXAct, true);

            // lambda_t = gamma^t * dR/dx_t + A_t^T * lambda_{t+1} + dXAct
            lambdaX.assign(nx, 0.0);
            for (int b = 0; b < B; ++b) {
                const int o = b * 13;
                for (int k = 0; k < 3; ++k) lambdaX[o + k] = bGrads[b].dPos[k];
                for (int k = 0; k < 4; ++k) lambdaX[o + 3 + k] = bGrads[b].dQuat[k];
                for (int k = 0; k < 3; ++k) lambdaX[o + 7 + k] = bGrads[b].dLinVel[k];
                for (int k = 0; k < 3; ++k) lambdaX[o + 10 + k] = bGrads[b].dAngVel[k];
            }
            for (int i = 0; i < nx; ++i) lambdaX[i] += gammaT * rx[i] + dXAct[i];
        }

        // Ascend actor parameters (sign = +1.0 maximizes expected return)
        outActorGradNorm = actor.adamStep(actorLr, gradClip, +1.0);

        // Compute TD(lambda) targets for critic
        std::vector<double> vTarget(H + 1, 0.0);
        for (int t = 0; t <= H; ++t) {
            std::vector<double> hc, yc;
            targetCritic.forward(X[t], hc, yc);
            vTarget[t] = yc[0];
        }
        std::vector<double> tdTargets(H, 0.0);
        double gLam = vTarget[H];
        for (int t = H - 1; t >= 0; --t) {
            const double td1 = R[t] + gamma * vTarget[t + 1];
            gLam = (1.0 - tdLambda) * td1 + tdLambda * (R[t] + gamma * gLam);
            tdTargets[t] = gLam;
        }

        // Fit critic V_phi(x_t) -> tdTargets[t]
        double cLoss = 0.0;
        for (int ci = 0; ci < criticIters; ++ci) {
            critic.zeroGrad();
            cLoss = 0.0;
            for (int t = 0; t < H; ++t) {
                std::vector<double> hc, yc, dXc;
                critic.forward(X[t], hc, yc);
                const double diff = yc[0] - tdTargets[t];
                cLoss += 0.5 * diff * diff;
                critic.backward(X[t], hc, yc, {diff / static_cast<double>(H)}, dXc, true);
            }
            cLoss /= static_cast<double>(H);
            critic.adamStep(criticLr, gradClip, -1.0);
        }
        targetCritic.polyakUpdateFrom(critic, polyak);

        outEpReward = epReward;
        outCriticLoss = cLoss;
        return true;
    }

    // `steps` steps by the actor from the live world, which is left as it was: what they come to,
    // and the state they end in.
    bool rollout(int steps, double& total, std::vector<double>& x, std::string& err) const {
        World* w = getWorld();
        if (!w) { err = "world destroyed"; return false; }
        const int B = static_cast<int>(bodyIds.size());
        const int nu = actor.outDim;
        MotionRestoreGuard guard(*w);
        std::vector<double> hid, y, u(static_cast<size_t>(nu));
        std::vector<float> fBuf, tBuf;
        std::vector<float> pOut(B * 3), qOut(B * 4), vOut(B * 3), aOut(B * 3);
        readShacState(*w, bodyIds, x);
        total = 0.0;
        for (int t = 0; t < steps; ++t) {
            actor.forward(x, hid, y);
            for (int i = 0; i < nu; ++i) u[i] = actionScale * y[i];
            double rt = 0.0;
            if (!reward.call(x, u, t, rt)) { err = "reward callback failed or returned non-finite"; return false; }
            total += rt;
            splitActionToWrench(u, B, mode, fBuf, tBuf);
            const float* fPtr = (mode != ShacCtrlMode::Torque) ? fBuf.data() : nullptr;
            const float* tPtr = (mode != ShacCtrlMode::Force) ? tBuf.data() : nullptr;
            w->diffCaptureStep(bodyIds.data(), static_cast<size_t>(B), dt, substeps,
                               fPtr, tPtr, pOut.data(), qOut.data(), vOut.data(), aOut.data(), nullptr);
            for (int b = 0; b < B; ++b) {
                const int o = b * 13;
                for (int k = 0; k < 3; ++k) x[o + k] = pOut[b * 3 + k];
                for (int k = 0; k < 4; ++k) x[o + 3 + k] = qOut[b * 4 + k];
                for (int k = 0; k < 3; ++k) x[o + 7 + k] = vOut[b * 3 + k];
                for (int k = 0; k < 3; ++k) x[o + 10 + k] = aOut[b * 3 + k];
            }
        }
        return true;
    }
};

bool readBodyIdsShac(Value v, std::vector<uint32_t>& out) {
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
        Value el = ev::getElement(arr.get(), i);
        if (!ev::isNumber(el)) return false;
        out.push_back(dynamics_detail::rawId(static_cast<int32_t>(ev::toDouble(el))));
    }
    return !out.empty();
}

}  // namespace

Value js_probCreateShacTrainer(Value, std::span<const Value> args) {
    if (args.size() < 3 || !ev::isFunction(args[2])) {
        return ev::throwTypeError("bro.prob.createShacTrainer: expects (world, bodyIds, rewardFn, opts?)");
    }
    auto* hw = static_cast<dynamics_detail::HostDynamicsWorld*>(
        dynamics_detail::g_dynamicsWorldClass.unwrap(args[0]));
    if (!hw || !dynamics_detail::worldOf(hw->worldId)) {
        return ev::throwTypeError("bro.prob.createShacTrainer: invalid dynamics world");
    }
    std::vector<uint32_t> bodyIds;
    if (!readBodyIdsShac(args[1], bodyIds)) {
        return ev::throwTypeError("bro.prob.createShacTrainer: invalid bodyIds");
    }

    int horizon = 16, substeps = 2, hiddenSize = 32, criticIters = 4, episodeLength = 0;
    float dt = 1.0f / 60.0f, kktReg = 1e-5f;
    double actionScale = 15.0, gamma = 0.99, tdLambda = 0.95;
    double actorLr = 3e-3, criticLr = 5e-3, polyak = 0.05, gradClip = 5.0;
    uint64_t seed = 42;
    ShacCtrlMode mode = ShacCtrlMode::Force;

    if (args.size() >= 4 && ev::isObject(args[3])) {
        ev::Persistent o(args[3]);
        auto ri = [&](const char* k, int& dst, int lo, int hi) {
            Value v = ev::getProperty(o.get(), k);
            if (ev::isNumber(v)) dst = std::clamp(static_cast<int>(ev::toDouble(v)), lo, hi);
        };
        auto rd = [&](const char* k, double& dst) {
            Value v = ev::getProperty(o.get(), k);
            if (ev::isNumber(v)) dst = ev::toDouble(v);
        };
        ri("horizon", horizon, 1, 256);
        ri("substeps", substeps, 1, 16);
        ri("hiddenSize", hiddenSize, 4, 256);
        ri("criticIters", criticIters, 1, 32);
        ri("episodeLength", episodeLength, 1, 100000);
        double dtd = dt, regd = kktReg, sd = static_cast<double>(seed);
        rd("dt", dtd); dt = static_cast<float>(std::max(1e-4, dtd));
        rd("reg", regd); kktReg = static_cast<float>(std::max(1e-9, regd));
        rd("actionScale", actionScale);
        rd("gamma", gamma);
        rd("tdLambda", tdLambda);
        rd("actorLr", actorLr);
        rd("criticLr", criticLr);
        rd("polyak", polyak);
        rd("gradClip", gradClip);
        rd("seed", sd); seed = static_cast<uint64_t>(std::max(1.0, sd));
        Value mv = ev::getProperty(o.get(), "controlMode");
        if (ev::isString(mv)) {
            const std::string s = ev::toUtf8(mv);
            if (s == "torque") mode = ShacCtrlMode::Torque;
            else if (s == "wrench") mode = ShacCtrlMode::Wrench;
        }
    }

    const int B = static_cast<int>(bodyIds.size());
    const int nx = 13 * B;
    const int nu = (mode == ShacCtrlMode::Wrench ? 6 : 3) * B;

    auto st = std::make_shared<ShacState>(args[0], std::move(bodyIds), mode, args[2], nx, nu, hiddenSize, seed);
    st->horizon = horizon;
    st->dt = dt;
    st->substeps = substeps;
    st->kktReg = kktReg;
    st->actionScale = actionScale;
    st->gamma = gamma;
    st->tdLambda = tdLambda;
    st->actorLr = actorLr;
    st->criticLr = criticLr;
    st->polyak = polyak;
    st->gradClip = gradClip;
    st->criticIters = criticIters;
    st->episodeLength = episodeLength > 0 ? episodeLength : 4 * horizon;

    ev::ObjectBuilder h;
    h.set("horizon", ev::fromDouble(horizon));
    h.set("stateDim", ev::fromDouble(nx));
    h.set("controlDim", ev::fromDouble(nu));
    h.set("usedJitReward", ev::fromBool(st->reward.ad != nullptr));

    h.set("trainStep", ev::makeFunction([st](Value, std::span<const Value>) -> Value {
        double epR = 0, gNorm = 0, cLoss = 0, termV = 0;
        std::string err;
        if (!st->runOneShacStep(epR, gNorm, cLoss, termV, err)) {
            return ev::throwError("ShacTrainer.trainStep: " + err);
        }
        ev::ObjectBuilder o;
        o.set("episodeReward", ev::fromDouble(epR));
        o.set("actorGradNorm", ev::fromDouble(gNorm));
        o.set("criticLoss", ev::fromDouble(cLoss));
        o.set("terminalValue", ev::fromDouble(termV));
        return o.get();
    }, 0));

    h.set("train", ev::makeFunction([st](Value, std::span<const Value> a) -> Value {
        const int updates = (!a.empty() && ev::isNumber(a[0])) ? std::clamp(static_cast<int>(ev::toDouble(a[0])), 1, 5000) : 50;
        // It gets worse at times on its way to better: what is kept is the actor that did best over a whole episode.
        double first = 0.0, best = 0.0;
        std::vector<double> end;
        std::string err;
        if (!st->rollout(st->episodeLength, first, end, err)) return ev::throwError("ShacTrainer.train: " + err);
        best = first;
        Mlp2 kept = st->actor;
        ev::Persistent hist(ev::makeArray(static_cast<uint32_t>(updates)));
        for (int i = 0; i < updates; ++i) {
            double epR = 0, gNorm = 0, cLoss = 0, termV = 0;
            if (!st->runOneShacStep(epR, gNorm, cLoss, termV, err)) {
                return ev::throwError("ShacTrainer.train: " + err);
            }
            hist.set(ev::setElement(hist.get(), static_cast<uint32_t>(i), ev::fromDouble(epR)));
            if ((i + 1) % kLook != 0 && i + 1 < updates) continue;
            double now = 0.0;
            if (!st->rollout(st->episodeLength, now, end, err)) return ev::throwError("ShacTrainer.train: " + err);
            if (now > best) { best = now; kept = st->actor; }
        }
        st->actor = std::move(kept);
        st->carried.clear();
        st->episodeStep = 0;
        ev::ObjectBuilder o;
        o.set("initialReward", ev::fromDouble(first));
        o.set("finalReward", ev::fromDouble(best));
        o.set("updates", ev::fromDouble(updates));
        o.set("history", hist.get());
        return o.get();
    }, 1));

    h.set("act", ev::makeFunction([st](Value, std::span<const Value> a) -> Value {
        std::vector<double> x;
        if (!a.empty() && ev::isObject(a[0])) {
            readDoubleVec(a[0], x);
            if (static_cast<int>(x.size()) != st->actor.inDim) {
                return ev::throwRangeError("ShacTrainer.act: state length mismatch");
            }
        } else {
            World* w = st->getWorld();
            if (!w) return ev::throwError("ShacTrainer.act: world destroyed");
            readShacState(*w, st->bodyIds, x);
        }
        std::vector<double> hid, y;
        st->actor.forward(x, hid, y);
        for (double& v : y) v *= st->actionScale;
        return makeF64ArrayVal(y);
    }, 1));

    h.set("value", ev::makeFunction([st](Value, std::span<const Value> a) -> Value {
        std::vector<double> x;
        if (!a.empty() && ev::isObject(a[0])) {
            readDoubleVec(a[0], x);
            if (static_cast<int>(x.size()) != st->critic.inDim) {
                return ev::throwRangeError("ShacTrainer.value: state length mismatch");
            }
        } else {
            World* w = st->getWorld();
            if (!w) return ev::throwError("ShacTrainer.value: world destroyed");
            readShacState(*w, st->bodyIds, x);
        }
        std::vector<double> hid, y;
        st->critic.forward(x, hid, y);
        return ev::fromDouble(y[0]);
    }, 1));

    h.set("evalRollout", ev::makeFunction([st](Value, std::span<const Value> a) -> Value {
        const int steps = (!a.empty() && ev::isNumber(a[0])) ? std::clamp(static_cast<int>(ev::toDouble(a[0])), 1, 2000) : st->horizon;
        double totalR = 0.0;
        std::vector<double> x;
        std::string err;
        if (!st->rollout(steps, totalR, x, err)) return ev::throwError("ShacTrainer.evalRollout: " + err);
        ev::ObjectBuilder o;
        o.set("totalReward", ev::fromDouble(totalR));
        o.set("steps", ev::fromDouble(steps));
        o.set("finalState", makeF64ArrayVal(x));
        return o.get();
    }, 1));

    h.set("exportPolicy", ev::makeFunction([st](Value, std::span<const Value>) -> Value {
        ev::Persistent actorJ(exportMlpJs(st->actor));
        ev::Persistent criticJ(exportMlpJs(st->critic));
        ev::Persistent targetCriticJ(exportMlpJs(st->targetCritic));
        ev::ObjectBuilder o;
        o.set("stateDim", ev::fromDouble(st->actor.inDim));
        o.set("controlDim", ev::fromDouble(st->actor.outDim));
        o.set("hiddenSize", ev::fromDouble(st->actor.hidDim));
        o.set("actionScale", ev::fromDouble(st->actionScale));
        o.set("actor", actorJ.get());
        o.set("critic", criticJ.get());
        o.set("targetCritic", targetCriticJ.get());
        return o.get();
    }, 0));

    h.set("loadPolicy", ev::makeFunction([st](Value, std::span<const Value> a) -> Value {
        if (a.empty() || !ev::isObject(a[0])) {
            return ev::throwTypeError("ShacTrainer.loadPolicy: expects policy object");
        }
        ev::Persistent pol(a[0]);
        std::vector<double> aW1, ab1, aW2, ab2;
        std::vector<double> cW1, cb1, cW2, cb2;
        std::vector<double> tW1, tb1, tW2, tb2;
        std::string err;
        if (!parseMlpWeights(ev::getProperty(pol.get(), "actor"), st->actor, "actor", aW1, ab1, aW2, ab2, err)) {
            return ev::throwRangeError("ShacTrainer.loadPolicy: " + err);
        }
        Value cVal = ev::getProperty(pol.get(), "critic");
        const bool hasCritic = !ev::isUndefined(cVal) && !ev::isNull(cVal);
        if (hasCritic && !parseMlpWeights(cVal, st->critic, "critic", cW1, cb1, cW2, cb2, err)) {
            return ev::throwRangeError("ShacTrainer.loadPolicy: " + err);
        }
        Value tcVal = ev::getProperty(pol.get(), "targetCritic");
        const bool hasTarget = !ev::isUndefined(tcVal) && !ev::isNull(tcVal);
        if (hasTarget && !parseMlpWeights(tcVal, st->targetCritic, "targetCritic", tW1, tb1, tW2, tb2, err)) {
            return ev::throwRangeError("ShacTrainer.loadPolicy: " + err);
        }
        Value scVal = ev::getProperty(pol.get(), "actionScale");
        double newScale = st->actionScale;
        if (ev::isNumber(scVal)) {
            newScale = ev::toDouble(scVal);
            if (!std::isfinite(newScale) || newScale <= 0.0) {
                return ev::throwRangeError("ShacTrainer.loadPolicy: actionScale must be finite and > 0");
            }
        }
        // Atomic commit after all validation succeeds
        st->actor.W1 = std::move(aW1); st->actor.b1 = std::move(ab1);
        st->actor.W2 = std::move(aW2); st->actor.b2 = std::move(ab2);
        st->actor.resetAdam();
        if (hasCritic) {
            st->critic.W1 = std::move(cW1); st->critic.b1 = std::move(cb1);
            st->critic.W2 = std::move(cW2); st->critic.b2 = std::move(cb2);
            st->critic.resetAdam();
            if (!hasTarget) st->targetCritic.copyWeightsFrom(st->critic);
        }
        if (hasTarget) {
            st->targetCritic.W1 = std::move(tW1); st->targetCritic.b1 = std::move(tb1);
            st->targetCritic.W2 = std::move(tW2); st->targetCritic.b2 = std::move(tb2);
            st->targetCritic.resetAdam();
        }
        st->actionScale = newScale;
        st->carried.clear();
        st->episodeStep = 0;
        return ev::fromBool(true);
    }, 1));

    return h.get();
}

}  // namespace bro::bronze_host::prob_detail
