// Differentiable 3D Spatial Audio Propagation (`tape.spatializeAudio`):
// Inverse-distance rolloff, Interaural Level Difference (ILD), fractional-delay
// propagation + Woodworth Interaural Time Difference (ITD), and distance-dependent
// 1-pole air absorption lowpass with exact analytical reverse-mode VJP into
// `monoWave`, `sourcePos`, `listenerPos`, and `listenerRight`.
// Bridges `stepDynamics` (Box3D) + `synthGraph` (Brass MIR AD) -> stereo acoustics.

#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

std::vector<float> readF32Host(const brotensor::Tensor& t) {
    brotensor::Tensor cpu = (t.device == brotensor::Device::CPU && t.dtype == brotensor::Dtype::FP32)
        ? t
        : (t.dtype == brotensor::Dtype::FP32 ? t.to(brotensor::Device::CPU)
                                             : [&] {
                                                   brotensor::Tensor c = t.to(brotensor::Device::CPU);
                                                   brotensor::Tensor f = brotensor::Tensor::zeros(c.rows, c.cols, brotensor::Dtype::FP32);
                                                   brotensor::cast(c, f, brotensor::Dtype::FP32);
                                                   return f;
                                               }());
    const size_t n = static_cast<size_t>(cpu.rows) * static_cast<size_t>(cpu.cols);
    std::vector<float> out(n);
    if (n > 0) std::memcpy(out.data(), cpu.data, n * sizeof(float));
    return out;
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

    const double sr = std::max(1000.0, readOptDouble(optsVal, "sampleRate", 48000.0));
    const double speedOfSound = std::max(50.0, readOptDouble(optsVal, "speedOfSound", 343.0));
    const double headRadius = std::max(0.0, readOptDouble(optsVal, "headRadius", 0.0875));
    const double refDist = std::max(1e-3, readOptDouble(optsVal, "refDist", 1.0));
    const double airAbsorp = std::max(0.0, readOptDouble(optsVal, "airAbsorp", 0.08));
    const double ildStrength = std::clamp(readOptDouble(optsVal, "ildStrength", 0.8), 0.0, 0.99);
    const double epsR = 0.05;

    const std::vector<float> waveH = readF32Host(*waveT);
    const std::vector<float> srcH = readF32Host(*srcT);
    const std::vector<float> lisH = readF32Host(*lisT);
    std::array<double, 3> rRaw = {1.0, 0.0, 0.0};
    if (rightT) {
        auto rh = readF32Host(*rightT);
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

    // Distance-dependent 1-pole air absorption lowpass: y[n] = (1 - pole) * x_del[n] + pole * y[n-1]
    const double expAir = std::exp(-airAbsorp * dist);
    const double poleRaw = 1.0 - expAir;
    const double pole = std::clamp(poleRaw, 0.0, 0.92);
    const bool poleClamped = (poleRaw < 0.0 || poleRaw > 0.92);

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
        std::vector<float> waveH;
        std::vector<double> xDelL, xDelR, yLpL, yLpR;
    };

    auto sv = std::make_shared<SavedSpatial>();
    sv->dev = waveT->device;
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
    sv->waveH = waveH;
    sv->xDelL.resize(N); sv->xDelR.resize(N);
    sv->yLpL.resize(N); sv->yLpR.resize(N);

    auto readWave = [&](int idx) -> double {
        if (idx < 0 || idx >= N) return 0.0;
        return static_cast<double>(waveH[static_cast<size_t>(idx)]);
    };

    std::vector<float> stereoH(static_cast<size_t>(N * 2));
    std::vector<float> leftH(static_cast<size_t>(N));
    std::vector<float> rightH(static_cast<size_t>(N));

    double prevL = 0.0, prevR = 0.0;
    const double oneMinusPole = 1.0 - pole;
    for (int n = 0; n < N; ++n) {
        const double idxL = static_cast<double>(n) - tauL;
        const int iL = static_cast<int>(std::floor(idxL));
        const double fL = idxL - static_cast<double>(iL);
        const double xdL = (1.0 - fL) * readWave(iL) + fL * readWave(iL + 1);

        const double idxR = static_cast<double>(n) - tauR;
        const int iR = static_cast<int>(std::floor(idxR));
        const double fR = idxR - static_cast<double>(iR);
        const double xdR = (1.0 - fR) * readWave(iR) + fR * readWave(iR + 1);

        const double yL = oneMinusPole * xdL + pole * prevL;
        const double yR = oneMinusPole * xdR + pole * prevR;
        sv->xDelL[n] = xdL; sv->xDelR[n] = xdR;
        sv->yLpL[n] = yL; sv->yLpR[n] = yR;
        prevL = yL; prevR = yR;

        const float oL = static_cast<float>(gL * yL);
        const float oR = static_cast<float>(gR * yR);
        stereoH[static_cast<size_t>(n * 2 + 0)] = oL;
        stereoH[static_cast<size_t>(n * 2 + 1)] = oR;
        leftH[static_cast<size_t>(n)] = oL;
        rightH[static_cast<size_t>(n)] = oR;
    }

    brotensor::Tensor* stereoPtr = nullptr;
    brotensor::Tensor* leftPtr = nullptr;
    brotensor::Tensor* rightPtr = nullptr;
    ev::Persistent stereoJs(st->allocArenaOutput(sv->dev, N, 2, brotensor::Dtype::FP32, stereoPtr));
    ev::Persistent leftJs(st->allocArenaOutput(sv->dev, N, 1, brotensor::Dtype::FP32, leftPtr));
    ev::Persistent rightOutJs(st->allocArenaOutput(sv->dev, N, 1, brotensor::Dtype::FP32, rightPtr));
    if (!stereoPtr || !leftPtr || !rightPtr) return ev::undefined();
    stereoPtr->copy_from_host_raw(stereoH.data(), stereoH.size() * sizeof(float));
    leftPtr->copy_from_host_raw(leftH.data(), leftH.size() * sizeof(float));
    rightPtr->copy_from_host_raw(rightH.data(), rightH.size() * sizeof(float));

    sv->waveSlot = st->ensureSlot(args[0], waveT, false);
    sv->srcSlot = st->ensureSlot(args[1], srcT, false);
    sv->lisSlot = st->ensureSlot(args[2], lisT, false);
    if (rightT) sv->rightSlot = st->ensureSlot(rightJs, rightT, false);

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
        op.customBackward = [sv](DiffTapeState& tapeSt, const TapeOp&, std::string*) -> bool {
            const bool hS = tapeSt.slots[sv->stereoOutSlot].hasGrad;
            const bool hL = tapeSt.slots[sv->leftOutSlot].hasGrad;
            const bool hR = tapeSt.slots[sv->rightOutSlot].hasGrad;
            if (!hS && !hL && !hR) return true;

            const int N = sv->N;
            std::vector<double> dOutL(N, 0.0), dOutR(N, 0.0);
            if (hS) {
                auto gs = readF32Host(tapeSt.slots[sv->stereoOutSlot].grad);
                for (int n = 0; n < N; ++n) {
                    dOutL[n] += gs[static_cast<size_t>(n * 2 + 0)];
                    dOutR[n] += gs[static_cast<size_t>(n * 2 + 1)];
                }
            }
            if (hL) {
                auto gl = readF32Host(tapeSt.slots[sv->leftOutSlot].grad);
                for (int n = 0; n < N; ++n) dOutL[n] += gl[static_cast<size_t>(n)];
            }
            if (hR) {
                auto gr = readF32Host(tapeSt.slots[sv->rightOutSlot].grad);
                for (int n = 0; n < N; ++n) dOutR[n] += gr[static_cast<size_t>(n)];
            }

            double dGL = 0.0, dGR = 0.0, dPole = 0.0, dTauL = 0.0, dTauR = 0.0;
            std::vector<double> dWave(N, 0.0);

            auto readWave = [&](int idx) -> double {
                if (idx < 0 || idx >= N) return 0.0;
                return static_cast<double>(sv->waveH[static_cast<size_t>(idx)]);
            };

            const double oneMinusPole = 1.0 - sv->pole;
            double adjPrevL = 0.0, adjPrevR = 0.0;
            for (int n = N - 1; n >= 0; --n) {
                dGL += dOutL[n] * sv->yLpL[n];
                dGR += dOutR[n] * sv->yLpR[n];

                const double dyL = dOutL[n] * sv->gL + adjPrevL;
                const double dyR = dOutR[n] * sv->gR + adjPrevR;
                const double prevYL = (n > 0) ? sv->yLpL[n - 1] : 0.0;
                const double prevYR = (n > 0) ? sv->yLpR[n - 1] : 0.0;

                dPole += dyL * (prevYL - sv->xDelL[n]) + dyR * (prevYR - sv->xDelR[n]);
                adjPrevL = dyL * sv->pole;
                adjPrevR = dyR * sv->pole;

                const double dXdL = dyL * oneMinusPole;
                const double dXdR = dyR * oneMinusPole;

                // Fractional delay pullback: idx = n - tau, xd = (1 - f)*w[i] + f*w[i+1], df/dtau = -1
                const double idxL = static_cast<double>(n) - sv->tauL;
                const int iL = static_cast<int>(std::floor(idxL));
                const double fL = idxL - static_cast<double>(iL);
                if (iL >= 0 && iL < N) dWave[iL] += dXdL * (1.0 - fL);
                if (iL + 1 >= 0 && iL + 1 < N) dWave[iL + 1] += dXdL * fL;
                dTauL += dXdL * (readWave(iL) - readWave(iL + 1));

                const double idxR = static_cast<double>(n) - sv->tauR;
                const int iR = static_cast<int>(std::floor(idxR));
                const double fR = idxR - static_cast<double>(iR);
                if (iR >= 0 && iR < N) dWave[iR] += dXdR * (1.0 - fR);
                if (iR + 1 >= 0 && iR + 1 < N) dWave[iR + 1] += dXdR * fR;
                dTauR += dXdR * (readWave(iR) - readWave(iR + 1));
            }

            if (tapeSt.slots[sv->waveSlot].requiresGrad) {
                std::vector<float> dwF(N);
                for (int n = 0; n < N; ++n) dwF[n] = static_cast<float>(dWave[n]);
                tapeSt.accumulateGrad(sv->waveSlot,
                    brotensor::Tensor::from_host_on(sv->dev, dwF.data(), sv->waveRows, sv->waveCols));
            }

            // Chain rule into (dist, sinTheta) -> (dVec, rUnit) -> (srcPos, lisPos, rightVec)
            double dDist = 0.0, dSin = 0.0;
            // gL = gDist * panL, gR = gDist * panR
            const double dGDist = dGL * sv->panL + dGR * sv->panR;
            const double denom = sv->refDist + sv->dist;
            dDist += dGDist * (-sv->refDist / (denom * denom));
            // panL = sqrt(0.5*(1 - ild*sin)), d(panL)/dsin = -0.25 * ild / panL
            dSin += dGL * sv->gDist * (-0.25 * sv->ildStrength / sv->panL);
            dSin += dGR * sv->gDist * (0.25 * sv->ildStrength / sv->panR);

            // tauL = max(0, tauBase + 0.5*tauItd), tauR = max(0, tauBase - 0.5*tauItd)
            const double dTauLRaw = (sv->tauLRaw > 0.0) ? dTauL : 0.0;
            const double dTauRRaw = (sv->tauRRaw > 0.0) ? dTauR : 0.0;
            dDist += (dTauLRaw + dTauRRaw) * (sv->sr / sv->speedOfSound);
            dSin += 0.5 * (dTauLRaw - dTauRRaw) * (sv->headRadius * sv->sr / sv->speedOfSound);

            // pole = clamp(1 - exp(-airAbsorp * dist), 0, 0.92)
            if (!sv->poleClamped) {
                dDist += dPole * (sv->airAbsorp * sv->expAir);
            }

            const double dSinRaw = sv->sinClamped ? 0.0 : dSin;
            // sinRaw = dot(uVec, rUnit), uVec = dVec / dist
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

            if (tapeSt.slots[sv->srcSlot].requiresGrad) {
                float gs[3] = {static_cast<float>(dDVec[0]), static_cast<float>(dDVec[1]), static_cast<float>(dDVec[2])};
                tapeSt.accumulateGrad(sv->srcSlot,
                    brotensor::Tensor::from_host_on(sv->dev, gs, sv->srcRows, sv->srcCols));
            }
            if (tapeSt.slots[sv->lisSlot].requiresGrad) {
                float gl[3] = {static_cast<float>(-dDVec[0]), static_cast<float>(-dDVec[1]), static_cast<float>(-dDVec[2])};
                tapeSt.accumulateGrad(sv->lisSlot,
                    brotensor::Tensor::from_host_on(sv->dev, gl, sv->lisRows, sv->lisCols));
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
                tapeSt.accumulateGrad(sv->rightSlot,
                    brotensor::Tensor::from_host_on(sv->dev, gr, sv->rightRows, sv->rightCols));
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
