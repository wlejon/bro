#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;

namespace {

inline void normalize3(const double in[3], double out[3]) noexcept {
    const double l = std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
    if (l > 1e-12) {
        out[0] = in[0] / l; out[1] = in[1] / l; out[2] = in[2] / l;
    } else {
        out[0] = 0.0; out[1] = 1.0; out[2] = 0.0;
    }
}

inline void normalizeQuat(float q[4]) noexcept {
    const float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (l > 1e-7f) {
        const float inv = 1.0f / l;
        q[0] *= inv; q[1] *= inv; q[2] *= inv; q[3] *= inv;
    } else {
        q[0] = 0.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 1.0f;
    }
}

inline void quatRotateVec(const float q[4], const double v[3], double out[3]) noexcept {
    const double qx = q[0], qy = q[1], qz = q[2], qw = q[3];
    const double tx = 2.0 * (qy * v[2] - qz * v[1]);
    const double ty = 2.0 * (qz * v[0] - qx * v[2]);
    const double tz = 2.0 * (qx * v[1] - qy * v[0]);
    out[0] = v[0] + qw * tx + (qy * tz - qz * ty);
    out[1] = v[1] + qw * ty + (qz * tx - qx * tz);
    out[2] = v[2] + qw * tz + (qx * ty - qy * tx);
}

inline void quatInvRotateVec(const float q[4], const double v[3], double out[3]) noexcept {
    const float conj[4] = {-q[0], -q[1], -q[2], q[3]};
    quatRotateVec(conj, v, out);
}

inline bool aabbOverlap(const double aMin[3], const double aMax[3],
                        const double bMin[3], const double bMax[3]) noexcept {
    return aMin[0] <= bMax[0] && aMax[0] >= bMin[0] &&
           aMin[1] <= bMax[1] && aMax[1] >= bMin[1] &&
           aMin[2] <= bMax[2] && aMax[2] >= bMin[2];
}

inline bool rayAabb(const double o[3], const double invD[3], double maxT,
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

inline bool rayObb(const double o[3], const double d[3], double maxT,
                   const double center[3], const float q[4], const float h[3],
                   double& outT, float outN[3]) noexcept {
    const double rel[3] = {o[0] - center[0], o[1] - center[1], o[2] - center[2]};
    double lo[3], ld[3];
    quatInvRotateVec(q, rel, lo);
    quatInvRotateVec(q, d, ld);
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
    quatRotateVec(q, ln, wn);
    outN[0] = static_cast<float>(wn[0]);
    outN[1] = static_cast<float>(wn[1]);
    outN[2] = static_cast<float>(wn[2]);
    return true;
}

inline bool raySphere(const double o[3], const double d[3], double maxT,
                      const double center[3], double r, double& outT, float outN[3]) noexcept {
    const double oc[3] = {o[0] - center[0], o[1] - center[1], o[2] - center[2]};
    const double b = oc[0] * d[0] + oc[1] * d[1] + oc[2] * d[2];
    const double c = oc[0] * oc[0] + oc[1] * oc[1] + oc[2] * oc[2] - r * r;
    if (c <= 0.0) {
        outT = 0.0;
        double n[3];
        normalize3(oc, n);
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

inline bool rayCapsule(const double o[3], const double d[3], double maxT,
                       const double a[3], const double b[3], double r,
                       double& outT, float outN[3]) noexcept {
    const double ba[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double oa[3] = {o[0] - a[0], o[1] - a[1], o[2] - a[2]};
    const double baba = ba[0] * ba[0] + ba[1] * ba[1] + ba[2] * ba[2];
    if (baba < 1e-12) return raySphere(o, d, maxT, a, r, outT, outN);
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
                    normalize3(n, n);
                    bestT = t;
                    bestN[0] = static_cast<float>(n[0]); bestN[1] = static_cast<float>(n[1]); bestN[2] = static_cast<float>(n[2]);
                    hit = true;
                }
            }
        }
    }
    double capT = bestT;
    float capN[3];
    if (raySphere(o, d, bestT, a, r, capT, capN)) {
        bestT = capT; hit = true; bestN[0] = capN[0]; bestN[1] = capN[1]; bestN[2] = capN[2];
    }
    if (raySphere(o, d, bestT, b, r, capT, capN)) {
        bestT = capT; hit = true; bestN[0] = capN[0]; bestN[1] = capN[1]; bestN[2] = capN[2];
    }
    if (!hit) return false;
    outT = bestT;
    outN[0] = bestN[0]; outN[1] = bestN[1]; outN[2] = bestN[2];
    return true;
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

struct CachedInstanceBody {
    b3BodyId bodyId = b3_nullBodyId;
    std::uint64_t lastUsed = 0;
};

void parseInstanceRows(InstanceShape shape, const double* rows, std::size_t count,
                       std::vector<InstancePrim>& out) {
    out.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        InstancePrim& pr = out[i];
        if (shape == InstanceShape::Box) {
            const double* r = rows + i * 10;
            pr.p[0] = r[0]; pr.p[1] = r[1]; pr.p[2] = r[2];
            pr.q[0] = static_cast<float>(r[3]); pr.q[1] = static_cast<float>(r[4]);
            pr.q[2] = static_cast<float>(r[5]); pr.q[3] = static_cast<float>(r[6]);
            normalizeQuat(pr.q);
            pr.h[0] = std::max(1e-4f, static_cast<float>(std::fabs(r[7])));
            pr.h[1] = std::max(1e-4f, static_cast<float>(std::fabs(r[8])));
            pr.h[2] = std::max(1e-4f, static_cast<float>(std::fabs(r[9])));
        } else if (shape == InstanceShape::YawBox) {
            const double* r = rows + i * 7;
            pr.p[0] = r[0]; pr.p[1] = r[1]; pr.p[2] = r[2];
            const double halfYaw = 0.5 * r[3];
            pr.q[0] = 0.0f; pr.q[1] = static_cast<float>(std::sin(halfYaw));
            pr.q[2] = 0.0f; pr.q[3] = static_cast<float>(std::cos(halfYaw));
            pr.h[0] = std::max(1e-4f, static_cast<float>(std::fabs(r[4])));
            pr.h[1] = std::max(1e-4f, static_cast<float>(std::fabs(r[5])));
            pr.h[2] = std::max(1e-4f, static_cast<float>(std::fabs(r[6])));
        } else if (shape == InstanceShape::Sphere) {
            const double* r = rows + i * 4;
            pr.p[0] = r[0]; pr.p[1] = r[1]; pr.p[2] = r[2];
            pr.r = std::max(1e-4f, static_cast<float>(std::fabs(r[3])));
            for (int k = 0; k < 3; ++k) { pr.min[k] = pr.p[k] - pr.r; pr.max[k] = pr.p[k] + pr.r; }
            continue;
        } else {
            const double* r = rows + i * 7;
            pr.p[0] = r[0]; pr.p[1] = r[1]; pr.p[2] = r[2];
            pr.p2[0] = r[3]; pr.p2[1] = r[4]; pr.p2[2] = r[5];
            pr.r = std::max(1e-4f, static_cast<float>(std::fabs(r[6])));
            for (int k = 0; k < 3; ++k) {
                pr.min[k] = std::min(pr.p[k], pr.p2[k]) - pr.r;
                pr.max[k] = std::max(pr.p[k], pr.p2[k]) + pr.r;
            }
            continue;
        }
        const double ax[3] = {1, 0, 0}, ay[3] = {0, 1, 0}, az[3] = {0, 0, 1};
        double wx[3], wy[3], wz[3];
        quatRotateVec(pr.q, ax, wx);
        quatRotateVec(pr.q, ay, wy);
        quatRotateVec(pr.q, az, wz);
        for (int k = 0; k < 3; ++k) {
            const double ext = std::fabs(wx[k]) * pr.h[0] + std::fabs(wy[k]) * pr.h[1] + std::fabs(wz[k]) * pr.h[2];
            pr.min[k] = pr.p[k] - ext;
            pr.max[k] = pr.p[k] + ext;
        }
    }
}

}  // namespace

struct InstanceTableState {
    std::uint32_t bodySlot = kWorld;
    BodyDesc bodyDesc;
    InstanceShape shape = InstanceShape::Box;
    int maxCached = 512;
    std::vector<InstancePrim> prims;
    std::vector<std::uint8_t> active;
    std::vector<std::uint32_t> primOrder;
    std::vector<BvhNode> nodes;
    std::unordered_map<std::uint32_t, CachedInstanceBody> cached;

    ~InstanceTableState() { clearCache(); }

    void clearCache() {
        for (auto& [idx, rec] : cached) {
            if (b3Body_IsValid(rec.bodyId)) b3DestroyBody(rec.bodyId);
        }
        cached.clear();
    }

    // As FieldState::evictIfFull: never a body used at `tick`.
    void evictIfFull(std::uint64_t tick) {
        const std::size_t limit = static_cast<std::size_t>(std::max(16, maxCached));
        while (cached.size() > limit) {
            auto oldest = cached.begin();
            for (auto it = cached.begin(); it != cached.end(); ++it) {
                if (it->second.lastUsed < oldest->second.lastUsed) oldest = it;
            }
            if (oldest->second.lastUsed >= tick) return;
            if (b3Body_IsValid(oldest->second.bodyId)) b3DestroyBody(oldest->second.bodyId);
            cached.erase(oldest);
        }
    }

    void rebuildBvh() {
        nodes.clear();
        const std::size_t n = prims.size();
        primOrder.resize(n);
        for (std::size_t i = 0; i < n; ++i) primOrder[i] = static_cast<std::uint32_t>(i);
        if (n == 0) return;
        nodes.reserve(n * 2);
        nodes.emplace_back();
        buildNode(0, 0, static_cast<std::int32_t>(n));
    }

    void buildNode(std::int32_t nodeIdx, std::int32_t first, std::int32_t count) {
        double mn[3] = {1e30, 1e30, 1e30}, mx[3] = {-1e30, -1e30, -1e30};
        double cMin[3] = {1e30, 1e30, 1e30}, cMax[3] = {-1e30, -1e30, -1e30};
        for (std::int32_t i = 0; i < count; ++i) {
            const InstancePrim& pr = prims[primOrder[static_cast<std::size_t>(first + i)]];
            for (int k = 0; k < 3; ++k) {
                mn[k] = std::min(mn[k], pr.min[k]);
                mx[k] = std::max(mx[k], pr.max[k]);
                const double c = 0.5 * (pr.min[k] + pr.max[k]);
                cMin[k] = std::min(cMin[k], c); cMax[k] = std::max(cMax[k], c);
            }
        }
        for (int k = 0; k < 3; ++k) {
            nodes[static_cast<std::size_t>(nodeIdx)].min[k] = mn[k];
            nodes[static_cast<std::size_t>(nodeIdx)].max[k] = mx[k];
        }
        if (count <= 4) {
            nodes[static_cast<std::size_t>(nodeIdx)].leftOrFirst = first;
            nodes[static_cast<std::size_t>(nodeIdx)].count = count;
            return;
        }
        int axis = 0;
        double bestSpan = cMax[0] - cMin[0];
        if (cMax[1] - cMin[1] > bestSpan) { bestSpan = cMax[1] - cMin[1]; axis = 1; }
        if (cMax[2] - cMin[2] > bestSpan) { bestSpan = cMax[2] - cMin[2]; axis = 2; }
        const std::int32_t mid = count / 2;
        std::nth_element(
            primOrder.begin() + first,
            primOrder.begin() + first + mid,
            primOrder.begin() + first + count,
            [&](std::uint32_t a, std::uint32_t b) {
                return (prims[a].min[axis] + prims[a].max[axis]) < (prims[b].min[axis] + prims[b].max[axis]);
            });
        const std::int32_t left = static_cast<std::int32_t>(nodes.size());
        nodes[static_cast<std::size_t>(nodeIdx)].leftOrFirst = left;
        nodes[static_cast<std::size_t>(nodeIdx)].count = 0;
        nodes.emplace_back();
        nodes.emplace_back();
        buildNode(left, first, mid);
        buildNode(left + 1, first + mid, count - mid);
    }

    void queryAabb(const double mn[3], const double mx[3], std::vector<std::uint32_t>& out) const {
        if (nodes.empty()) return;
        std::int32_t stack[64];
        int sp = 0;
        stack[sp++] = 0;
        while (sp > 0) {
            const BvhNode& node = nodes[static_cast<std::size_t>(stack[--sp])];
            if (!aabbOverlap(mn, mx, node.min, node.max)) continue;
            if (node.count > 0) {
                for (std::int32_t i = 0; i < node.count; ++i) {
                    const std::uint32_t idx = primOrder[static_cast<std::size_t>(node.leftOrFirst + i)];
                    if (active[idx] && aabbOverlap(mn, mx, prims[idx].min, prims[idx].max)) out.push_back(idx);
                }
            } else if (sp + 2 <= 64) {
                stack[sp++] = node.leftOrFirst;
                stack[sp++] = node.leftOrFirst + 1;
            }
        }
    }
};

namespace {

void materializeInstance(b3WorldId worldId, const b3ShapeDef& sd, InstanceTableState& t,
                         std::uint32_t idx, std::uint64_t tick) {
    auto it = t.cached.find(idx);
    if (it != t.cached.end()) { it->second.lastUsed = tick; return; }
    const InstancePrim& pr = t.prims[idx];
    b3BodyDef bd = b3DefaultBodyDef();
    bd.type = b3_staticBody;
    bd.userData = tag(t.bodySlot);

    b3BodyId bid = b3_nullBodyId;
    if (t.shape == InstanceShape::Box || t.shape == InstanceShape::YawBox) {
        bd.position = b3Pos{pr.p[0], pr.p[1], pr.p[2]};
        bd.rotation = quat(pr.q);
        bid = b3CreateBody(worldId, &bd);
        const b3BoxHull hull = b3MakeBoxHull(pr.h[0], pr.h[1], pr.h[2]);
        b3CreateHullShape(bid, &sd, &hull.base);
    } else if (t.shape == InstanceShape::Sphere) {
        bd.position = b3Pos{pr.p[0], pr.p[1], pr.p[2]};
        bid = b3CreateBody(worldId, &bd);
        const b3Sphere s{b3Vec3{0, 0, 0}, pr.r};
        b3CreateSphereShape(bid, &sd, &s);
    } else if (t.shape == InstanceShape::Capsule) {
        const double mx = 0.5 * (pr.p[0] + pr.p2[0]);
        const double my = 0.5 * (pr.p[1] + pr.p2[1]);
        const double mz = 0.5 * (pr.p[2] + pr.p2[2]);
        bd.position = b3Pos{mx, my, mz};
        bid = b3CreateBody(worldId, &bd);
        const b3Capsule cap{
            b3Vec3{static_cast<float>(pr.p[0] - mx), static_cast<float>(pr.p[1] - my), static_cast<float>(pr.p[2] - mz)},
            b3Vec3{static_cast<float>(pr.p2[0] - mx), static_cast<float>(pr.p2[1] - my), static_cast<float>(pr.p2[2] - mz)},
            pr.r};
        b3CreateCapsuleShape(bid, &sd, &cap);
    }
    if (b3Body_IsValid(bid)) {
        t.cached.emplace(idx, CachedInstanceBody{bid, tick});
        t.evictIfFull(tick);
    }
}

void raycastOneTable(const InstanceTableState& t, const double o[3], const double d[3], RayHitD& best) {
    if (t.nodes.empty()) return;
    const double invD[3] = {
        std::fabs(d[0]) > 1e-12 ? 1.0 / d[0] : (d[0] >= 0.0 ? 1e30 : -1e30),
        std::fabs(d[1]) > 1e-12 ? 1.0 / d[1] : (d[1] >= 0.0 ? 1e30 : -1e30),
        std::fabs(d[2]) > 1e-12 ? 1.0 / d[2] : (d[2] >= 0.0 ? 1e30 : -1e30),
    };
    struct StackItem { std::int32_t node; double nearT; };
    StackItem stack[64];
    int sp = 0;
    double rootNear = 0.0;
    if (!rayAabb(o, invD, best.distance, t.nodes[0].min, t.nodes[0].max, rootNear)) return;
    stack[sp++] = {0, rootNear};
    while (sp > 0) {
        const StackItem cur = stack[--sp];
        if (cur.nearT >= best.distance) continue;
        const BvhNode& node = t.nodes[static_cast<std::size_t>(cur.node)];
        if (node.count > 0) {
            for (std::int32_t i = 0; i < node.count; ++i) {
                const std::uint32_t idx = t.primOrder[static_cast<std::size_t>(node.leftOrFirst + i)];
                if (!t.active[idx]) continue;
                const InstancePrim& pr = t.prims[idx];
                double pNear = 0.0;
                if (!rayAabb(o, invD, best.distance, pr.min, pr.max, pNear)) continue;
                double hitT = best.distance;
                float hitN[3] = {0, 1, 0};
                bool hit = false;
                if (t.shape == InstanceShape::Box || t.shape == InstanceShape::YawBox) {
                    hit = rayObb(o, d, best.distance, pr.p, pr.q, pr.h, hitT, hitN);
                } else if (t.shape == InstanceShape::Sphere) {
                    hit = raySphere(o, d, best.distance, pr.p, pr.r, hitT, hitN);
                } else {
                    hit = rayCapsule(o, d, best.distance, pr.p, pr.p2, pr.r, hitT, hitN);
                }
                const bool closer = hitT < best.distance;
                const bool resolveInst = (best.hit && best.body == t.bodySlot && best.instance < 0 &&
                                          hitT <= best.distance + 1e-3);
                if (hit && (closer || resolveInst)) {
                    best.hit = true;
                    best.body = t.bodySlot;
                    best.instance = static_cast<std::int32_t>(idx);
                    best.distance = hitT;
                    best.point[0] = o[0] + d[0] * hitT;
                    best.point[1] = o[1] + d[1] * hitT;
                    best.point[2] = o[2] + d[2] * hitT;
                    best.normal[0] = hitN[0]; best.normal[1] = hitN[1]; best.normal[2] = hitN[2];
                }
            }
        } else {
            const std::int32_t l = node.leftOrFirst, r = l + 1;
            double nl = 0.0, nr = 0.0;
            const bool hl = rayAabb(o, invD, best.distance, t.nodes[static_cast<std::size_t>(l)].min,
                                    t.nodes[static_cast<std::size_t>(l)].max, nl);
            const bool hr = rayAabb(o, invD, best.distance, t.nodes[static_cast<std::size_t>(r)].min,
                                    t.nodes[static_cast<std::size_t>(r)].max, nr);
            if (hl && hr && sp + 2 <= 64) {
                if (nl < nr) { stack[sp++] = {r, nr}; stack[sp++] = {l, nl}; }
                else         { stack[sp++] = {l, nl}; stack[sp++] = {r, nr}; }
            } else if (hl && sp + 1 <= 64) {
                stack[sp++] = {l, nl};
            } else if (hr && sp + 1 <= 64) {
                stack[sp++] = {r, nr};
            }
        }
    }
}

}  // namespace

void World::Impl::destroyInstanceTables() {
    for (auto& t : instanceTables) if (t) t->clearCache();
    instanceTables.clear();
}

void World::Impl::removeTableForBody(std::uint32_t body) {
    for (std::size_t i = 0; i < instanceTables.size(); ++i) {
        if (instanceTables[i] && instanceTables[i]->bodySlot == body) {
            instanceTables[i]->clearCache();
            instanceTables.erase(instanceTables.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

void World::Impl::ensureTablesForAABB(const double min[3], const double max[3],
                                      std::uint32_t mask, std::uint64_t tick) const {
    auto& self = const_cast<World::Impl&>(*this);
    std::vector<std::uint32_t> hits;
    for (auto& tp : self.instanceTables) {
        if (!tp || !(tp->bodyDesc.layers & mask)) continue;
        hits.clear();
        tp->queryAabb(min, max, hits);
        if (hits.empty()) continue;
        BodyDesc sdDesc = tp->bodyDesc;
        sdDesc.mass = 0.0f;
        sdDesc.events = false;
        const b3ShapeDef sd = self.shape(sdDesc, 0.0f);
        const std::size_t cap = std::min<std::size_t>(hits.size(), 32);
        for (std::size_t i = 0; i < cap; ++i) {
            materializeInstance(self.world, sd, *tp, hits[i], tick);
        }
    }
}

void World::Impl::ensureBridgesForAwakeBodies(float dt) {
    const double stepDt = std::max(0.0, static_cast<double>(dt));
    const std::uint64_t tick = ++bridgeTick;
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        const BodyRec& r = bodies[i];
        if (!r.alive || r.fixed || !b3Body_IsValid(r.id)) continue;
        if (!b3Body_IsAwake(r.id)) continue;
        const b3Pos p = b3Body_GetTransform(r.id).p;
        const b3Vec3 v = b3Body_GetLinearVelocity(r.id);
        const b3AABB box = b3Body_ComputeAABB(r.id);
        const double hx = std::max(0.5 * static_cast<double>(r.extentSize),
                                   0.5 * static_cast<double>(box.upperBound.x - box.lowerBound.x)) + 0.5;
        const double hy = std::max(0.5 * static_cast<double>(r.extentSize),
                                   0.5 * static_cast<double>(box.upperBound.y - box.lowerBound.y)) + 0.5;
        const double hz = std::max(0.5 * static_cast<double>(r.extentSize),
                                   0.5 * static_cast<double>(box.upperBound.z - box.lowerBound.z)) + 0.5;
        const double dx = static_cast<double>(v.x) * stepDt;
        const double dy = static_cast<double>(v.y) * stepDt;
        const double dz = static_cast<double>(v.z) * stepDt;
        const double mn[3] = {p.x + std::min(0.0, dx) - hx, p.y + std::min(0.0, dy) - hy, p.z + std::min(0.0, dz) - hz};
        const double mx[3] = {p.x + std::max(0.0, dx) + hx, p.y + std::max(0.0, dy) + hy, p.z + std::max(0.0, dz) + hz};
        ensureBridgesForAABB(mn, mx, 0xFFFFFFFFu, tick);
    }
}

void World::Impl::raycastTables(const double origin[3], const double dirUnit[3],
                                std::uint32_t mask, RayHitD& best) const {
    for (const auto& t : instanceTables) {
        if (t && (t->bodyDesc.layers & mask)) raycastOneTable(*t, origin, dirUnit, best);
    }
}

std::uint32_t World::addInstanceTable(const BodyDesc& d, InstanceShape shape, const double* rows,
                                      std::size_t count, int maxCachedBodies) {
    if (count > 0 && !rows) return kWorld;
    auto state = std::make_shared<InstanceTableState>();
    state->bodyDesc = d;
    state->shape = shape;
    state->maxCached = std::clamp(maxCachedBodies, 16, 4096);
    parseInstanceRows(shape, rows, count, state->prims);
    state->active.assign(count, 1u);
    state->rebuildBvh();
    const std::uint32_t slot = impl_->allocVirtualStaticSlot(d, 4.0f);
    state->bodySlot = slot;
    impl_->instanceTables.push_back(std::move(state));
    return slot;
}

void World::updateInstanceTable(std::uint32_t body, InstanceShape shape, const double* rows, std::size_t count) {
    InstanceTableState* t = nullptr;
    for (const auto& tp : impl_->instanceTables) {
        if (tp && tp->bodySlot == body) { t = tp.get(); break; }
    }
    if (!t || (count > 0 && !rows)) return;
    t->clearCache();
    t->shape = shape;
    parseInstanceRows(shape, rows, count, t->prims);
    t->active.assign(count, 1u);
    t->rebuildBvh();
}

void World::setInstanceActive(std::uint32_t body, std::uint32_t index, bool active) {
    InstanceTableState* t = nullptr;
    for (const auto& tp : impl_->instanceTables) {
        if (tp && tp->bodySlot == body) { t = tp.get(); break; }
    }
    if (!t || index >= t->active.size()) return;
    const std::uint8_t next = active ? 1u : 0u;
    if (t->active[index] == next) return;
    t->active[index] = next;
    if (!active) {
        auto it = t->cached.find(index);
        if (it != t->cached.end()) {
            if (b3Body_IsValid(it->second.bodyId)) b3DestroyBody(it->second.bodyId);
            t->cached.erase(it);
        }
    }
}

std::size_t World::writeInstances(const std::uint32_t* bodies, std::size_t count, InstanceFormat fmt,
                                  const double origin[3], const float* scales, std::size_t scaleStride,
                                  const float* colors, std::size_t colorStride, float* out) const {
    if (!bodies || !out || count == 0) return 0;
    const double ox = origin ? origin[0] : 0.0;
    const double oy = origin ? origin[1] : 0.0;
    const double oz = origin ? origin[2] : 0.0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t b = bodies[i];
        PoseD p{};
        bool awake = false;
        if (hasBody(b) && b3Body_IsValid(impl_->bodies[b].id)) {
            p = poseD(b);
            awake = b3Body_IsAwake(impl_->bodies[b].id);
        }
        const float px = static_cast<float>(p.p[0] - ox);
        const float py = static_cast<float>(p.p[1] - oy);
        const float pz = static_cast<float>(p.p[2] - oz);
        const float qx = p.q[0], qy = p.q[1], qz = p.q[2], qw = p.q[3];
        if (fmt == InstanceFormat::Pose7) {
            float* o = out + i * 7;
            o[0] = px; o[1] = py; o[2] = pz; o[3] = qx; o[4] = qy; o[5] = qz; o[6] = qw;
            continue;
        }
        if (fmt == InstanceFormat::Pose8) {
            float* o = out + i * 8;
            o[0] = px; o[1] = py; o[2] = pz; o[3] = awake ? 1.0f : 0.0f;
            o[4] = qx; o[5] = qy; o[6] = qz; o[7] = qw;
            continue;
        }
        float sx = 1.0f, sy = 1.0f, sz = 1.0f;
        if (scales) {
            if (scaleStride == 3) {
                sx = scales[i * 3]; sy = scales[i * 3 + 1]; sz = scales[i * 3 + 2];
            } else if (scaleStride == 1) {
                sx = sy = sz = scales[i];
            } else if (scaleStride == 0) {
                sx = scales[0]; sy = scales[1]; sz = scales[2];
            }
        }
        const float xx = qx * qx, yy = qy * qy, zz = qz * qz;
        const float xy = qx * qy, xz = qx * qz, yz = qy * qz;
        const float wx = qw * qx, wy = qw * qy, wz = qw * qz;
        float* o = out + i * 16;
        o[0] = (1.0f - 2.0f * (yy + zz)) * sx;
        o[1] = (2.0f * (xy - wz)) * sy;
        o[2] = (2.0f * (xz + wy)) * sz;
        o[3] = px;
        o[4] = (2.0f * (xy + wz)) * sx;
        o[5] = (1.0f - 2.0f * (xx + zz)) * sy;
        o[6] = (2.0f * (yz - wx)) * sz;
        o[7] = py;
        o[8] = (2.0f * (xz - wy)) * sx;
        o[9] = (2.0f * (yz + wx)) * sy;
        o[10] = (1.0f - 2.0f * (xx + yy)) * sz;
        o[11] = pz;
        if (colors && colorStride == 4) {
            o[12] = colors[i * 4]; o[13] = colors[i * 4 + 1];
            o[14] = colors[i * 4 + 2]; o[15] = colors[i * 4 + 3];
        } else {
            o[12] = 1.0f; o[13] = 1.0f; o[14] = 1.0f; o[15] = 1.0f;
        }
    }
    return count;
}

}  // namespace bro::dynamics
