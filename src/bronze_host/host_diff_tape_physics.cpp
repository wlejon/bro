// Differentiable XPBD Soft/Rigid/Cloth + Smooth SDF-Contact Physics Solver
// (`DiffTape.physicsRollout`).
// Exact reverse-mode backpropagation through multi-substep XPBD distance
// constraint projection, smooth ground-plane & spherical-obstacle SDF contact
// with Coulomb friction, and semi-implicit Euler integration.
#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
};
inline float dot3(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// Smooth C-infinity softplus(x, beta) = log(1 + exp(beta * x)) / beta with exact derivative sigmoid(beta * x).
inline float softplus(float x, float beta) {
    float bx = beta * x;
    if (bx > 20.0f) return x;
    if (bx < -20.0f) return std::exp(bx) / beta;
    return std::log1p(std::exp(bx)) / beta;
}
inline float sigmoid(float z) {
    if (z >= 0.0f) { float e = std::exp(-z); return 1.0f / (1.0f + e); }
    float e = std::exp(z); return e / (1.0f + e);
}

struct PhysicsConfig {
    int steps = 1;
    int substeps = 2;
    int xpbdIters = 4;
    float dt = 0.02f;
    float damping = 0.05f;
    float groundY = -1e5f;
    bool hasGround = false;
    float contactBeta = 40.0f;
    float contactCompliance = 0.0f;
    float friction = 0.2f;
    Vec3 gravity = {0.0f, -9.81f, 0.0f};
};

struct ConstraintRec {
    int i = 0, j = 0;
    float restLen = 1.0f;
    float compliance = 0.0f;
};

struct XpbdIterSnap {
    std::vector<Vec3> xBefore; // positions before constraint sweep
};

struct SubstepSnap {
    std::vector<Vec3> xStart;
    std::vector<Vec3> vStart;
    std::vector<Vec3> xPred;
    std::vector<XpbdIterSnap> xpbdSnaps;
    std::vector<Vec3> xBeforeGround;
    std::vector<Vec3> xBeforeObs;
};

struct PhysicsOpData {
    PhysicsConfig cfg;
    int N = 0;
    int C = 0;
    int O = 0;
    int posSlot = -1;
    int velSlot = -1;
    int invMassSlot = -1;
    int forcesSlot = -1;
    int constraintsSlot = -1;
    int obstaclesSlot = -1;
    std::vector<SubstepSnap> tape;
};

void runPhysicsForward(PhysicsOpData& data,
                       const std::vector<float>& pos0H,
                       const std::vector<float>& vel0H,
                       const std::vector<float>& invMassH,
                       const std::vector<float>& forcesH,
                       const std::vector<float>& consH,
                       const std::vector<float>& obsH,
                       std::vector<float>& posOutH,
                       std::vector<float>& velOutH,
                       bool recordTape) {
    const int N = data.N, C = data.C, O = data.O;
    const auto& cfg = data.cfg;
    const int totalSubsteps = cfg.steps * cfg.substeps;
    const float h = cfg.dt / static_cast<float>(cfg.substeps);
    const float invH = 1.0f / h;
    const float invH2 = invH * invH;
    const float dampFactor = std::max(0.0f, 1.0f - cfg.damping * h);

    std::vector<Vec3> x(N), v(N), fExt(N);
    for (int i = 0; i < N; ++i) {
        x[i] = {pos0H[i * 3 + 0], pos0H[i * 3 + 1], pos0H[i * 3 + 2]};
        v[i] = {vel0H[i * 3 + 0], vel0H[i * 3 + 1], vel0H[i * 3 + 2]};
        if (!forcesH.empty()) fExt[i] = {forcesH[i * 3 + 0], forcesH[i * 3 + 1], forcesH[i * 3 + 2]};
    }
    std::vector<ConstraintRec> cons(C);
    for (int c = 0; c < C; ++c) {
        cons[c].i = static_cast<int>(std::lround(consH[c * 4 + 0]));
        cons[c].j = static_cast<int>(std::lround(consH[c * 4 + 1]));
        cons[c].restLen = consH[c * 4 + 2];
        cons[c].compliance = std::max(0.0f, consH[c * 4 + 3]);
    }

    if (recordTape) {
        data.tape.clear();
        data.tape.resize(totalSubsteps);
    }

    for (int s = 0; s < totalSubsteps; ++s) {
        SubstepSnap* snap = recordTape ? &data.tape[s] : nullptr;
        if (snap) {
            snap->xStart = x;
            snap->vStart = v;
        }
        std::vector<Vec3> xStart = x;

        // 1. Semi-implicit Euler prediction
        for (int i = 0; i < N; ++i) {
            float w = invMassH[i];
            if (w <= 0.0f) continue;
            Vec3 vp = v[i] * dampFactor + (cfg.gravity + fExt[i] * w) * h;
            x[i] = xStart[i] + vp * h;
        }
        if (snap) {
            snap->xPred = x;
            snap->xpbdSnaps.resize(cfg.xpbdIters);
        }

        // 2. XPBD distance constraint projection sweeps
        for (int it = 0; it < cfg.xpbdIters; ++it) {
            if (snap) snap->xpbdSnaps[it].xBefore = x;
            for (int c = 0; c < C; ++c) {
                int i = cons[c].i, j = cons[c].j;
                float wi = invMassH[i], wj = invMassH[j];
                float wSum = wi + wj + cons[c].compliance * invH2;
                if (wSum <= 1e-12f) continue;
                Vec3 d = x[i] - x[j];
                float L = std::sqrt(dot3(d, d) + 1e-10f);
                float err = L - cons[c].restLen;
                float dlam = -err / wSum;
                Vec3 n = d * (1.0f / L);
                x[i] += n * (wi * dlam);
                x[j] += n * (-wj * dlam);
            }
        }

        // 3. Smooth ground-plane SDF contact with Coulomb friction
        if (snap) snap->xBeforeGround = x;
        if (cfg.hasGround) {
            for (int i = 0; i < N; ++i) {
                if (invMassH[i] <= 0.0f) continue;
                float pen = softplus(cfg.groundY - x[i].y, cfg.contactBeta);
                float push = pen / (1.0f + cfg.contactCompliance * invH2);
                x[i].y += push;
                // Smooth Coulomb tangential friction proportional to contact penetration
                float fricScale = 1.0f / (1.0f + cfg.friction * push * cfg.contactBeta);
                float dx = x[i].x - xStart[i].x;
                float dz = x[i].z - xStart[i].z;
                x[i].x = xStart[i].x + dx * fricScale;
                x[i].z = xStart[i].z + dz * fricScale;
            }
        }

        // 4. Smooth spherical obstacle SDF contacts
        if (snap) snap->xBeforeObs = x;
        for (int o = 0; o < O; ++o) {
            Vec3 oc = {obsH[o * 4 + 0], obsH[o * 4 + 1], obsH[o * 4 + 2]};
            float r = obsH[o * 4 + 3];
            for (int i = 0; i < N; ++i) {
                if (invMassH[i] <= 0.0f) continue;
                Vec3 diff = x[i] - oc;
                float dist = std::sqrt(dot3(diff, diff) + 1e-8f);
                float pen = softplus(r - dist, cfg.contactBeta);
                float push = pen / (1.0f + cfg.contactCompliance * invH2);
                x[i] += diff * (push / dist);
            }
        }

        // 5. XPBD velocity update
        for (int i = 0; i < N; ++i) {
            if (invMassH[i] <= 0.0f) { v[i] = {}; continue; }
            v[i] = (x[i] - xStart[i]) * invH;
        }
    }

    posOutH.resize(static_cast<size_t>(N) * 3);
    velOutH.resize(static_cast<size_t>(N) * 3);
    for (int i = 0; i < N; ++i) {
        posOutH[i * 3 + 0] = x[i].x; posOutH[i * 3 + 1] = x[i].y; posOutH[i * 3 + 2] = x[i].z;
        velOutH[i * 3 + 0] = v[i].x; velOutH[i * 3 + 1] = v[i].y; velOutH[i * 3 + 2] = v[i].z;
    }
}

void runPhysicsBackward(const PhysicsOpData& data,
                        const std::vector<float>& invMassH,
                        const std::vector<float>& consH,
                        const std::vector<float>& obsH,
                        const std::vector<float>& dPosOutH,
                        const std::vector<float>& dVelOutH,
                        std::vector<float>& dPos0H,
                        std::vector<float>& dVel0H,
                        std::vector<float>& dForcesH,
                        std::vector<float>& dConsH,
                        std::vector<float>& dObsH) {
    const int N = data.N, C = data.C, O = data.O;
    const auto& cfg = data.cfg;
    const int totalSubsteps = cfg.steps * cfg.substeps;
    const float h = cfg.dt / static_cast<float>(cfg.substeps);
    const float invH = 1.0f / h;
    const float invH2 = invH * invH;
    const float dampFactor = std::max(0.0f, 1.0f - cfg.damping * h);

    std::vector<ConstraintRec> cons(C);
    for (int c = 0; c < C; ++c) {
        cons[c].i = static_cast<int>(std::lround(consH[c * 4 + 0]));
        cons[c].j = static_cast<int>(std::lround(consH[c * 4 + 1]));
        cons[c].restLen = consH[c * 4 + 2];
        cons[c].compliance = std::max(0.0f, consH[c * 4 + 3]);
    }

    std::vector<Vec3> dX(N), dV(N), dF(N);
    for (int i = 0; i < N; ++i) {
        if (!dPosOutH.empty()) dX[i] = {dPosOutH[i * 3 + 0], dPosOutH[i * 3 + 1], dPosOutH[i * 3 + 2]};
        if (!dVelOutH.empty()) dV[i] = {dVelOutH[i * 3 + 0], dVelOutH[i * 3 + 1], dVelOutH[i * 3 + 2]};
    }
    dConsH.assign(consH.size(), 0.0f);
    dObsH.assign(obsH.size(), 0.0f);

    for (int s = totalSubsteps - 1; s >= 0; --s) {
        const SubstepSnap& snap = data.tape[s];
        std::vector<Vec3> dXStart(N);

        // 5b. Reverse velocity update: v = (x - xStart) * invH
        for (int i = 0; i < N; ++i) {
            if (invMassH[i] <= 0.0f) { dV[i] = {}; continue; }
            Vec3 contrib = dV[i] * invH;
            dX[i] += contrib;
            dXStart[i] += contrib * (-1.0f);
            dV[i] = {};
        }

        // 4b. Reverse spherical obstacle SDF contacts (replay forward states for O > 1)
        if (O > 0) {
            std::vector<std::vector<Vec3>> xObsStates(O);
            std::vector<Vec3> xCur = snap.xBeforeObs;
            for (int o = 0; o < O; ++o) {
                xObsStates[o] = xCur;
                Vec3 oc = {obsH[o * 4 + 0], obsH[o * 4 + 1], obsH[o * 4 + 2]};
                float r = obsH[o * 4 + 3];
                for (int i = 0; i < N; ++i) {
                    if (invMassH[i] <= 0.0f) continue;
                    Vec3 diff = xCur[i] - oc;
                    float dist = std::sqrt(dot3(diff, diff) + 1e-8f);
                    float push = softplus(r - dist, cfg.contactBeta) / (1.0f + cfg.contactCompliance * invH2);
                    xCur[i] += diff * (push / dist);
                }
            }
            const float cDen = 1.0f / (1.0f + cfg.contactCompliance * invH2);
            for (int o = O - 1; o >= 0; --o) {
                Vec3 oc = {obsH[o * 4 + 0], obsH[o * 4 + 1], obsH[o * 4 + 2]};
                float r = obsH[o * 4 + 3];
                Vec3 dOc = {};
                float dR = 0.0f;
                for (int i = 0; i < N; ++i) {
                    if (invMassH[i] <= 0.0f) continue;
                    Vec3 diff = xObsStates[o][i] - oc;
                    float dist = std::sqrt(dot3(diff, diff) + 1e-8f);
                    float pen = softplus(r - dist, cfg.contactBeta);
                    float sig = sigmoid(cfg.contactBeta * (r - dist));
                    float push = pen * cDen;
                    float ratio = push / dist;
                    // x_out = x_in + diff * ratio
                    Vec3 gOut = dX[i];
                    float dRatio = dot3(gOut, diff);
                    Vec3 dDiff = gOut * ratio;
                    float dPush = dRatio / dist;
                    float dDist = -dRatio * push / (dist * dist) - dPush * cDen * sig;
                    dR += dPush * cDen * sig;
                    dDiff += diff * (dDist / dist);
                    dX[i] = gOut + dDiff;
                    dOc += dDiff * (-1.0f);
                }
                dObsH[o * 4 + 0] += dOc.x;
                dObsH[o * 4 + 1] += dOc.y;
                dObsH[o * 4 + 2] += dOc.z;
                dObsH[o * 4 + 3] += dR;
            }
        }

        // 3b. Reverse ground-plane contact & Coulomb friction
        if (cfg.hasGround) {
            const float cDen = 1.0f / (1.0f + cfg.contactCompliance * invH2);
            for (int i = 0; i < N; ++i) {
                if (invMassH[i] <= 0.0f) continue;
                const Vec3& xi = snap.xBeforeGround[i];
                const Vec3& xs = snap.xStart[i];
                float pen = softplus(cfg.groundY - xi.y, cfg.contactBeta);
                float sig = sigmoid(cfg.contactBeta * (cfg.groundY - xi.y));
                float push = pen * cDen;
                float denomF = 1.0f + cfg.friction * push * cfg.contactBeta;
                float fricScale = 1.0f / denomF;
                float dx = xi.x - xs.x, dz = xi.z - xs.z;

                Vec3 gOut = dX[i];
                // x_out.x = xs.x + dx * fricScale; x_out.z = xs.z + dz * fricScale
                float dFric = gOut.x * dx + gOut.z * dz;
                float dPush = gOut.y + dFric * (-cfg.friction * cfg.contactBeta / (denomF * denomF));
                float dXiY = gOut.y - dPush * cDen * sig;
                float dXiX = gOut.x * fricScale;
                float dXiZ = gOut.z * fricScale;
                dXStart[i].x += gOut.x * (1.0f - fricScale);
                dXStart[i].z += gOut.z * (1.0f - fricScale);
                dX[i] = {dXiX, dXiY, dXiZ};
            }
        }

        // 2b. Reverse XPBD distance constraint sweeps (exact reverse order!)
        for (int it = cfg.xpbdIters - 1; it >= 0; --it) {
            // Replay constraint sequence within this single sweep to get exact pre-constraint x_c states.
            std::vector<Vec3> xCur = snap.xpbdSnaps[it].xBefore;
            std::vector<Vec3> dBefore(C);
            std::vector<float> lBefore(C);
            for (int c = 0; c < C; ++c) {
                int i = cons[c].i, j = cons[c].j;
                float wi = invMassH[i], wj = invMassH[j];
                float wSum = wi + wj + cons[c].compliance * invH2;
                if (wSum <= 1e-12f) continue;
                Vec3 d = xCur[i] - xCur[j];
                float L = std::sqrt(dot3(d, d) + 1e-10f);
                dBefore[c] = d;
                lBefore[c] = L;
                float dlam = -(L - cons[c].restLen) / wSum;
                Vec3 n = d * (1.0f / L);
                xCur[i] += n * (wi * dlam);
                xCur[j] += n * (-wj * dlam);
            }
            for (int c = C - 1; c >= 0; --c) {
                int i = cons[c].i, j = cons[c].j;
                float wi = invMassH[i], wj = invMassH[j];
                float wSum = wi + wj + cons[c].compliance * invH2;
                if (wSum <= 1e-12f) continue;
                Vec3 d = dBefore[c];
                float L = lBefore[c];
                float invL = 1.0f / L;
                Vec3 n = d * invL;
                float err = L - cons[c].restLen;
                float dlam = -err / wSum;
                float coeff = dlam * invL; // dx_i = wi * coeff * d, dx_j = -wj * coeff * d

                Vec3 gCorr = dX[i] * wi + dX[j] * (-wj);
                // delta_i = wi * dlam * n; delta_j = -wj * dlam * n
                float dDlam = dot3(gCorr, n);
                Vec3 dN = gCorr * dlam;
                // dlam = -(L - restLen) / wSum
                float dL = -dDlam / wSum;
                dConsH[c * 4 + 2] += dDlam / wSum; // d/d(restLen)
                dConsH[c * 4 + 3] += dDlam * (err * invH2 / (wSum * wSum)); // d/d(compliance)
                // n = d / L => dD = (dN - n*dot(n,dN))/L + n * dL
                Vec3 dD = (dN - n * dot3(n, dN)) * invL + n * dL;
                (void)coeff;
                dX[i] += dD;
                dX[j] += dD * (-1.0f);
            }
        }

        // 1b. Reverse semi-implicit Euler prediction:
        // vp = vStart * dampFactor + (gravity + fExt * w) * h; xPred = xStart + vp * h
        for (int i = 0; i < N; ++i) {
            float w = invMassH[i];
            if (w <= 0.0f) {
                dX[i] += dXStart[i];
                continue;
            }
            Vec3 gXPred = dX[i];
            Vec3 gVp = gXPred * h;
            dV[i] = gVp * dampFactor;
            dF[i] += gVp * (w * h);
            dX[i] = gXPred + dXStart[i];
        }
    }

    dPos0H.resize(static_cast<size_t>(N) * 3);
    dVel0H.resize(static_cast<size_t>(N) * 3);
    dForcesH.resize(static_cast<size_t>(N) * 3);
    for (int i = 0; i < N; ++i) {
        dPos0H[i * 3 + 0] = dX[i].x; dPos0H[i * 3 + 1] = dX[i].y; dPos0H[i * 3 + 2] = dX[i].z;
        dVel0H[i * 3 + 0] = dV[i].x; dVel0H[i * 3 + 1] = dV[i].y; dVel0H[i * 3 + 2] = dV[i].z;
        dForcesH[i * 3 + 0] = dF[i].x; dForcesH[i * 3 + 1] = dF[i].y; dForcesH[i * 3 + 2] = dF[i].z;
    }
}

Value js_tapePhysicsRollout(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.physicsRollout");
    if (args.size() < 4) {
        return ev::throwTypeError("DiffTape.physicsRollout: expects (pos, vel, invMass, forcesOrNull, constraintsOrNull?, obstaclesOrNull?, opts?)");
    }
    brotensor::Tensor* pos = requireTapeTensor(args[0], "DiffTape.physicsRollout");
    brotensor::Tensor* vel = requireTapeTensor(args[1], "DiffTape.physicsRollout");
    brotensor::Tensor* invMass = requireTapeTensor(args[2], "DiffTape.physicsRollout");
    if (pos->cols != 3 || vel->cols != 3 || pos->rows != vel->rows || invMass->size() != pos->rows) {
        return ev::throwRangeError("DiffTape.physicsRollout: pos/vel must be [N,3] and invMass must have N elements");
    }
    const bool hasForces = !ev::isNull(args[3]) && !ev::isUndefined(args[3]);
    brotensor::Tensor* forces = hasForces ? requireTapeTensor(args[3], "DiffTape.physicsRollout") : nullptr;
    const bool hasCons = args.size() >= 5 && !ev::isNull(args[4]) && !ev::isUndefined(args[4]);
    brotensor::Tensor* cons = hasCons ? requireTapeTensor(args[4], "DiffTape.physicsRollout") : nullptr;
    const bool hasObs = args.size() >= 6 && !ev::isNull(args[5]) && !ev::isUndefined(args[5]);
    brotensor::Tensor* obs = hasObs ? requireTapeTensor(args[5], "DiffTape.physicsRollout") : nullptr;

    auto data = std::make_shared<PhysicsOpData>();
    data->N = pos->rows;
    data->C = hasCons ? cons->rows : 0;
    data->O = hasObs ? obs->rows : 0;
    if (hasCons && cons->cols != 4) return ev::throwRangeError("DiffTape.physicsRollout: constraints must be [C, 4]");
    if (hasObs && obs->cols != 4) return ev::throwRangeError("DiffTape.physicsRollout: obstacles must be [O, 4]");

    if (args.size() >= 7 && ev::isObject(args[6])) {
        ev::Persistent oP(args[6]);
        data->cfg.steps = std::max(1, readOptInt(oP.get(), "steps", 1));
        data->cfg.substeps = std::max(1, readOptInt(oP.get(), "substeps", 2));
        data->cfg.xpbdIters = std::max(0, readOptInt(oP.get(), "xpbdIters", 4));
        auto readF = [&](const char* k, float def) -> float {
            Value v = ev::getProperty(oP.get(), k);
            return ev::isNumber(v) ? static_cast<float>(ev::toDouble(v)) : def;
        };
        data->cfg.dt = std::max(1e-5f, readF("dt", 0.02f));
        data->cfg.damping = std::max(0.0f, readF("damping", 0.05f));
        Value gy = ev::getProperty(oP.get(), "groundY");
        if (ev::isNumber(gy)) {
            data->cfg.hasGround = true;
            data->cfg.groundY = static_cast<float>(ev::toDouble(gy));
        }
        data->cfg.contactBeta = std::max(1.0f, readF("contactBeta", 40.0f));
        data->cfg.contactCompliance = std::max(0.0f, readF("contactCompliance", 0.0f));
        data->cfg.friction = std::max(0.0f, readF("friction", 0.2f));
        Value grav = ev::getProperty(oP.get(), "gravity");
        if (ev::isObject(grav)) {
            ev::Persistent ga(grav);
            data->cfg.gravity = {static_cast<float>(ev::toDouble(ev::getElement(ga.get(), 0))),
                                 static_cast<float>(ev::toDouble(ev::getElement(ga.get(), 1))),
                                 static_cast<float>(ev::toDouble(ev::getElement(ga.get(), 2)))};
        }
    }

    try {
        data->posSlot = st->ensureSlot(args[0], pos);
        data->velSlot = st->ensureSlot(args[1], vel);
        data->invMassSlot = st->ensureSlot(args[2], invMass);
        if (hasForces) data->forcesSlot = st->ensureSlot(args[3], forces);
        if (hasCons) data->constraintsSlot = st->ensureSlot(args[4], cons);
        if (hasObs) data->obstaclesSlot = st->ensureSlot(args[5], obs);

        const bool reqGrad = st->slots[data->posSlot].requiresGrad || st->slots[data->velSlot].requiresGrad ||
                             (hasForces && st->slots[data->forcesSlot].requiresGrad) ||
                             (hasCons && st->slots[data->constraintsSlot].requiresGrad) ||
                             (hasObs && st->slots[data->obstaclesSlot].requiresGrad);

        std::vector<float> posOutH, velOutH;
        runPhysicsForward(*data, pos->to_host_vector(), vel->to_host_vector(), invMass->to_host_vector(),
                          hasForces ? forces->to_host_vector() : std::vector<float>{},
                          hasCons ? cons->to_host_vector() : std::vector<float>{},
                          hasObs ? obs->to_host_vector() : std::vector<float>{},
                          posOutH, velOutH, st->recording && reqGrad);

        brotensor::Tensor* outPosPtr = nullptr;
        brotensor::Tensor* outVelPtr = nullptr;
        ev::Persistent outPosVal(st->allocArenaOutput(pos->device, data->N, 3, brotensor::Dtype::FP32, outPosPtr));
        ev::Persistent outVelVal(st->allocArenaOutput(pos->device, data->N, 3, brotensor::Dtype::FP32, outVelPtr));
        outPosPtr->copy_from_host_raw(posOutH.data(), posOutH.size() * sizeof(float));
        outVelPtr->copy_from_host_raw(velOutH.data(), velOutH.size() * sizeof(float));

        const int outPosSlot = st->ensureSlot(outPosVal.get(), outPosPtr, reqGrad);
        const int outVelSlot = st->ensureSlot(outVelVal.get(), outVelPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outPosSlot;
            op.in0 = outVelSlot;
            op.customBackward = [data, outPosSlot, outVelSlot](DiffTapeState& s, const TapeOp&, std::string*) -> bool {
                const bool hasP = s.slots[outPosSlot].hasGrad;
                const bool hasV = s.slots[outVelSlot].hasGrad;
                if (!hasP && !hasV) return true;
                std::vector<float> dPos0, dVel0, dF, dC, dO;
                runPhysicsBackward(
                    *data,
                    s.slots[data->invMassSlot].value->to_host_vector(),
                    data->constraintsSlot >= 0 ? s.slots[data->constraintsSlot].value->to_host_vector() : std::vector<float>{},
                    data->obstaclesSlot >= 0 ? s.slots[data->obstaclesSlot].value->to_host_vector() : std::vector<float>{},
                    hasP ? s.slots[outPosSlot].grad.to_host_vector() : std::vector<float>{},
                    hasV ? s.slots[outVelSlot].grad.to_host_vector() : std::vector<float>{},
                    dPos0, dVel0, dF, dC, dO);
                auto accum = [&](int slot, const std::vector<float>& gHost) {
                    if (slot < 0 || !s.slots[slot].requiresGrad || gHost.empty()) return;
                    const auto& ref = *s.slots[slot].value;
                    auto gT = brotensor::Tensor::from_host_on(ref.device, gHost.data(), ref.rows, ref.cols);
                    s.accumulateGrad(slot, gT);
                };
                accum(data->posSlot, dPos0);
                accum(data->velSlot, dVel0);
                accum(data->forcesSlot, dF);
                accum(data->constraintsSlot, dC);
                accum(data->obstaclesSlot, dO);
                return true;
            };
            st->ops.push_back(std::move(op));
        }

        ev::ObjectBuilder res;
        res.set("pos", outPosVal.get());
        res.set("vel", outVelVal.get());
        return res.get();
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.physicsRollout: ") + ex.what());
    }
}

}  // namespace

void registerDiffTapePhysicsMethods(ev::ObjectBuilder& b) {
    b.def("physicsRollout", 4, js_tapePhysicsRollout);
}

}  // namespace bro::bronze_host::diff_tape_detail
