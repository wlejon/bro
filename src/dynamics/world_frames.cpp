#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace bro::dynamics {

namespace {

inline void v3Zero(double v[3]) noexcept { v[0] = v[1] = v[2] = 0.0; }
inline void v3Copy(const double a[3], double out[3]) noexcept { out[0] = a[0]; out[1] = a[1]; out[2] = a[2]; }

inline void v3Cross(const double a[3], const double b[3], double out[3]) noexcept {
    const double x = a[1] * b[2] - a[2] * b[1];
    const double y = a[2] * b[0] - a[0] * b[2];
    const double z = a[0] * b[1] - a[1] * b[0];
    out[0] = x; out[1] = y; out[2] = z;
}

inline double v3Dot(const double a[3], const double b[3]) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline double v3Len(const double a[3]) noexcept { return std::sqrt(v3Dot(a, a)); }

inline void v3ClampLen(double a[3], double maxLen) noexcept {
    if (!(maxLen >= 0.0)) return;
    const double l = v3Len(a);
    if (l > maxLen && l > 1e-12) {
        const double s = maxLen / l;
        a[0] *= s; a[1] *= s; a[2] *= s;
    }
}

inline void qNormD(double q[4]) noexcept {
    const double l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (l > 1e-12 && std::isfinite(l)) {
        const double inv = 1.0 / l;
        q[0] *= inv; q[1] *= inv; q[2] *= inv; q[3] *= inv;
    } else {
        q[0] = q[1] = q[2] = 0.0; q[3] = 1.0;
    }
}

inline void qConjD(const double q[4], double out[4]) noexcept {
    out[0] = -q[0]; out[1] = -q[1]; out[2] = -q[2]; out[3] = q[3];
}

inline void qMulD(const double a[4], const double b[4], double out[4]) noexcept {
    const double x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    const double y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    const double z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    const double w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    out[0] = x; out[1] = y; out[2] = z; out[3] = w;
    qNormD(out);
}

inline void qRotateD(const double q[4], const double v[3], double out[3]) noexcept {
    const double tx = 2.0 * (q[1] * v[2] - q[2] * v[1]);
    const double ty = 2.0 * (q[2] * v[0] - q[0] * v[2]);
    const double tz = 2.0 * (q[0] * v[1] - q[1] * v[0]);
    out[0] = v[0] + q[3] * tx + (q[1] * tz - q[2] * ty);
    out[1] = v[1] + q[3] * ty + (q[2] * tx - q[0] * tz);
    out[2] = v[2] + q[3] * tz + (q[0] * ty - q[1] * tx);
}

inline void qInvRotateD(const double q[4], const double v[3], double out[3]) noexcept {
    double qc[4];
    qConjD(q, qc);
    qRotateD(qc, v, out);
}

inline double smoothstep01(double t) noexcept {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Signed inward distance (> 0 inside, <= 0 outside) from zone bounds, in metres.
double zoneInwardDistance(const GravityZoneDesc& d, const double point[3]) noexcept {
    if (d.bounds == GravityZoneBounds::Infinite) return std::numeric_limits<double>::infinity();
    const double rel[3] = {point[0] - d.center[0], point[1] - d.center[1], point[2] - d.center[2]};
    if (d.bounds == GravityZoneBounds::Sphere) {
        return d.outerRadius - v3Len(rel);
    }
    double q[4] = {d.rotation[0], d.rotation[1], d.rotation[2], d.rotation[3]};
    qNormD(q);
    double lp[3];
    qInvRotateD(q, rel, lp);
    if (d.bounds == GravityZoneBounds::Box) {
        const double dx = static_cast<double>(d.half[0]) - std::fabs(lp[0]);
        const double dy = static_cast<double>(d.half[1]) - std::fabs(lp[1]);
        const double dz = static_cast<double>(d.half[2]) - std::fabs(lp[2]);
        return std::min(dx, std::min(dy, dz));
    }
    // Cylinder along local Y axis.
    const double dr = d.outerRadius - std::hypot(lp[0], lp[2]);
    const double dy = static_cast<double>(d.halfHeight) - std::fabs(lp[1]);
    return std::min(dr, dy);
}

double zoneWeight(const GravityZoneDesc& d, const double point[3]) noexcept {
    const double inward = zoneInwardDistance(d, point);
    if (!(inward > 0.0)) return 0.0;
    if (d.falloff <= 0.0f || !std::isfinite(inward)) return 1.0;
    return smoothstep01(inward / static_cast<double>(d.falloff));
}

void evalZoneGravity(const GravityZoneDesc& d, const double point[3], double out[3]) noexcept {
    if (d.kind == GravityZoneKind::Zero) {
        v3Zero(out);
        return;
    }
    if (d.kind == GravityZoneKind::Directional) {
        out[0] = d.gravity[0]; out[1] = d.gravity[1]; out[2] = d.gravity[2];
        return;
    }
    const double rel[3] = {point[0] - d.center[0], point[1] - d.center[1], point[2] - d.center[2]};
    if (d.kind == GravityZoneKind::Radial) {
        const double r = v3Len(rel);
        if (!(r > 1e-9)) { v3Zero(out); return; }
        const double rClamped = std::max(r, std::max(1e-3, d.innerRadius));
        const double ratio = d.surfaceRadius / rClamped;
        const double mag = -d.surfaceGravity * ratio * ratio / r;
        out[0] = rel[0] * mag;
        out[1] = rel[1] * mag;
        out[2] = rel[2] * mag;
        return;
    }
    // Spin: centrifugal acceleration = -omega x (omega x r_perp) = omega^2 * r_perp (outward).
    double axis[3] = {d.gravity[0], d.gravity[1], d.gravity[2]};
    const double alen = v3Len(axis);
    if (!(alen > 1e-9)) {
        // Default axis = zone local +Y.
        double q[4] = {d.rotation[0], d.rotation[1], d.rotation[2], d.rotation[3]};
        qNormD(q);
        const double y[3] = {0.0, 1.0, 0.0};
        qRotateD(q, y, axis);
    } else {
        axis[0] /= alen; axis[1] /= alen; axis[2] /= alen;
    }
    const double proj = v3Dot(rel, axis);
    const double rPerp[3] = {rel[0] - axis[0] * proj, rel[1] - axis[1] * proj, rel[2] - axis[2] * proj};
    const double w2 = static_cast<double>(d.omega) * static_cast<double>(d.omega);
    out[0] = rPerp[0] * w2;
    out[1] = rPerp[1] * w2;
    out[2] = rPerp[2] * w2;
}

inline bool finiteFrameStateD(const FrameStateD& s) noexcept {
    const bool qFin = std::isfinite(s.q[0]) && std::isfinite(s.q[1]) &&
                      std::isfinite(s.q[2]) && std::isfinite(s.q[3]);
    const double qn2 = qFin ? (s.q[0] * s.q[0] + s.q[1] * s.q[1] + s.q[2] * s.q[2] + s.q[3] * s.q[3]) : 0.0;
    return world_detail::finite3d(s.p) && qFin && std::isfinite(qn2) && qn2 > 1e-12 &&
           world_detail::finite3d(s.v) && world_detail::finite3d(s.w) &&
           world_detail::finite3d(s.a) && world_detail::finite3d(s.alpha) &&
           world_detail::finite3d(s.extGravity);
}

inline bool finiteFrameCoupling(const FrameCoupling& c) noexcept {
    return std::isfinite(c.linearScale) && c.linearScale >= 0.0f &&
           std::isfinite(c.angularScale) && c.angularScale >= 0.0f &&
           std::isfinite(c.coriolisScale) && c.coriolisScale >= 0.0f &&
           std::isfinite(c.maxLinearAcc) && c.maxLinearAcc >= 0.0f &&
           std::isfinite(c.maxAngularAcc) && c.maxAngularAcc >= 0.0f &&
           std::isfinite(c.maxCentrifugalAcc) && c.maxCentrifugalAcc >= 0.0f &&
           std::isfinite(c.wakeAccThreshold) && c.wakeAccThreshold >= 0.0f;
}

inline bool finiteGravityZoneDesc(const GravityZoneDesc& d) noexcept {
    return world_detail::finite3d(d.center) && world_detail::finiteQuat4f(d.rotation) &&
           world_detail::finite3f(d.half) && d.half[0] >= 0.0f && d.half[1] >= 0.0f && d.half[2] >= 0.0f &&
           std::isfinite(d.outerRadius) && d.outerRadius >= 0.0 &&
           std::isfinite(d.innerRadius) && d.innerRadius >= 0.0 &&
           std::isfinite(d.halfHeight) && d.halfHeight >= 0.0f &&
           std::isfinite(d.falloff) && d.falloff >= 0.0f &&
           world_detail::finite3f(d.gravity) &&
           std::isfinite(d.surfaceGravity) && std::isfinite(d.surfaceRadius) && d.surfaceRadius >= 0.0 &&
           std::isfinite(d.omega) && std::isfinite(d.inertialScale);
}

}  // namespace

// ---------------------------------------------------------------------------
// ReferenceFrame
// ---------------------------------------------------------------------------

bool ReferenceFrame::setParent(std::shared_ptr<ReferenceFrame> parent) {
    for (const ReferenceFrame* cur = parent.get(); cur != nullptr; cur = cur->parent_.get()) {
        if (cur == this) return false;
    }
    parent_ = std::move(parent);
    return true;
}

void ReferenceFrame::setState(const FrameStateD& s) noexcept {
    if (!finiteFrameStateD(s)) return;
    state_ = s;
    qNormD(state_.q);
}

void ReferenceFrame::advanceState(const FrameStateD& next, double dt, bool deriveAcc) noexcept {
    if (!finiteFrameStateD(next) || !std::isfinite(dt)) return;
    FrameStateD s = next;
    qNormD(s.q);
    if (deriveAcc && dt > 1e-6) {
        const double invDt = 1.0 / dt;
        for (int k = 0; k < 3; ++k) {
            s.a[k] = (s.v[k] - state_.v[k]) * invDt;
            s.alpha[k] = (s.w[k] - state_.w[k]) * invDt;
        }
    }
    state_ = s;
}

FrameStateD ReferenceFrame::rootState() const noexcept {
    if (!parent_) return state_;
    const FrameStateD p = parent_->rootState();
    FrameStateD r{};
    double rp[3], rv[3], rw[3], ra[3], ralpha[3];
    qRotateD(p.q, state_.p, rp);
    qRotateD(p.q, state_.v, rv);
    qRotateD(p.q, state_.w, rw);
    qRotateD(p.q, state_.a, ra);
    qRotateD(p.q, state_.alpha, ralpha);

    double wXr[3], alphaXr[3], wXwXr[3], wXv[3], wXwChild[3];
    v3Cross(p.w, rp, wXr);
    v3Cross(p.alpha, rp, alphaXr);
    v3Cross(p.w, wXr, wXwXr);
    v3Cross(p.w, rv, wXv);
    v3Cross(p.w, rw, wXwChild);

    for (int k = 0; k < 3; ++k) {
        r.p[k] = p.p[k] + rp[k];
        r.v[k] = p.v[k] + wXr[k] + rv[k];
        r.w[k] = p.w[k] + rw[k];
        r.a[k] = p.a[k] + alphaXr[k] + wXwXr[k] + 2.0 * wXv[k] + ra[k];
        r.alpha[k] = p.alpha[k] + wXwChild[k] + ralpha[k];
        r.extGravity[k] = p.extGravity[k];
    }
    qMulD(p.q, state_.q, r.q);
    // If child specifies explicit extGravity (non-zero), add rotated child extGravity.
    if (v3Dot(state_.extGravity, state_.extGravity) > 0.0) {
        double rg[3];
        qRotateD(p.q, state_.extGravity, rg);
        for (int k = 0; k < 3; ++k) r.extGravity[k] += rg[k];
    }
    return r;
}

void ReferenceFrame::localToParentPoint(const double local[3], double outParent[3]) const noexcept {
    double r[3];
    qRotateD(state_.q, local, r);
    for (int k = 0; k < 3; ++k) outParent[k] = state_.p[k] + r[k];
}

void ReferenceFrame::parentToLocalPoint(const double parent[3], double outLocal[3]) const noexcept {
    const double d[3] = {parent[0] - state_.p[0], parent[1] - state_.p[1], parent[2] - state_.p[2]};
    qInvRotateD(state_.q, d, outLocal);
}

void ReferenceFrame::localToRootPoint(const double local[3], double outRoot[3]) const noexcept {
    const FrameStateD rs = rootState();
    double r[3];
    qRotateD(rs.q, local, r);
    for (int k = 0; k < 3; ++k) outRoot[k] = rs.p[k] + r[k];
}

void ReferenceFrame::rootToLocalPoint(const double root[3], double outLocal[3]) const noexcept {
    const FrameStateD rs = rootState();
    const double d[3] = {root[0] - rs.p[0], root[1] - rs.p[1], root[2] - rs.p[2]};
    qInvRotateD(rs.q, d, outLocal);
}

void ReferenceFrame::localToParentVector(const double local[3], double outParent[3]) const noexcept {
    qRotateD(state_.q, local, outParent);
}

void ReferenceFrame::parentToLocalVector(const double parent[3], double outLocal[3]) const noexcept {
    qInvRotateD(state_.q, parent, outLocal);
}

void ReferenceFrame::localToRootVector(const double local[3], double outRoot[3]) const noexcept {
    const FrameStateD rs = rootState();
    qRotateD(rs.q, local, outRoot);
}

void ReferenceFrame::rootToLocalVector(const double root[3], double outLocal[3]) const noexcept {
    const FrameStateD rs = rootState();
    qInvRotateD(rs.q, root, outLocal);
}

PoseD ReferenceFrame::localToParentPose(const PoseD& local) const noexcept {
    PoseD out;
    localToParentPoint(local.p, out.p);
    double ql[4] = {local.q[0], local.q[1], local.q[2], local.q[3]};
    double qp[4];
    qMulD(state_.q, ql, qp);
    for (int k = 0; k < 4; ++k) out.q[k] = static_cast<float>(qp[k]);
    return out;
}

PoseD ReferenceFrame::parentToLocalPose(const PoseD& parent) const noexcept {
    PoseD out;
    parentToLocalPoint(parent.p, out.p);
    double qc[4], qp[4] = {parent.q[0], parent.q[1], parent.q[2], parent.q[3]}, ql[4];
    qConjD(state_.q, qc);
    qMulD(qc, qp, ql);
    for (int k = 0; k < 4; ++k) out.q[k] = static_cast<float>(ql[k]);
    return out;
}

PoseD ReferenceFrame::localToRootPose(const PoseD& local) const noexcept {
    const FrameStateD rs = rootState();
    PoseD out;
    double r[3];
    qRotateD(rs.q, local.p, r);
    for (int k = 0; k < 3; ++k) out.p[k] = rs.p[k] + r[k];
    double ql[4] = {local.q[0], local.q[1], local.q[2], local.q[3]};
    double qr[4];
    qMulD(rs.q, ql, qr);
    for (int k = 0; k < 4; ++k) out.q[k] = static_cast<float>(qr[k]);
    return out;
}

PoseD ReferenceFrame::rootToLocalPose(const PoseD& root) const noexcept {
    const FrameStateD rs = rootState();
    PoseD out;
    const double d[3] = {root.p[0] - rs.p[0], root.p[1] - rs.p[1], root.p[2] - rs.p[2]};
    qInvRotateD(rs.q, d, out.p);
    double qc[4], qr[4] = {root.q[0], root.q[1], root.q[2], root.q[3]}, ql[4];
    qConjD(rs.q, qc);
    qMulD(qc, qr, ql);
    for (int k = 0; k < 4; ++k) out.q[k] = static_cast<float>(ql[k]);
    return out;
}

void ReferenceFrame::localToParentVelocity(const double localPos[3], const float localLin[3], const float localAng[3],
                                           float outLin[3], float outAng[3]) const noexcept {
    double r[3], wXr[3], lv[3] = {localLin[0], localLin[1], localLin[2]}, rv[3];
    double lw[3] = {localAng[0], localAng[1], localAng[2]}, rw[3];
    qRotateD(state_.q, localPos, r);
    v3Cross(state_.w, r, wXr);
    qRotateD(state_.q, lv, rv);
    qRotateD(state_.q, lw, rw);
    for (int k = 0; k < 3; ++k) {
        outLin[k] = static_cast<float>(state_.v[k] + wXr[k] + rv[k]);
        outAng[k] = static_cast<float>(state_.w[k] + rw[k]);
    }
}

void ReferenceFrame::parentToLocalVelocity(const double parentPos[3], const float parentLin[3], const float parentAng[3],
                                           float outLin[3], float outAng[3]) const noexcept {
    const double r[3] = {parentPos[0] - state_.p[0], parentPos[1] - state_.p[1], parentPos[2] - state_.p[2]};
    double wXr[3];
    v3Cross(state_.w, r, wXr);
    const double dv[3] = {parentLin[0] - state_.v[0] - wXr[0],
                          parentLin[1] - state_.v[1] - wXr[1],
                          parentLin[2] - state_.v[2] - wXr[2]};
    const double dw[3] = {parentAng[0] - state_.w[0],
                          parentAng[1] - state_.w[1],
                          parentAng[2] - state_.w[2]};
    double lv[3], lw[3];
    qInvRotateD(state_.q, dv, lv);
    qInvRotateD(state_.q, dw, lw);
    for (int k = 0; k < 3; ++k) {
        outLin[k] = static_cast<float>(lv[k]);
        outAng[k] = static_cast<float>(lw[k]);
    }
}

void ReferenceFrame::localToRootVelocity(const double localPos[3], const float localLin[3], const float localAng[3],
                                         float outLin[3], float outAng[3]) const noexcept {
    const FrameStateD rs = rootState();
    double r[3], wXr[3], lv[3] = {localLin[0], localLin[1], localLin[2]}, rv[3];
    double lw[3] = {localAng[0], localAng[1], localAng[2]}, rw[3];
    qRotateD(rs.q, localPos, r);
    v3Cross(rs.w, r, wXr);
    qRotateD(rs.q, lv, rv);
    qRotateD(rs.q, lw, rw);
    for (int k = 0; k < 3; ++k) {
        outLin[k] = static_cast<float>(rs.v[k] + wXr[k] + rv[k]);
        outAng[k] = static_cast<float>(rs.w[k] + rw[k]);
    }
}

void ReferenceFrame::rootToLocalVelocity(const double rootPos[3], const float rootLin[3], const float rootAng[3],
                                         float outLin[3], float outAng[3]) const noexcept {
    const FrameStateD rs = rootState();
    const double r[3] = {rootPos[0] - rs.p[0], rootPos[1] - rs.p[1], rootPos[2] - rs.p[2]};
    double wXr[3];
    v3Cross(rs.w, r, wXr);
    const double dv[3] = {rootLin[0] - rs.v[0] - wXr[0],
                          rootLin[1] - rs.v[1] - wXr[1],
                          rootLin[2] - rs.v[2] - wXr[2]};
    const double dw[3] = {rootAng[0] - rs.w[0], rootAng[1] - rs.w[1], rootAng[2] - rs.w[2]};
    double lv[3], lw[3];
    qInvRotateD(rs.q, dv, lv);
    qInvRotateD(rs.q, dw, lw);
    for (int k = 0; k < 3; ++k) {
        outLin[k] = static_cast<float>(lv[k]);
        outAng[k] = static_cast<float>(lw[k]);
    }
}

PoseD ReferenceFrame::transformPose(const ReferenceFrame* from, const ReferenceFrame* to, const PoseD& pose) noexcept {
    if (from == to) return pose;
    PoseD inRoot = from ? from->localToRootPose(pose) : pose;
    return to ? to->rootToLocalPose(inRoot) : inRoot;
}

void ReferenceFrame::transformVelocity(const ReferenceFrame* from, const ReferenceFrame* to,
                                       const double posInFrom[3], const float linInFrom[3], const float angInFrom[3],
                                       float outLin[3], float outAng[3]) noexcept {
    if (from == to) {
        for (int k = 0; k < 3; ++k) { outLin[k] = linInFrom[k]; outAng[k] = angInFrom[k]; }
        return;
    }
    double rootPos[3];
    float rootLin[3], rootAng[3];
    if (from) {
        from->localToRootPoint(posInFrom, rootPos);
        from->localToRootVelocity(posInFrom, linInFrom, angInFrom, rootLin, rootAng);
    } else {
        v3Copy(posInFrom, rootPos);
        for (int k = 0; k < 3; ++k) { rootLin[k] = linInFrom[k]; rootAng[k] = angInFrom[k]; }
    }
    if (to) {
        to->rootToLocalVelocity(rootPos, rootLin, rootAng, outLin, outAng);
    } else {
        for (int k = 0; k < 3; ++k) { outLin[k] = rootLin[k]; outAng[k] = rootAng[k]; }
    }
}

void ReferenceFrame::transformRay(const ReferenceFrame* from, const ReferenceFrame* to,
                                  const double originInFrom[3], const double dirInFrom[3],
                                  double outOrigin[3], double outDir[3]) noexcept {
    if (from == to) {
        v3Copy(originInFrom, outOrigin);
        v3Copy(dirInFrom, outDir);
        return;
    }
    double rootO[3], rootD[3];
    if (from) {
        from->localToRootPoint(originInFrom, rootO);
        from->localToRootVector(dirInFrom, rootD);
    } else {
        v3Copy(originInFrom, rootO);
        v3Copy(dirInFrom, rootD);
    }
    if (to) {
        to->rootToLocalPoint(rootO, outOrigin);
        to->rootToLocalVector(rootD, outDir);
    } else {
        v3Copy(rootO, outOrigin);
        v3Copy(rootD, outDir);
    }
}

// ---------------------------------------------------------------------------
// World: f64 force/impulse/center/velocityAt + Frame + GravityZones + transferBody
// ---------------------------------------------------------------------------

void World::applyImpulseD(std::uint32_t body, const float impulse[3], const double at[3]) {
    if (!impl_->can("applyImpulse", body, world_detail::finite3f(impulse) && world_detail::finite3d(at), true)) return;
    b3Body_ApplyLinearImpulse(impl_->bodies[body].id, world_detail::v3(impulse), b3Pos{at[0], at[1], at[2]}, true);
}

void World::applyForceD(std::uint32_t body, const float force[3], const double at[3]) {
    if (!impl_->can("applyForce", body, world_detail::finite3f(force) && world_detail::finite3d(at), true)) return;
    b3Body_ApplyForce(impl_->bodies[body].id, world_detail::v3(force), b3Pos{at[0], at[1], at[2]}, true);
}

void World::centerD(std::uint32_t body, double out[3]) const {
    if (!hasBody(body)) { out[0] = out[1] = out[2] = 0.0; return; }
    const b3Pos c = b3Body_GetWorldCenter(impl_->bodies[body].id);
    out[0] = c.x; out[1] = c.y; out[2] = c.z;
}

void World::velocityAtD(std::uint32_t body, const double at[3], float out[3]) const {
    if (!hasBody(body)) { out[0] = out[1] = out[2] = 0.0f; return; }
    const b3Vec3 v = b3Body_GetWorldPointVelocity(impl_->bodies[body].id, b3Pos{at[0], at[1], at[2]});
    out[0] = v.x; out[1] = v.y; out[2] = v.z;
}

void World::setFrame(std::shared_ptr<ReferenceFrame> frame) {
    impl_->frame = std::move(frame);
    impl_->hadPrevInertial = false;
}

void World::setFrame(std::shared_ptr<ReferenceFrame> frame, const FrameCoupling& coupling) {
    impl_->frame = std::move(frame);
    if (finiteFrameCoupling(coupling)) impl_->coupling = coupling;
    impl_->hadPrevInertial = false;
}

std::shared_ptr<ReferenceFrame> World::frame() const { return impl_->frame; }

void World::setFrameCoupling(const FrameCoupling& coupling) {
    if (finiteFrameCoupling(coupling)) impl_->coupling = coupling;
}

FrameCoupling World::frameCoupling() const { return impl_->coupling; }

void World::Impl::wakeDynamicBodiesInZone(const GravityZoneDesc& d) {
    for (const world_detail::BodyRec& r : bodies) {
        if (!r.alive || r.fixed || !b3Body_IsValid(r.id)) continue;
        if (b3Body_GetType(r.id) != b3_dynamicBody || b3Body_IsAwake(r.id)) continue;
        const b3Pos c = b3Body_GetWorldCenter(r.id);
        const double p[3] = {c.x, c.y, c.z};
        if (zoneInwardDistance(d, p) > -1.0) b3Body_SetAwake(r.id, true);
    }
}

std::uint32_t World::addGravityZone(const GravityZoneDesc& d) {
    if (!finiteGravityZoneDesc(d)) return 0;
    GravityZoneRec rec;
    rec.id = impl_->nextZoneId++;
    rec.desc = d;
    rec.alive = true;
    impl_->gravityZones.push_back(rec);
    impl_->wakeDynamicBodiesInZone(d);
    return rec.id;
}

void World::updateGravityZone(std::uint32_t zone, const GravityZoneDesc& d) {
    if (!finiteGravityZoneDesc(d)) return;
    for (GravityZoneRec& r : impl_->gravityZones) {
        if (r.alive && r.id == zone) {
            impl_->wakeDynamicBodiesInZone(r.desc);
            r.desc = d;
            impl_->wakeDynamicBodiesInZone(r.desc);
            return;
        }
    }
}

void World::removeGravityZone(std::uint32_t zone) {
    for (auto it = impl_->gravityZones.begin(); it != impl_->gravityZones.end(); ++it) {
        if (it->alive && it->id == zone) {
            impl_->wakeDynamicBodiesInZone(it->desc);
            impl_->gravityZones.erase(it);
            return;
        }
    }
}

void World::sampleGravity(const double point[3], float outGravity[3], float* outInertialScale) const {
    if (impl_->gravityZones.empty()) {
        outGravity[0] = impl_->baseGravity[0];
        outGravity[1] = impl_->baseGravity[1];
        outGravity[2] = impl_->baseGravity[2];
        if (outInertialScale) *outInertialScale = impl_->coupling.linearScale;
        return;
    }
    // Sort active indices by priority descending (zone count is small, typically <= 32).
    thread_local std::vector<std::size_t> order;
    order.clear();
    order.reserve(impl_->gravityZones.size());
    for (std::size_t i = 0; i < impl_->gravityZones.size(); ++i) {
        if (impl_->gravityZones[i].alive) order.push_back(i);
    }
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return impl_->gravityZones[a].desc.priority > impl_->gravityZones[b].desc.priority;
    });

    double acc[3] = {0.0, 0.0, 0.0};
    double remain = 1.0;
    double scaleAcc = 0.0;
    const double baseScale = static_cast<double>(impl_->coupling.linearScale);

    for (std::size_t idx : order) {
        const GravityZoneDesc& d = impl_->gravityZones[idx].desc;
        const double w = zoneWeight(d, point);
        if (!(w > 0.0)) continue;
        double g[3];
        evalZoneGravity(d, point, g);
        const double k = remain * w;
        acc[0] += g[0] * k;
        acc[1] += g[1] * k;
        acc[2] += g[2] * k;
        scaleAcc += (d.inertialScale >= 0.0f ? static_cast<double>(d.inertialScale) : baseScale) * k;
        remain -= k;
        if (remain <= 1e-4) break;
    }
    acc[0] += static_cast<double>(impl_->baseGravity[0]) * remain;
    acc[1] += static_cast<double>(impl_->baseGravity[1]) * remain;
    acc[2] += static_cast<double>(impl_->baseGravity[2]) * remain;
    scaleAcc += baseScale * remain;

    outGravity[0] = static_cast<float>(acc[0]);
    outGravity[1] = static_cast<float>(acc[1]);
    outGravity[2] = static_cast<float>(acc[2]);
    if (outInertialScale) *outInertialScale = static_cast<float>(scaleAcc);
}

void World::Impl::applyFrameAndGravityForces(float /*dt*/) {
    const bool needCustom = (frame != nullptr) || !gravityZones.empty();
    if (!needCustom) {
        if (customForcesActive) {
            b3World_SetGravity(world, b3Vec3{baseGravity[0], baseGravity[1], baseGravity[2]});
            customForcesActive = false;
            hadPrevInertial = false;
        }
        return;
    }
    if (!customForcesActive) {
        b3World_SetGravity(world, b3Vec3{0.0f, 0.0f, 0.0f});
        customForcesActive = true;
    }

    double aLinLocal[3] = {0.0, 0.0, 0.0};
    double wLocal[3] = {0.0, 0.0, 0.0};
    double alphaLocal[3] = {0.0, 0.0, 0.0};
    bool wakeFromJolt = false;

    if (frame) {
        const FrameStateD rs = frame->rootState();
        const double properRoot[3] = {
            rs.a[0] - rs.extGravity[0],
            rs.a[1] - rs.extGravity[1],
            rs.a[2] - rs.extGravity[2],
        };
        qInvRotateD(rs.q, properRoot, aLinLocal);
        qInvRotateD(rs.q, rs.w, wLocal);
        qInvRotateD(rs.q, rs.alpha, alphaLocal);
        v3ClampLen(aLinLocal, static_cast<double>(coupling.maxLinearAcc));
        v3ClampLen(alphaLocal, static_cast<double>(coupling.maxAngularAcc));

        const float scaledLin[3] = {
            static_cast<float>(aLinLocal[0] * coupling.linearScale),
            static_cast<float>(aLinLocal[1] * coupling.linearScale),
            static_cast<float>(aLinLocal[2] * coupling.linearScale),
        };
        if (hadPrevInertial) {
            const double dLin = std::hypot(scaledLin[0] - prevInertialLin[0],
                                           std::hypot(scaledLin[1] - prevInertialLin[1],
                                                      scaledLin[2] - prevInertialLin[2]));
            const double alphaMag = v3Len(alphaLocal) * static_cast<double>(coupling.angularScale);
            if (dLin > static_cast<double>(coupling.wakeAccThreshold) ||
                alphaMag * 5.0 > static_cast<double>(coupling.wakeAccThreshold)) {
                wakeFromJolt = true;
            }
        } else if (v3Len(aLinLocal) * coupling.linearScale > coupling.wakeAccThreshold ||
                   v3Len(alphaLocal) * coupling.angularScale * 5.0 > coupling.wakeAccThreshold) {
            wakeFromJolt = true;
        }
        prevInertialLin[0] = scaledLin[0];
        prevInertialLin[1] = scaledLin[1];
        prevInertialLin[2] = scaledLin[2];
        hadPrevInertial = true;
    }

    const bool hasAng = frame && (coupling.angularScale > 0.0f || coupling.coriolisScale > 0.0f) &&
                        (v3Dot(wLocal, wLocal) > 1e-12 || v3Dot(alphaLocal, alphaLocal) > 1e-12);
    const bool hasLin = frame && v3Dot(aLinLocal, aLinLocal) > 1e-12;

    // Sort active gravity zones once per step rather than per dynamic body.
    thread_local std::vector<std::size_t> zoneOrder;
    zoneOrder.clear();
    if (!gravityZones.empty()) {
        for (std::size_t i = 0; i < gravityZones.size(); ++i)
            if (gravityZones[i].alive) zoneOrder.push_back(i);
        std::stable_sort(zoneOrder.begin(), zoneOrder.end(), [&](std::size_t a, std::size_t b) {
            return gravityZones[a].desc.priority > gravityZones[b].desc.priority;
        });
    }

    for (const world_detail::BodyRec& rec : bodies) {
        if (!rec.alive || rec.fixed || !b3Body_IsValid(rec.id)) continue;
        if (b3Body_GetType(rec.id) != b3_dynamicBody) continue;

        if (!b3Body_IsAwake(rec.id)) {
            if (!wakeFromJolt) continue;
            b3Body_SetAwake(rec.id, true);
        }

        const float m = b3Body_GetMass(rec.id);
        if (!(m > 0.0f)) continue;
        const float gScale = b3Body_GetGravityScale(rec.id);
        const b3Pos c = b3Body_GetWorldCenter(rec.id);
        const double pos[3] = {c.x, c.y, c.z};

        float gLocal[3] = {baseGravity[0], baseGravity[1], baseGravity[2]};
        float linScale = coupling.linearScale;
        if (!zoneOrder.empty()) {
            // Inline zone evaluation using the same priority/falloff rules as sampleGravity.
            double acc[3] = {0.0, 0.0, 0.0};
            double remain = 1.0;
            double scaleAcc = 0.0;
            for (std::size_t idx : zoneOrder) {
                const GravityZoneDesc& zd = gravityZones[idx].desc;
                const double w = zoneWeight(zd, pos);
                if (!(w > 0.0)) continue;
                double zg[3];
                evalZoneGravity(zd, pos, zg);
                const double k = remain * w;
                acc[0] += zg[0] * k; acc[1] += zg[1] * k; acc[2] += zg[2] * k;
                scaleAcc += (zd.inertialScale >= 0.0f ? zd.inertialScale : coupling.linearScale) * k;
                remain -= k;
                if (remain <= 1e-4) break;
            }
            acc[0] += baseGravity[0] * remain;
            acc[1] += baseGravity[1] * remain;
            acc[2] += baseGravity[2] * remain;
            scaleAcc += coupling.linearScale * remain;
            gLocal[0] = static_cast<float>(acc[0]);
            gLocal[1] = static_cast<float>(acc[1]);
            gLocal[2] = static_cast<float>(acc[2]);
            linScale = static_cast<float>(scaleAcc);
        }

        double totalAcc[3] = {gLocal[0] * gScale, gLocal[1] * gScale, gLocal[2] * gScale};
        if (hasLin && linScale > 0.0f) {
            totalAcc[0] -= aLinLocal[0] * linScale;
            totalAcc[1] -= aLinLocal[1] * linScale;
            totalAcc[2] -= aLinLocal[2] * linScale;
        }
        if (hasAng) {
            if (coupling.angularScale > 0.0f) {
                double euler[3], wXr[3], cent[3];
                v3Cross(alphaLocal, pos, euler);
                v3Cross(wLocal, pos, wXr);
                v3Cross(wLocal, wXr, cent);
                v3ClampLen(cent, static_cast<double>(coupling.maxCentrifugalAcc));
                const double s = coupling.angularScale;
                totalAcc[0] -= (euler[0] + cent[0]) * s;
                totalAcc[1] -= (euler[1] + cent[1]) * s;
                totalAcc[2] -= (euler[2] + cent[2]) * s;
            }
            if (coupling.coriolisScale > 0.0f) {
                const b3Vec3 bv = b3Body_GetLinearVelocity(rec.id);
                const double vLoc[3] = {bv.x, bv.y, bv.z};
                double wXv[3];
                v3Cross(wLocal, vLoc, wXv);
                const double s = 2.0 * coupling.coriolisScale;
                totalAcc[0] -= wXv[0] * s;
                totalAcc[1] -= wXv[1] * s;
                totalAcc[2] -= wXv[2] * s;
            }
        }
        const b3Vec3 force{
            static_cast<float>(totalAcc[0] * m),
            static_cast<float>(totalAcc[1] * m),
            static_cast<float>(totalAcc[2] * m),
        };
        if (std::isfinite(force.x) && std::isfinite(force.y) && std::isfinite(force.z) &&
            (force.x != 0.0f || force.y != 0.0f || force.z != 0.0f)) {
            b3Body_ApplyForceToCenter(rec.id, force, /*wake=*/false);
        }
    }
}

std::uint32_t World::transferBody(std::uint32_t body, World& targetWorld,
                                  const ReferenceFrame* fromFrame,
                                  const ReferenceFrame* toFrame) {
    if (!hasBody(body)) return kWorld;
    const world_detail::BodyRec& srcRec = impl_->bodies[body];
    if (!b3Body_IsValid(srcRec.id)) return kWorld;

    const ReferenceFrame* srcF = fromFrame ? fromFrame : impl_->frame.get();
    const ReferenceFrame* dstF = toFrame ? toFrame : targetWorld.impl_->frame.get();

    const PoseD srcPose = poseD(body);
    float srcLin[3], srcAng[3];
    velocity(body, srcLin, srcAng);

    const PoseD dstPose = ReferenceFrame::transformPose(srcF, dstF, srcPose);
    float dstLin[3], dstAng[3];
    ReferenceFrame::transformVelocity(srcF, dstF, srcPose.p, srcLin, srcAng, dstLin, dstAng);

    const b3BodyType btype = b3Body_GetType(srcRec.id);
    BodyDesc d;
    d.hasPosD = true;
    for (int k = 0; k < 3; ++k) {
        d.posD[k] = dstPose.p[k];
        d.pose.p[k] = static_cast<float>(dstPose.p[k]);
        d.velocity[k] = dstLin[k];
        d.angular[k] = dstAng[k];
    }
    for (int k = 0; k < 4; ++k) d.pose.q[k] = dstPose.q[k];
    d.kinematic = (btype == b3_kinematicBody);
    d.mass = (btype == b3_dynamicBody) ? std::max(1e-4f, b3Body_GetMass(srcRec.id)) : 0.0f;
    d.linearDamping = b3Body_GetLinearDamping(srcRec.id);
    d.angularDamping = b3Body_GetAngularDamping(srcRec.id);
    d.gravityScale = b3Body_GetGravityScale(srcRec.id);
    d.sleepThreshold = b3Body_GetSleepThreshold(srcRec.id);
    d.bullet = srcRec.bullet;
    d.events = srcRec.events;
    d.layers = srcRec.layers;
    d.material = srcRec.material;

    const int nShapes = b3Body_GetShapeCount(srcRec.id);
    if (nShapes < 1) return kWorld;
    std::vector<b3ShapeId> shapes(static_cast<std::size_t>(nShapes));
    b3Body_GetShapes(srcRec.id, shapes.data(), nShapes);

    b3BodyId dstId;
    const bool fixed = (btype == b3_staticBody);
    const std::uint32_t dstSlot = targetWorld.impl_->add(d, dstId, fixed);
    if (dstSlot == kWorld) return kWorld;
    bool attachedAny = false;
    for (b3ShapeId s : shapes) {
        b3ShapeDef sd = b3DefaultShapeDef();
        sd.density = b3Shape_GetDensity(s);
        sd.baseMaterial = b3Shape_GetSurfaceMaterial(s);
        sd.filter = b3Shape_GetFilter(s);
        sd.enableContactEvents = d.events;
        sd.enableHitEvents = d.events;
        sd.updateBodyMass = false;
        const b3ShapeType st = b3Shape_GetType(s);
        if (st == b3_sphereShape) {
            const b3Sphere sp = b3Shape_GetSphere(s);
            b3CreateSphereShape(dstId, &sd, &sp);
            attachedAny = true;
        } else if (st == b3_capsuleShape) {
            const b3Capsule cp = b3Shape_GetCapsule(s);
            b3CreateCapsuleShape(dstId, &sd, &cp);
            attachedAny = true;
        } else if (st == b3_hullShape) {
            if (const b3HullData* h = b3Shape_GetHull(s)) {
                b3CreateHullShape(dstId, &sd, h);
                attachedAny = true;
            }
        }
    }
    if (!attachedAny) {
        targetWorld.removeBody(dstSlot);
        return kWorld;
    }
    if (btype == b3_dynamicBody) {
        b3Body_ApplyMassFromShapes(dstId);
        b3Body_SetAwake(dstId, true);
    }
    auto& dstRec = targetWorld.impl_->bodies[dstSlot];
    dstRec.shape = srcRec.shape;
    dstRec.extentSize = srcRec.extentSize;
    dstRec.snapGeom = srcRec.snapGeom;
    dstRec.localHalf[0] = srcRec.localHalf[0];
    dstRec.localHalf[1] = srcRec.localHalf[1];
    dstRec.localHalf[2] = srcRec.localHalf[2];
    dstRec.localRadius = srcRec.localRadius;
    dstRec.localHalfHeight = srcRec.localHalfHeight;
    if (const auto it = impl_->skins.find(body); it != impl_->skins.end() && it->second.given)
        (targetWorld.impl_->skins[dstSlot] = it->second).body = dstId;

    removeBody(body);
    return dstSlot;
}

std::size_t World::writeInstancesFramed(const std::uint32_t* bodies, std::size_t count, InstanceFormat fmt,
                                        const ReferenceFrame* frame, const double origin[3],
                                        const float* scales, std::size_t scaleStride,
                                        const float* colors, std::size_t colorStride, float* out) const {
    return writeInstancesInterpolated(bodies, count, fmt, frame, origin, 1.0f, false,
                                      scales, scaleStride, colors, colorStride, out);
}

}  // namespace bro::dynamics
