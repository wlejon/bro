// Internal lock-free 360 fps WorldSnapshot structures and shared f64 ray/BVH primitives.
#pragma once

#include "dynamics/world.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace bro::dynamics {

namespace snap_detail {

inline void normalize3D(const double in[3], double out[3]) noexcept {
    const double l = std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
    if (l > 1e-12) {
        out[0] = in[0] / l; out[1] = in[1] / l; out[2] = in[2] / l;
    } else {
        out[0] = 0.0; out[1] = 1.0; out[2] = 0.0;
    }
}

inline void normalizeQuatF(float q[4]) noexcept {
    const float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (l > 1e-7f) {
        const float inv = 1.0f / l;
        q[0] *= inv; q[1] *= inv; q[2] *= inv; q[3] *= inv;
    } else {
        q[0] = 0.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 1.0f;
    }
}

inline void quatRotateVecD(const float q[4], const double v[3], double out[3]) noexcept {
    const double qx = q[0], qy = q[1], qz = q[2], qw = q[3];
    const double tx = 2.0 * (qy * v[2] - qz * v[1]);
    const double ty = 2.0 * (qz * v[0] - qx * v[2]);
    const double tz = 2.0 * (qx * v[1] - qy * v[0]);
    out[0] = v[0] + qw * tx + (qy * tz - qz * ty);
    out[1] = v[1] + qw * ty + (qz * tx - qx * tz);
    out[2] = v[2] + qw * tz + (qx * ty - qy * tx);
}

inline void quatInvRotateVecD(const float q[4], const double v[3], double out[3]) noexcept {
    const float conj[4] = {-q[0], -q[1], -q[2], q[3]};
    quatRotateVecD(conj, v, out);
}

inline bool aabbOverlapD(const double aMin[3], const double aMax[3],
                         const double bMin[3], const double bMax[3]) noexcept {
    return aMin[0] <= bMax[0] && aMax[0] >= bMin[0] &&
           aMin[1] <= bMax[1] && aMax[1] >= bMin[1] &&
           aMin[2] <= bMax[2] && aMax[2] >= bMin[2];
}

inline bool rayAabbD(const double o[3], const double invD[3], double maxT,
                     const double mn[3], const double mx[3], double& outNear) noexcept {
    double tmin = 0.0, tmax = maxT;
    for (int k = 0; k < 3; ++k) {
        double t0 = (mn[k] - o[k]) * invD[k];
        double t1 = (mx[k] - o[k]) * invD[k];
        if (t0 > t1) std::swap(t0, t1);
        if (t0 > tmin) tmin = t0;
        if (t1 < tmax) tmax = t1;
        if (tmax < tmin) return false;
    }
    outNear = tmin;
    return true;
}

inline bool rayObbD(const double o[3], const double d[3], double maxT,
                    const double center[3], const float q[4], const float h[3],
                    double& outT, float outN[3]) noexcept {
    const double rel[3] = {o[0] - center[0], o[1] - center[1], o[2] - center[2]};
    double lo[3], ld[3];
    quatInvRotateVecD(q, rel, lo);
    quatInvRotateVecD(q, d, ld);
    double tmin = 0.0, tmax = maxT;
    int hitAxis = -1;
    double hitSign = 0.0;
    for (int k = 0; k < 3; ++k) {
        const double ext = static_cast<double>(h[k]);
        if (std::fabs(ld[k]) < 1e-12) {
            if (lo[k] < -ext || lo[k] > ext) return false;
            continue;
        }
        const double inv = 1.0 / ld[k];
        double t0 = (-ext - lo[k]) * inv;
        double t1 = (ext - lo[k]) * inv;
        double s0 = -1.0;
        if (t0 > t1) { std::swap(t0, t1); s0 = 1.0; }
        if (t0 > tmin) { tmin = t0; hitAxis = k; hitSign = s0; }
        if (t1 < tmax) tmax = t1;
        if (tmax < tmin) return false;
    }
    if (tmin < 0.0 || tmin >= maxT) return false;
    outT = tmin;
    double ln[3] = {0.0, 0.0, 0.0};
    if (hitAxis >= 0) {
        ln[hitAxis] = hitSign;
    } else {
        double best = 1e30;
        for (int k = 0; k < 3; ++k) {
            const double gap = static_cast<double>(h[k]) - std::fabs(lo[k]);
            if (gap < best) { best = gap; hitAxis = k; hitSign = lo[k] >= 0.0 ? 1.0 : -1.0; }
        }
        ln[hitAxis] = hitSign;
    }
    double wn[3];
    quatRotateVecD(q, ln, wn);
    outN[0] = static_cast<float>(wn[0]);
    outN[1] = static_cast<float>(wn[1]);
    outN[2] = static_cast<float>(wn[2]);
    return true;
}

inline bool raySphereD(const double o[3], const double d[3], double maxT,
                       const double center[3], double r, double& outT, float outN[3]) noexcept {
    const double oc[3] = {o[0] - center[0], o[1] - center[1], o[2] - center[2]};
    const double b = oc[0] * d[0] + oc[1] * d[1] + oc[2] * d[2];
    const double c = oc[0] * oc[0] + oc[1] * oc[1] + oc[2] * oc[2] - r * r;
    if (c <= 0.0) {
        outT = 0.0;
        double n[3];
        normalize3D(oc, n);
        outN[0] = static_cast<float>(n[0]); outN[1] = static_cast<float>(n[1]); outN[2] = static_cast<float>(n[2]);
        return true;
    }
    if (b > 0.0) return false;
    const double disc = b * b - c;
    if (disc < 0.0) return false;
    const double t = -b - std::sqrt(disc);
    if (t < 0.0 || t >= maxT) return false;
    outT = t;
    const double invR = r > 1e-12 ? 1.0 / r : 1.0;
    outN[0] = static_cast<float>((oc[0] + d[0] * t) * invR);
    outN[1] = static_cast<float>((oc[1] + d[1] * t) * invR);
    outN[2] = static_cast<float>((oc[2] + d[2] * t) * invR);
    return true;
}

inline bool rayCapsuleD(const double o[3], const double d[3], double maxT,
                        const double a[3], const double b[3], double r,
                        double& outT, float outN[3]) noexcept {
    const double ba[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double oa[3] = {o[0] - a[0], o[1] - a[1], o[2] - a[2]};
    const double baba = ba[0] * ba[0] + ba[1] * ba[1] + ba[2] * ba[2];
    if (baba < 1e-12) return raySphereD(o, d, maxT, a, r, outT, outN);
    const double bard = ba[0] * d[0] + ba[1] * d[1] + ba[2] * d[2];
    const double baoa = ba[0] * oa[0] + ba[1] * oa[1] + ba[2] * oa[2];
    const double rdoa = d[0] * oa[0] + d[1] * oa[1] + d[2] * oa[2];
    const double oaoa = oa[0] * oa[0] + oa[1] * oa[1] + oa[2] * oa[2];
    const double k2 = baba - bard * bard;
    const double k1 = baba * rdoa - baoa * bard;
    const double k0 = baba * oaoa - baoa * baoa - r * r * baba;

    double bestT = maxT;
    bool hit = false;
    float bestN[3] = {0, 1, 0};
    if (k2 > 1e-12) {
        const double disc = k1 * k1 - k2 * k0;
        if (disc >= 0.0) {
            const double t = (-k1 - std::sqrt(disc)) / k2;
            if (t >= 0.0 && t < bestT) {
                const double y = baoa + t * bard;
                if (y >= 0.0 && y <= baba) {
                    const double s = y / baba;
                    const double hp[3] = {o[0] + d[0] * t, o[1] + d[1] * t, o[2] + d[2] * t};
                    const double cp[3] = {a[0] + ba[0] * s, a[1] + ba[1] * s, a[2] + ba[2] * s};
                    double n[3] = {hp[0] - cp[0], hp[1] - cp[1], hp[2] - cp[2]};
                    normalize3D(n, n);
                    bestT = t;
                    bestN[0] = static_cast<float>(n[0]); bestN[1] = static_cast<float>(n[1]); bestN[2] = static_cast<float>(n[2]);
                    hit = true;
                }
            }
        }
    }
    double capT = bestT;
    float capN[3];
    if (raySphereD(o, d, bestT, a, r, capT, capN)) {
        bestT = capT; hit = true; bestN[0] = capN[0]; bestN[1] = capN[1]; bestN[2] = capN[2];
    }
    if (raySphereD(o, d, bestT, b, r, capT, capN)) {
        bestT = capT; hit = true; bestN[0] = capN[0]; bestN[1] = capN[1]; bestN[2] = capN[2];
    }
    if (!hit) return false;
    outT = bestT;
    outN[0] = bestN[0]; outN[1] = bestN[1]; outN[2] = bestN[2];
    return true;
}

inline PoseD interpolatePoseD(const PoseD& prev, const PoseD& curr, float alpha) noexcept {
    if (alpha >= 1.0f && alpha <= 1.0f) return curr;
    if (alpha == 0.0f) return prev;
    const double a = static_cast<double>(alpha);
    PoseD out;
    out.p[0] = prev.p[0] + (curr.p[0] - prev.p[0]) * a;
    out.p[1] = prev.p[1] + (curr.p[1] - prev.p[1]) * a;
    out.p[2] = prev.p[2] + (curr.p[2] - prev.p[2]) * a;
    float px = prev.q[0], py = prev.q[1], pz = prev.q[2], pw = prev.q[3];
    const float dotQ = px * curr.q[0] + py * curr.q[1] + pz * curr.q[2] + pw * curr.q[3];
    if (dotQ < 0.0f) { px = -px; py = -py; pz = -pz; pw = -pw; }
    out.q[0] = px + (curr.q[0] - px) * alpha;
    out.q[1] = py + (curr.q[1] - py) * alpha;
    out.q[2] = pz + (curr.q[2] - pz) * alpha;
    out.q[3] = pw + (curr.q[3] - pw) * alpha;
    normalizeQuatF(out.q);
    return out;
}

struct InstancePrim {
    double min[3] = {0, 0, 0};
    double max[3] = {0, 0, 0};
    double p[3] = {0, 0, 0};
    double p2[3] = {0, 0, 0};
    float q[4] = {0, 0, 0, 1};
    float h[3] = {0.5f, 0.5f, 0.5f};
    float r = 0.5f;
};

struct BvhNode {
    double min[3] = {0, 0, 0};
    double max[3] = {0, 0, 0};
    std::int32_t leftOrFirst = 0;
    std::int32_t count = 0;
};

struct InstanceTableGeom {
    InstanceShape shape = InstanceShape::Box;
    std::vector<InstancePrim> prims;
    std::vector<std::uint32_t> primOrder;
    std::vector<BvhNode> nodes;
};

struct InstanceTableSnap {
    std::uint32_t bodySlot = kWorld;
    std::uint32_t layers = 1;
    std::shared_ptr<const InstanceTableGeom> geom;
    std::shared_ptr<const std::vector<std::uint8_t>> active;
};

struct FieldSnap {
    std::uint32_t bodySlot = kWorld;
    FieldDesc desc;
    std::shared_ptr<const FieldSampler> sampler;
};

struct StructureSnap {
    struct Member {
        float c[3] = {0, 0, 0};
        float q[4] = {0, 0, 0, 1};
        float h[3] = {0, 0, 0};
        float min[3] = {0, 0, 0};
        float max[3] = {0, 0, 0};
        std::uint32_t box0 = 0;
        std::uint32_t boxN = 0;
    };
    struct CellBox {
        std::uint32_t cell = 0;
        float c[3] = {0, 0, 0};  // in member local frame (bent + carved)
        float h[3] = {0, 0, 0};
    };
    std::uint32_t structureIndex = 0;
    std::uint32_t layers = 1;
    float lo[3] = {0, 0, 0};
    float hi[3] = {-1, -1, -1};
    std::vector<Member> members;
    std::vector<CellBox> boxes;
};

struct BodySnap {
    PoseD prev;
    PoseD curr;
    float linVel[3] = {0, 0, 0};
    float angVel[3] = {0, 0, 0};
    double aabbMin[3] = {0, 0, 0};
    double aabbMax[3] = {0, 0, 0};
    float half[3] = {0.5f, 0.5f, 0.5f};
    float radius = 0.5f;
    float halfHeight = 0.0f;
    float extentSize = 1.0f;
    std::uint32_t layers = 1;
    std::int32_t structure = -1;
    std::uint8_t geomKind = 0;  // 0=Aabb, 1=Box, 2=Sphere, 3=Capsule
    bool alive = false;
    bool awake = false;
    bool fixed = false;
    bool hasShape = false;
};

struct SnapBodyBvh {
    std::vector<std::uint32_t> order;
    std::vector<BvhNode> nodes;
};

struct WorldSnapshot {
    Counts counts;
    std::uint64_t stepCount = 0;
    double simTime = 0.0;
    float lastDt = 1.0f / 60.0f;
    std::vector<BodySnap> bodies;
    std::shared_ptr<const SnapBodyBvh> staticBvh;
    SnapBodyBvh dynamicBvh;
    std::vector<FieldSnap> fields;
    std::vector<InstanceTableSnap> tables;
    std::vector<std::shared_ptr<const StructureSnap>> structures;
};

void raycastInstanceGeom(const InstanceTableGeom& geom, const std::vector<std::uint8_t>& active,
                         std::uint32_t bodySlot, const double o[3], const double d[3], RayHitD& best);
void raycastFieldSnap(const FieldSnap& f, const double o[3], const double d[3], RayHitD& best);
void raycastStructureSnap(const StructureSnap& s, const double o[3], const double d[3], RayHitD& best);

}  // namespace snap_detail

}  // namespace bro::dynamics
