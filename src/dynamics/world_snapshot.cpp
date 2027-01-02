// Lock-free 360 fps WorldSnapshot publishing, concurrent raycasts, and dual-pose interpolation.
#include "world_internal.h"
#include "world_snapshot.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;
using namespace snap_detail;

namespace {

inline bool rayAabbF(const float o[3], const float d[3], float maxT,
                     const float mn[3], const float mx[3], float& outNear) noexcept {
    float t0 = 0.0f, t1 = maxT;
    for (int k = 0; k < 3; ++k) {
        if (std::fabs(d[k]) < 1e-9f) {
            if (o[k] < mn[k] || o[k] > mx[k]) return false;
            continue;
        }
        float ta = (mn[k] - o[k]) / d[k];
        float tb = (mx[k] - o[k]) / d[k];
        if (ta > tb) std::swap(ta, tb);
        if (ta > t0) t0 = ta;
        if (tb < t1) t1 = tb;
        if (t0 > t1) return false;
    }
    outNear = t0;
    return true;
}

inline bool rayLocalBoxF(const float lo[3], const float ld[3], const float c[3], const float h[3],
                         float maxT, float& outT, int& outAxis) noexcept {
    float t0 = 0.0f, t1 = maxT;
    int hitAxis = -1;
    for (int k = 0; k < 3; ++k) {
        const float p = lo[k] - c[k];
        const float v = ld[k];
        if (std::fabs(v) < 1e-9f) {
            if (std::fabs(p) > h[k]) return false;
            continue;
        }
        float ta = (-h[k] - p) / v;
        float tb = (h[k] - p) / v;
        if (ta > tb) std::swap(ta, tb);
        if (ta > t0) { t0 = ta; hitAxis = k; }
        if (tb < t1) t1 = tb;
        if (t0 > t1) return false;
    }
    if (t0 < 0.0f || t0 >= maxT) return false;
    outT = t0;
    outAxis = hitAxis;
    return true;
}

inline void quatRotateVecF(const float q[4], const float v[3], float out[3]) noexcept {
    const float qx = q[0], qy = q[1], qz = q[2], qw = q[3];
    const float tx = 2.0f * (qy * v[2] - qz * v[1]);
    const float ty = 2.0f * (qz * v[0] - qx * v[2]);
    const float tz = 2.0f * (qx * v[1] - qy * v[0]);
    out[0] = v[0] + qw * tx + (qy * tz - qz * ty);
    out[1] = v[1] + qw * ty + (qz * tx - qx * tz);
    out[2] = v[2] + qw * tz + (qx * ty - qy * tx);
}

inline void quatInvRotateVecF(const float q[4], const float v[3], float out[3]) noexcept {
    const float conj[4] = {-q[0], -q[1], -q[2], q[3]};
    quatRotateVecF(conj, v, out);
}

void buildBodyBvhNode(const std::vector<BodySnap>& bodies, SnapBodyBvh& bvh,
                      std::int32_t nodeIdx, std::int32_t first, std::int32_t count) {
    double mn[3] = {1e30, 1e30, 1e30}, mx[3] = {-1e30, -1e30, -1e30};
    double cMin[3] = {1e30, 1e30, 1e30}, cMax[3] = {-1e30, -1e30, -1e30};
    for (std::int32_t i = 0; i < count; ++i) {
        const BodySnap& bs = bodies[bvh.order[static_cast<std::size_t>(first + i)]];
        for (int k = 0; k < 3; ++k) {
            mn[k] = std::min(mn[k], bs.aabbMin[k]);
            mx[k] = std::max(mx[k], bs.aabbMax[k]);
            const double c = 0.5 * (bs.aabbMin[k] + bs.aabbMax[k]);
            cMin[k] = std::min(cMin[k], c);
            cMax[k] = std::max(cMax[k], c);
        }
    }
    for (int k = 0; k < 3; ++k) {
        bvh.nodes[static_cast<std::size_t>(nodeIdx)].min[k] = mn[k];
        bvh.nodes[static_cast<std::size_t>(nodeIdx)].max[k] = mx[k];
    }
    if (count <= 4) {
        bvh.nodes[static_cast<std::size_t>(nodeIdx)].leftOrFirst = first;
        bvh.nodes[static_cast<std::size_t>(nodeIdx)].count = count;
        return;
    }
    int axis = 0;
    double span = cMax[0] - cMin[0];
    if (cMax[1] - cMin[1] > span) { span = cMax[1] - cMin[1]; axis = 1; }
    if (cMax[2] - cMin[2] > span) { span = cMax[2] - cMin[2]; axis = 2; }
    const std::int32_t mid = count / 2;
    std::nth_element(
        bvh.order.begin() + first,
        bvh.order.begin() + first + mid,
        bvh.order.begin() + first + count,
        [&](std::uint32_t a, std::uint32_t b) {
            return (bodies[a].aabbMin[axis] + bodies[a].aabbMax[axis]) <
                   (bodies[b].aabbMin[axis] + bodies[b].aabbMax[axis]);
        });
    const std::int32_t left = static_cast<std::int32_t>(bvh.nodes.size());
    bvh.nodes[static_cast<std::size_t>(nodeIdx)].leftOrFirst = left;
    bvh.nodes[static_cast<std::size_t>(nodeIdx)].count = 0;
    bvh.nodes.emplace_back();
    bvh.nodes.emplace_back();
    buildBodyBvhNode(bodies, bvh, left, first, mid);
    buildBodyBvhNode(bodies, bvh, left + 1, first + mid, count - mid);
}

void buildBodyBvh(const std::vector<BodySnap>& bodies, bool fixedOnly, SnapBodyBvh& out) {
    out.order.clear();
    out.nodes.clear();
    out.order.reserve(bodies.size());
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(bodies.size()); ++i) {
        const BodySnap& bs = bodies[i];
        if (!bs.alive || !bs.hasShape || bs.fixed != fixedOnly) continue;
        out.order.push_back(i);
    }
    if (out.order.empty()) return;
    out.nodes.reserve(out.order.size() * 2);
    out.nodes.emplace_back();
    buildBodyBvhNode(bodies, out, 0, 0, static_cast<std::int32_t>(out.order.size()));
}

void raycastBodyBvh(const std::vector<BodySnap>& bodies, const SnapBodyBvh& bvh,
                    const double o[3], const double d[3], const double invD[3],
                    std::uint32_t mask, RayHitD& best) {
    if (bvh.nodes.empty()) return;
    struct StackItem { std::int32_t node; double nearT; };
    StackItem stack[64];
    int sp = 0;
    double rootNear = 0.0;
    if (!rayAabbD(o, invD, best.distance, bvh.nodes[0].min, bvh.nodes[0].max, rootNear)) return;
    stack[sp++] = {0, rootNear};
    while (sp > 0) {
        const StackItem cur = stack[--sp];
        if (cur.nearT >= best.distance) continue;
        const BvhNode& node = bvh.nodes[static_cast<std::size_t>(cur.node)];
        if (node.count > 0) {
            for (std::int32_t i = 0; i < node.count; ++i) {
                const std::uint32_t slot = bvh.order[static_cast<std::size_t>(node.leftOrFirst + i)];
                const BodySnap& bs = bodies[slot];
                if (!bs.alive || !(bs.layers & mask)) continue;
                double bNear = 0.0;
                if (!rayAabbD(o, invD, best.distance, bs.aabbMin, bs.aabbMax, bNear)) continue;
                double hitT = best.distance;
                float hitN[3] = {0, 1, 0};
                bool hit = false;
                if (bs.geomKind == 1) {
                    hit = rayObbD(o, d, best.distance, bs.curr.p, bs.curr.q, bs.half, hitT, hitN);
                } else if (bs.geomKind == 2) {
                    hit = raySphereD(o, d, best.distance, bs.curr.p, static_cast<double>(bs.radius), hitT, hitN);
                } else if (bs.geomKind == 3) {
                    const double localA[3] = {0.0, -static_cast<double>(bs.halfHeight), 0.0};
                    const double localB[3] = {0.0, static_cast<double>(bs.halfHeight), 0.0};
                    double wa[3], wb[3];
                    quatRotateVecD(bs.curr.q, localA, wa);
                    quatRotateVecD(bs.curr.q, localB, wb);
                    for (int k = 0; k < 3; ++k) { wa[k] += bs.curr.p[k]; wb[k] += bs.curr.p[k]; }
                    hit = rayCapsuleD(o, d, best.distance, wa, wb, static_cast<double>(bs.radius), hitT, hitN);
                } else {
                    const double mid[3] = {0.5 * (bs.aabbMin[0] + bs.aabbMax[0]),
                                           0.5 * (bs.aabbMin[1] + bs.aabbMax[1]),
                                           0.5 * (bs.aabbMin[2] + bs.aabbMax[2])};
                    const float h[3] = {static_cast<float>(0.5 * (bs.aabbMax[0] - bs.aabbMin[0])),
                                        static_cast<float>(0.5 * (bs.aabbMax[1] - bs.aabbMin[1])),
                                        static_cast<float>(0.5 * (bs.aabbMax[2] - bs.aabbMin[2]))};
                    const float idQ[4] = {0, 0, 0, 1};
                    hit = rayObbD(o, d, best.distance, mid, idQ, h, hitT, hitN);
                }
                if (hit && hitT < best.distance) {
                    best.hit = true;
                    best.body = slot;
                    best.instance = -1;
                    best.structure = bs.structure;
                    best.cell = -1;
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
            const bool hl = rayAabbD(o, invD, best.distance, bvh.nodes[static_cast<std::size_t>(l)].min,
                                     bvh.nodes[static_cast<std::size_t>(l)].max, nl);
            const bool hr = rayAabbD(o, invD, best.distance, bvh.nodes[static_cast<std::size_t>(r)].min,
                                     bvh.nodes[static_cast<std::size_t>(r)].max, nr);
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

void writeRowFromDualPose(const PoseD& prev, const PoseD& curr, bool awake, float extentSize,
                          float alpha, InstanceFormat fmt, const ReferenceFrame* frame,
                          const double origin[3], const float* scales, std::size_t scaleStride,
                          const float* colors, std::size_t colorStride, std::size_t i, float* out) noexcept {
    const double ox = origin ? origin[0] : 0.0;
    const double oy = origin ? origin[1] : 0.0;
    const double oz = origin ? origin[2] : 0.0;

    if (fmt == InstanceFormat::DualPose16) {
        const PoseD c = frame ? frame->localToRootPose(curr) : curr;
        const PoseD p = frame ? frame->localToRootPose(prev) : prev;
        float* o = out + i * 16;
        o[0] = static_cast<float>(c.p[0] - ox);
        o[1] = static_cast<float>(c.p[1] - oy);
        o[2] = static_cast<float>(c.p[2] - oz);
        o[3] = awake ? 1.0f : 0.0f;
        o[4] = static_cast<float>(p.p[0] - ox);
        o[5] = static_cast<float>(p.p[1] - oy);
        o[6] = static_cast<float>(p.p[2] - oz);
        o[7] = extentSize;
        o[8] = c.q[0]; o[9] = c.q[1]; o[10] = c.q[2]; o[11] = c.q[3];
        o[12] = p.q[0]; o[13] = p.q[1]; o[14] = p.q[2]; o[15] = p.q[3];
        return;
    }

    PoseD p = interpolatePoseD(prev, curr, alpha);
    if (frame) p = frame->localToRootPose(p);
    const float px = static_cast<float>(p.p[0] - ox);
    const float py = static_cast<float>(p.p[1] - oy);
    const float pz = static_cast<float>(p.p[2] - oz);
    if (fmt == InstanceFormat::Pose7) {
        float* o = out + i * 7;
        o[0] = px; o[1] = py; o[2] = pz;
        o[3] = p.q[0]; o[4] = p.q[1]; o[5] = p.q[2]; o[6] = p.q[3];
        return;
    }
    if (fmt == InstanceFormat::Pose8) {
        float* o = out + i * 8;
        o[0] = px; o[1] = py; o[2] = pz; o[3] = awake ? 1.0f : 0.0f;
        o[4] = p.q[0]; o[5] = p.q[1]; o[6] = p.q[2]; o[7] = p.q[3];
        return;
    }
    float sx = 1.0f, sy = 1.0f, sz = 1.0f;
    if (scales) {
        if (scaleStride == 0) { sx = scales[0]; sy = scales[1]; sz = scales[2]; }
        else if (scaleStride == 1) { sx = sy = sz = scales[i]; }
        else { sx = scales[i * scaleStride]; sy = scales[i * scaleStride + 1]; sz = scales[i * scaleStride + 2]; }
    }
    const float qx = p.q[0], qy = p.q[1], qz = p.q[2], qw = p.q[3];
    const float xx = qx * qx, yy = qy * qy, zz = qz * qz;
    const float xy = qx * qy, xz = qx * qz, yz = qy * qz;
    const float wx = qw * qx, wy = qw * qy, wz = qw * qz;
    float* o = out + i * 16;
    o[0] = (1.0f - 2.0f * (yy + zz)) * sx;
    o[1] = 2.0f * (xy - wz) * sy;
    o[2] = 2.0f * (xz + wy) * sz;
    o[3] = px;
    o[4] = 2.0f * (xy + wz) * sx;
    o[5] = (1.0f - 2.0f * (xx + zz)) * sy;
    o[6] = 2.0f * (yz - wx) * sz;
    o[7] = py;
    o[8] = 2.0f * (xz - wy) * sx;
    o[9] = 2.0f * (yz + wx) * sy;
    o[10] = (1.0f - 2.0f * (xx + yy)) * sz;
    o[11] = pz;
    if (colors && colorStride >= 4) {
        o[12] = colors[i * colorStride];
        o[13] = colors[i * colorStride + 1];
        o[14] = colors[i * colorStride + 2];
        o[15] = colors[i * colorStride + 3];
    } else {
        o[12] = 1.0f; o[13] = 1.0f; o[14] = 1.0f; o[15] = 1.0f;
    }
}

RayHitD raycastWorldSnap(const WorldSnapshot& snap, const double origin[3], const double dir[3],
                         double maxDistance, std::uint32_t mask) noexcept {
    RayHitD out;
    if (!world_detail::finite3d(origin) || !world_detail::finite3d(dir) ||
        !std::isfinite(maxDistance) || !(maxDistance > 0.0)) return out;
    const double len = std::hypot(dir[0], std::hypot(dir[1], dir[2]));
    if (!std::isfinite(len) || !(len > 1e-12)) return out;
    const double inv = 1.0 / len;
    const double u[3] = {dir[0] * inv, dir[1] * inv, dir[2] * inv};
    const double invD[3] = {
        std::fabs(u[0]) > 1e-12 ? 1.0 / u[0] : (u[0] >= 0.0 ? 1e30 : -1e30),
        std::fabs(u[1]) > 1e-12 ? 1.0 / u[1] : (u[1] >= 0.0 ? 1e30 : -1e30),
        std::fabs(u[2]) > 1e-12 ? 1.0 / u[2] : (u[2] >= 0.0 ? 1e30 : -1e30),
    };
    out.distance = maxDistance;
    if (snap.staticBvh) raycastBodyBvh(snap.bodies, *snap.staticBvh, origin, u, invD, mask, out);
    raycastBodyBvh(snap.bodies, snap.dynamicBvh, origin, u, invD, mask, out);
    for (const InstanceTableSnap& t : snap.tables) {
        if (t.geom && t.active && (t.layers & mask)) {
            raycastInstanceGeom(*t.geom, *t.active, t.bodySlot, origin, u, out);
        }
    }
    for (const FieldSnap& f : snap.fields) {
        if (f.sampler && (f.desc.body.layers & mask)) raycastFieldSnap(f, origin, u, out);
    }
    for (const auto& sp : snap.structures) {
        if (sp && (sp->layers & mask)) raycastStructureSnap(*sp, origin, u, out);
    }
    if (!out.hit) out.distance = 0.0;
    return out;
}

}  // namespace

namespace snap_detail {

void raycastStructureSnap(const StructureSnap& s, const double o[3], const double d[3], RayHitD& best) {
    if (s.members.empty()) return;
    const float of[3] = {static_cast<float>(o[0]), static_cast<float>(o[1]), static_cast<float>(o[2])};
    const float df[3] = {static_cast<float>(d[0]), static_cast<float>(d[1]), static_cast<float>(d[2])};
    float bestT = static_cast<float>(best.distance) + 1e-3f;
    float nearT = 0.0f;
    if (!rayAabbF(of, df, bestT, s.lo, s.hi, nearT)) return;

    bool hitAny = false;
    std::uint32_t hitCell = 0;
    float hitDist = bestT;
    float hitNormal[3] = {0, 1, 0};

    for (const StructureSnap::Member& m : s.members) {
        float mNear = 0.0f;
        if (!rayAabbF(of, df, hitDist, m.min, m.max, mNear)) continue;
        const float rel[3] = {of[0] - m.c[0], of[1] - m.c[1], of[2] - m.c[2]};
        float lo[3], ld[3];
        quatInvRotateVecF(m.q, rel, lo);
        quatInvRotateVecF(m.q, df, ld);
        for (std::uint32_t i = 0; i < m.boxN; ++i) {
            const StructureSnap::CellBox& cb = s.boxes[m.box0 + i];
            float tc = 0.0f;
            int axis = -1;
            if (!rayLocalBoxF(lo, ld, cb.c, cb.h, hitDist, tc, axis)) continue;
            hitAny = true;
            hitDist = tc;
            hitCell = cb.cell;
            if (axis >= 0) {
                float ln[3] = {axis == 0 ? 1.0f : 0.0f, axis == 1 ? 1.0f : 0.0f, axis == 2 ? 1.0f : 0.0f};
                quatRotateVecF(m.q, ln, hitNormal);
                if (hitNormal[0] * df[0] + hitNormal[1] * df[1] + hitNormal[2] * df[2] > 0.0f) {
                    hitNormal[0] = -hitNormal[0]; hitNormal[1] = -hitNormal[1]; hitNormal[2] = -hitNormal[2];
                }
            } else {
                hitNormal[0] = -df[0]; hitNormal[1] = -df[1]; hitNormal[2] = -df[2];
            }
        }
    }
    if (!hitAny || (best.hit && static_cast<double>(hitDist) >= best.distance)) return;
    best.hit = true;
    best.body = kWorld;
    best.instance = -1;
    best.structure = static_cast<std::int32_t>(s.structureIndex);
    best.cell = static_cast<std::int32_t>(hitCell);
    best.distance = static_cast<double>(hitDist);
    best.point[0] = o[0] + d[0] * best.distance;
    best.point[1] = o[1] + d[1] * best.distance;
    best.point[2] = o[2] + d[2] * best.distance;
    best.normal[0] = hitNormal[0]; best.normal[1] = hitNormal[1]; best.normal[2] = hitNormal[2];
}

}  // namespace snap_detail

void World::Impl::publishSnapshotNow() const {
    const auto t0 = std::chrono::steady_clock::now();
    auto snap = std::make_shared<WorldSnapshot>();
    snap->counts.bodies = bodyCount;
    snap->counts.joints = jointCount;
    snap->counts.awake = b3World_GetAwakeBodyCount(world);
    snap->counts.workers = workerCount;
    snap->counts.stepMs = stepMs;
    snap->counts.beforeMs = beforeMs;
    snap->counts.solveMs = solveMs;
    snap->counts.afterMs = afterMs;
    snap->stepCount = steps;
    snap->simTime = simTime;
    snap->lastDt = lastDt;

    snap->bodies.resize(bodies.size());
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        const BodyRec& r = bodies[i];
        BodySnap& bs = snap->bodies[i];
        bs.alive = r.alive;
        if (!r.alive) continue;
        bs.fixed = r.fixed;
        bs.layers = r.layers;
        bs.structure = r.structure == kWorld ? -1 : static_cast<std::int32_t>(r.structure);
        bs.extentSize = r.extentSize;
        bs.geomKind = r.snapGeom;
        bs.half[0] = r.localHalf[0]; bs.half[1] = r.localHalf[1]; bs.half[2] = r.localHalf[2];
        bs.radius = r.localRadius;
        bs.halfHeight = r.localHalfHeight;
        bs.prev = r.prevPose;
        bs.curr = r.currPose;
        bs.linVel[0] = r.linVel[0]; bs.linVel[1] = r.linVel[1]; bs.linVel[2] = r.linVel[2];
        bs.angVel[0] = r.angVel[0]; bs.angVel[1] = r.angVel[1]; bs.angVel[2] = r.angVel[2];
        bs.hasShape = b3Body_IsValid(r.id);
        if (bs.hasShape) {
            bs.awake = !r.fixed && b3Body_IsAwake(r.id);
            const b3AABB& aabb = boundsOf(r);
            bs.aabbMin[0] = aabb.lowerBound.x; bs.aabbMin[1] = aabb.lowerBound.y; bs.aabbMin[2] = aabb.lowerBound.z;
            bs.aabbMax[0] = aabb.upperBound.x; bs.aabbMax[1] = aabb.upperBound.y; bs.aabbMax[2] = aabb.upperBound.z;
        }
    }

    if (staticSnapDirty || !cachedStaticBvh) {
        auto sb = std::make_shared<SnapBodyBvh>();
        buildBodyBvh(snap->bodies, true, *sb);
        cachedStaticBvh = std::move(sb);
        staticSnapDirty = false;
    }
    snap->staticBvh = cachedStaticBvh;
    buildBodyBvh(snap->bodies, false, snap->dynamicBvh);

    snap->fields.reserve(fields.size());
    for (const auto& fp : fields) {
        if (fp && fp->sampler) snap->fields.push_back(FieldSnap{fp->bodySlot, fp->desc, fp->sampler});
    }
    snap->tables.reserve(instanceTables.size());
    for (const auto& tp : instanceTables) {
        if (tp) snap->tables.push_back(makeTableSnap(*tp));
    }
    snap->structures.reserve(structures.size());
    for (const auto& sp : structures) {
        if (sp) snap->structures.push_back(sp->snapshot());
    }

    snapshotDirty = false;
    publishMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    snap->counts.publishMs = publishMs;
    std::lock_guard<std::mutex> lock(snapshotMutex);
    publishedSnapshot = std::move(snap);
}

std::shared_ptr<const WorldSnapshot> World::Impl::loadSnapshot() const noexcept {
    // Only refresh lazily on the owner thread when the background stepper is
    // idle; other threads read the last published snapshot without racing
    // main-thread mutations or stepAsync.
    if (std::this_thread::get_id() == ownerThread && !inFlight.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> pubLock(publishMutex);
        if (!inFlight.load(std::memory_order_acquire) && snapshotDirty) {
            publishSnapshotNow();
        }
    }
    std::lock_guard<std::mutex> lock(snapshotMutex);
    return publishedSnapshot;
}

Counts World::snapshotCounts() const noexcept {
    const auto s = impl_->loadSnapshot();
    return s ? s->counts : Counts{};
}

std::uint64_t World::snapshotStepCount() const noexcept {
    const auto s = impl_->loadSnapshot();
    return s ? s->stepCount : 0;
}

double World::snapshotSimTime() const noexcept {
    const auto s = impl_->loadSnapshot();
    return s ? s->simTime : 0.0;
}

float World::snapshotLastDt() const noexcept {
    const auto s = impl_->loadSnapshot();
    return s ? s->lastDt : (1.0f / 60.0f);
}

PoseD World::poseDSnapshot(std::uint32_t body, float alpha) const noexcept {
    const auto s = impl_->loadSnapshot();
    if (!s || body >= s->bodies.size() || !s->bodies[body].alive) return {};
    const BodySnap& bs = s->bodies[body];
    return interpolatePoseD(bs.prev, bs.curr, alpha);
}

Pose World::poseSnapshot(std::uint32_t body, float alpha) const noexcept {
    const PoseD pd = poseDSnapshot(body, alpha);
    Pose out;
    out.p[0] = static_cast<float>(pd.p[0]);
    out.p[1] = static_cast<float>(pd.p[1]);
    out.p[2] = static_cast<float>(pd.p[2]);
    for (int k = 0; k < 4; ++k) out.q[k] = pd.q[k];
    return out;
}

RayHitD World::raycastDSnapshot(const double origin[3], const double dir[3], double maxDistance,
                                std::uint32_t mask) const noexcept {
    const auto s = impl_->loadSnapshot();
    if (!s) return {};
    return raycastWorldSnap(*s, origin, dir, maxDistance, mask);
}

RayHit World::raycastSnapshot(const float origin[3], const float dir[3], float maxDistance,
                              std::uint32_t mask) const noexcept {
    const double o[3] = {origin[0], origin[1], origin[2]};
    const double d[3] = {dir[0], dir[1], dir[2]};
    const RayHitD h = raycastDSnapshot(o, d, static_cast<double>(maxDistance), mask);
    RayHit out;
    out.hit = h.hit;
    out.body = h.body;
    out.instance = h.instance;
    out.structure = h.structure;
    out.cell = h.cell;
    out.point[0] = static_cast<float>(h.point[0]);
    out.point[1] = static_cast<float>(h.point[1]);
    out.point[2] = static_cast<float>(h.point[2]);
    out.normal[0] = h.normal[0]; out.normal[1] = h.normal[1]; out.normal[2] = h.normal[2];
    out.distance = static_cast<float>(h.distance);
    return out;
}

std::size_t World::raycastBatchDSnapshot(const double* origins, const double* dirs,
                                         const double* maxDistances, std::size_t maxDistStride,
                                         std::size_t count, std::uint32_t mask, double* outHits) const noexcept {
    if (!origins || !dirs || !maxDistances || !outHits || count == 0) return 0;
    const auto s = impl_->loadSnapshot();
    std::size_t hitCount = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const double maxD = maxDistances[maxDistStride ? i * maxDistStride : 0];
        const RayHitD h = s ? raycastWorldSnap(*s, origins + i * 3, dirs + i * 3, maxD, mask) : RayHitD{};
        double* row = outHits + i * 9;
        if (h.hit) {
            row[0] = h.distance;
            row[1] = h.point[0]; row[2] = h.point[1]; row[3] = h.point[2];
            row[4] = static_cast<double>(h.normal[0]);
            row[5] = static_cast<double>(h.normal[1]);
            row[6] = static_cast<double>(h.normal[2]);
            row[7] = h.body == kWorld ? -1.0 : static_cast<double>(h.body);
            row[8] = static_cast<double>(h.instance);
            ++hitCount;
        } else {
            row[0] = -1.0;
            row[1] = row[2] = row[3] = 0.0;
            row[4] = row[5] = row[6] = 0.0;
            row[7] = -1.0;
            row[8] = -1.0;
        }
    }
    return hitCount;
}

std::size_t World::writeInstancesInterpolated(const std::uint32_t* bodies, std::size_t count, InstanceFormat fmt,
                                              const ReferenceFrame* frame, const double origin[3],
                                              float alpha, bool useSnapshot,
                                              const float* scales, std::size_t scaleStride,
                                              const float* colors, std::size_t colorStride, float* out) const {
    if (!bodies || !out || count == 0) return 0;
    if (useSnapshot) {
        const auto s = impl_->loadSnapshot();
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint32_t b = bodies[i];
            PoseD prev{}, curr{};
            bool awake = false;
            float ext = 1.0f;
            if (s && b < s->bodies.size() && s->bodies[b].alive) {
                const BodySnap& bs = s->bodies[b];
                prev = bs.prev;
                curr = bs.curr;
                awake = bs.awake;
                ext = bs.extentSize;
            }
            writeRowFromDualPose(prev, curr, awake, ext, alpha, fmt, frame, origin,
                                 scales, scaleStride, colors, colorStride, i, out);
        }
        return count;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t b = bodies[i];
        PoseD prev{}, curr{};
        bool awake = false;
        float ext = 1.0f;
        if (hasBody(b)) {
            const BodyRec& r = impl_->bodies[b];
            prev = r.prevPose;
            curr = b3Body_IsValid(r.id) ? poseD(b) : r.currPose;
            awake = !r.fixed && b3Body_IsValid(r.id) && b3Body_IsAwake(r.id);
            ext = r.extentSize;
        }
        writeRowFromDualPose(prev, curr, awake, ext, alpha, fmt, frame, origin,
                             scales, scaleStride, colors, colorStride, i, out);
    }
    return count;
}

}  // namespace bro::dynamics
