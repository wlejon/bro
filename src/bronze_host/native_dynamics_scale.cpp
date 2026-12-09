// 360 fps non-blocking snapshot queries and Tier-2/Tier-3 city-scale bridges for `bro.dynamics`.
// Snapshot methods ALWAYS use worldInFlightOf() (never worldOf()) so they never stall on stepAsync.

#include "bronze_host/native_dynamics_internal.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <brokernel/api.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

namespace {

using bro::dynamics::DebrisHarvestDesc;
using bro::dynamics::DemotedBody;
using bro::dynamics::InstanceOverlap;
using bro::dynamics::World;

std::vector<double> readDoubleListScale(ev::Value v, const char* what) {
    std::vector<double> out;
    if (ev::isTypedArray(v)) {
        const auto info = ev::typedArrayInfo(v);
        if (!info.data && info.elementCount > 0) {
            ev::throwTypeError(std::string("bro.dynamics: ") + what + ": invalid TypedArray");
        }
        out.resize(info.elementCount);
        if (info.elementKind == ev::elements::Float64) {
            std::memcpy(out.data(), info.data, info.elementCount * sizeof(double));
        } else if (info.elementKind == ev::elements::Float32) {
            const auto* src = reinterpret_cast<const float*>(info.data);
            for (std::size_t i = 0; i < info.elementCount; ++i) out[i] = static_cast<double>(src[i]);
        } else {
            ev::throwTypeError(std::string("bro.dynamics: ") + what + ": expected Float64Array or Float32Array");
        }
        return out;
    }
    if (ev::isObject(v)) {
        ev::Persistent vp(v);
        const std::size_t len = static_cast<std::size_t>(std::max(0.0, ev::toDouble(ev::getProperty(vp.get(), "length"))));
        out.resize(len);
        for (std::size_t i = 0; i < len; ++i) out[i] = ev::toDouble(ev::getElement(vp.get(), static_cast<uint32_t>(i)));
        return out;
    }
    ev::throwTypeError(std::string("bro.dynamics: ") + what + ": expected TypedArray or Array");
    return out;
}

ev::Value vec3dArr(const double v[3]) {
    ev::ArrayBuilder a;
    a.push(v[0]); a.push(v[1]); a.push(v[2]);
    return a.build();
}

ev::Value vec3fArr(const float v[3]) {
    ev::ArrayBuilder a;
    a.push(static_cast<double>(v[0]));
    a.push(static_cast<double>(v[1]));
    a.push(static_cast<double>(v[2]));
    return a.build();
}

void packDemotedRows(const std::vector<DemotedBody>& items, std::size_t count, float* dst) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
        const DemotedBody& d = items[i];
        float* r = dst + i * 16;
        r[0] = static_cast<float>(d.body);
        r[1] = d.pose.p[0]; r[2] = d.pose.p[1]; r[3] = d.pose.p[2];
        r[4] = d.pose.q[0]; r[5] = d.pose.q[1]; r[6] = d.pose.q[2]; r[7] = d.pose.q[3];
        r[8] = d.linVel[0]; r[9] = d.linVel[1]; r[10] = d.linVel[2];
        r[11] = d.angVel[0]; r[12] = d.angVel[1]; r[13] = d.angVel[2];
        r[14] = d.extentSize;
        r[15] = d.mass;
    }
}

}  // namespace

ev::Value HostDynamicsWorld::snapshotStatsGet() {
    World* w = worldInFlightOf(worldId);
    bro::dynamics::Counts c{};
    std::uint64_t stepCount = 0;
    double simTime = 0.0;
    float lastDt = 1.0f / 60.0f;
    bool stepping = false;
    if (w) {
        c = w->snapshotCounts();
        stepCount = w->snapshotStepCount();
        simTime = w->snapshotSimTime();
        lastDt = w->snapshotLastDt();
        stepping = w->stepping();
    }
    ev::ObjectBuilder o;
    o.set("stepCount", static_cast<double>(stepCount));
    o.set("simTime", simTime);
    o.set("lastDt", static_cast<double>(lastDt));
    o.set("stepping", stepping);
    o.set("bodies", static_cast<double>(c.bodies));
    o.set("joints", static_cast<double>(c.joints));
    o.set("awake", static_cast<double>(c.awake));
    o.set("workers", static_cast<double>(c.workers));
    o.set("stepMs", c.stepMs);
    o.set("beforeMs", c.beforeMs);
    o.set("solveMs", c.solveMs);
    o.set("afterMs", c.afterMs);
    o.set("publishMs", c.publishMs);
    return o.build();
}

ev::Value HostDynamicsWorld::poseSnapshot(int32_t body, std::optional<double> alphaVal,
                                          std::optional<ev::Value> outVal) {
    World* w = worldInFlightOf(worldId);
    const float alpha = (alphaVal.has_value() && std::isfinite(*alphaVal))
                            ? static_cast<float>(*alphaVal)
                            : 1.0f;
    const bro::dynamics::PoseD p = w ? w->poseDSnapshot(rawId(body), alpha) : bro::dynamics::PoseD{};
    if (outVal.has_value() && !ev::isUndefined(*outVal) && !ev::isNull(*outVal)) {
        ev::Persistent outP(*outVal);
        if (!ev::isTypedArray(outP.get())) {
            ev::throwTypeError("bro.dynamics: poseSnapshot: out must be Float32Array or Float64Array");
        }
        const auto oi = ev::typedArrayInfo(outP.get());
        if (!oi.data || oi.elementCount < 7) {
            ev::throwRangeError("bro.dynamics: poseSnapshot: out must have length >= 7");
        }
        if (oi.elementKind == ev::elements::Float64) {
            auto* dst = reinterpret_cast<double*>(oi.data);
            dst[0] = p.p[0]; dst[1] = p.p[1]; dst[2] = p.p[2];
            dst[3] = p.q[0]; dst[4] = p.q[1]; dst[5] = p.q[2]; dst[6] = p.q[3];
            return outP.get();
        }
        if (oi.elementKind == ev::elements::Float32) {
            auto* dst = reinterpret_cast<float*>(oi.data);
            dst[0] = static_cast<float>(p.p[0]);
            dst[1] = static_cast<float>(p.p[1]);
            dst[2] = static_cast<float>(p.p[2]);
            dst[3] = p.q[0]; dst[4] = p.q[1]; dst[5] = p.q[2]; dst[6] = p.q[3];
            return outP.get();
        }
        ev::throwTypeError("bro.dynamics: poseSnapshot: out must be Float32Array or Float64Array");
    }
    ev::Value arr = ev::createTypedArray(ev::elements::Float32, 7);
    const auto oi = ev::typedArrayInfo(arr);
    if (oi.data) {
        auto* dst = reinterpret_cast<float*>(oi.data);
        dst[0] = static_cast<float>(p.p[0]);
        dst[1] = static_cast<float>(p.p[1]);
        dst[2] = static_cast<float>(p.p[2]);
        dst[3] = p.q[0]; dst[4] = p.q[1]; dst[5] = p.q[2]; dst[6] = p.q[3];
    }
    return arr;
}

ev::Value HostDynamicsWorld::raycastSnapshot(ev::Value originVal, ev::Value dirVal,
                                             std::optional<double> maxDistance,
                                             std::optional<int32_t> maskVal) {
    World* w = worldInFlightOf(worldId);
    if (!w) return ev::null();
    double o[3] = {0, 0, 0}, d[3] = {0, 0, 0};
    if (!readVec3d(originVal, o) || !readVec3d(dirVal, d)) return ev::null();
    const double maxD = (maxDistance.has_value() && std::isfinite(*maxDistance)) ? *maxDistance : 1000.0;
    const std::uint32_t mask = static_cast<std::uint32_t>(maskVal.value_or(-1));
    const bro::dynamics::RayHitD h = w->raycastDSnapshot(o, d, maxD, mask);
    if (!h.hit) return ev::null();
    ev::ObjectBuilder obj;
    obj.set("body", static_cast<double>(namedId(h.body)));
    obj.set("instance", static_cast<double>(h.instance));
    obj.set("structure", static_cast<double>(h.structure));
    obj.set("cell", static_cast<double>(h.cell));
    obj.set("point", vec3dArr(h.point));
    obj.set("normal", vec3fArr(h.normal));
    obj.set("distance", h.distance);
    return obj.build();
}

ev::Value HostDynamicsWorld::raycastBatchSnapshot(ev::Value originsVal, ev::Value dirsVal,
                                                  ev::Value maxDistVal,
                                                  std::optional<ev::Value> outVal,
                                                  std::optional<int32_t> maskVal) {
    World* w = worldInFlightOf(worldId);
    if (!w) return ev::Value::fromDouble(0.0);
    ev::Persistent op(originsVal), dp(dirsVal), mp(maxDistVal);

    std::vector<double> originsTmp, dirsTmp;
    const double* originsPtr = nullptr;
    const double* dirsPtr = nullptr;
    std::size_t count = 0;

    if (ev::isTypedArray(op.get())) {
        const auto info = ev::typedArrayInfo(op.get());
        if (info.elementKind == ev::elements::Float64 && info.data) {
            originsPtr = reinterpret_cast<const double*>(info.data);
            count = info.elementCount / 3;
        }
    }
    if (!originsPtr) {
        originsTmp = readDoubleListScale(op.get(), "raycastBatchSnapshot.origins");
        originsPtr = originsTmp.data();
        count = originsTmp.size() / 3;
    }

    std::size_t dirCount = 0;
    if (ev::isTypedArray(dp.get())) {
        const auto info = ev::typedArrayInfo(dp.get());
        if (info.elementKind == ev::elements::Float64 && info.data) {
            dirsPtr = reinterpret_cast<const double*>(info.data);
            dirCount = info.elementCount / 3;
        }
    }
    if (!dirsPtr) {
        dirsTmp = readDoubleListScale(dp.get(), "raycastBatchSnapshot.directions");
        dirsPtr = dirsTmp.data();
        dirCount = dirsTmp.size() / 3;
    }
    count = std::min(count, dirCount);

    double singleMaxDist = 1000.0;
    std::vector<double> maxDistsTmp;
    const double* maxDistPtr = &singleMaxDist;
    std::size_t maxDistStride = 0;
    if (ev::isNumber(mp.get())) {
        singleMaxDist = ev::toDouble(mp.get());
    } else if (ev::isTypedArray(mp.get())) {
        const auto info = ev::typedArrayInfo(mp.get());
        if (info.elementKind == ev::elements::Float64 && info.data) {
            maxDistPtr = reinterpret_cast<const double*>(info.data);
            count = std::min<std::size_t>(count, info.elementCount);
            maxDistStride = 1;
        } else {
            maxDistsTmp = readDoubleListScale(mp.get(), "raycastBatchSnapshot.maxDistance");
            count = std::min(count, maxDistsTmp.size());
            maxDistPtr = maxDistsTmp.data();
            maxDistStride = 1;
        }
    } else if (!ev::isUndefined(mp.get()) && !ev::isNull(mp.get())) {
        maxDistsTmp = readDoubleListScale(mp.get(), "raycastBatchSnapshot.maxDistance");
        count = std::min(count, maxDistsTmp.size());
        maxDistPtr = maxDistsTmp.data();
        maxDistStride = 1;
    }

    const std::uint32_t mask = static_cast<std::uint32_t>(maskVal.value_or(-1));
    const bool hasOut = outVal.has_value() && !ev::isUndefined(*outVal) && !ev::isNull(*outVal);

    if (!hasOut) {
        ev::Value arr = ev::createTypedArray(ev::elements::Float64, static_cast<uint32_t>(count * 9));
        const auto oi = ev::typedArrayInfo(arr);
        if (count > 0 && oi.data) {
            w->raycastBatchDSnapshot(originsPtr, dirsPtr, maxDistPtr, maxDistStride, count, mask,
                                     reinterpret_cast<double*>(oi.data));
        }
        return arr;
    }

    ev::Persistent outP(*outVal);
    if (!ev::isTypedArray(outP.get())) {
        ev::throwTypeError("bro.dynamics: raycastBatchSnapshot: out must be Float64Array or Float32Array");
    }
    const auto oi = ev::typedArrayInfo(outP.get());
    if (!oi.data && count > 0) {
        ev::throwTypeError("bro.dynamics: raycastBatchSnapshot: invalid out TypedArray");
    }
    count = std::min<std::size_t>(count, oi.elementCount / 9);
    if (count == 0) return ev::Value::fromDouble(0.0);

    if (oi.elementKind == ev::elements::Float64) {
        const std::size_t hits = w->raycastBatchDSnapshot(originsPtr, dirsPtr, maxDistPtr, maxDistStride,
                                                          count, mask, reinterpret_cast<double*>(oi.data));
        return ev::Value::fromDouble(static_cast<double>(hits));
    }
    if (oi.elementKind == ev::elements::Float32) {
        std::vector<double> tmp(count * 9);
        const std::size_t hits = w->raycastBatchDSnapshot(originsPtr, dirsPtr, maxDistPtr, maxDistStride,
                                                          count, mask, tmp.data());
        auto* dst = reinterpret_cast<float*>(oi.data);
        for (std::size_t i = 0; i < count * 9; ++i) dst[i] = static_cast<float>(tmp[i]);
        return ev::Value::fromDouble(static_cast<double>(hits));
    }
    ev::throwTypeError("bro.dynamics: raycastBatchSnapshot: out must be Float64Array or Float32Array");
    return ev::Value::fromDouble(0.0);
}

ev::Value HostDynamicsWorld::queryInstanceTable(int32_t body, ev::Value boundsOrCenter,
                                                std::optional<ev::Value> radiusOrOut,
                                                std::optional<ev::Value> outVal) {
    World* w = worldOf(worldId);
    if (!w) return ev::createTypedArray(ev::elements::Int32, 0);
    ev::Persistent bp(boundsOrCenter);

    std::vector<std::uint32_t> hits;
    ev::Value targetOut = ev::undefined();
    const bool hasThird = radiusOrOut.has_value() && !ev::isUndefined(*radiusOrOut) && !ev::isNull(*radiusOrOut);
    const bool hasFourth = outVal.has_value() && !ev::isUndefined(*outVal) && !ev::isNull(*outVal);

    if (hasThird && ev::isNumber(*radiusOrOut)) {
        double center[3] = {0, 0, 0};
        if (!readVec3d(bp.get(), center)) {
            ev::throwTypeError("bro.dynamics: queryInstanceTable: center must be [x, y, z]");
        }
        const double radius = ev::toDouble(*radiusOrOut);
        w->queryInstanceTableSphere(rawId(body), center, radius, hits);
        if (hasFourth) targetOut = *outVal;
    } else {
        double mn[3] = {0, 0, 0}, mx[3] = {0, 0, 0};
        bool ok = false;
        if (ev::isObject(bp.get())) {
            if (readVec3d(ev::getProperty(bp.get(), "min"), mn) &&
                readVec3d(ev::getProperty(bp.get(), "max"), mx)) {
                ok = true;
            } else {
                const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(bp.get(), "length"))));
                if (len >= 6) {
                    for (int k = 0; k < 3; ++k) {
                        mn[k] = ev::toDouble(ev::getElement(bp.get(), static_cast<uint32_t>(k)));
                        mx[k] = ev::toDouble(ev::getElement(bp.get(), static_cast<uint32_t>(k + 3)));
                    }
                    ok = true;
                }
            }
        }
        if (!ok) {
            ev::throwTypeError("bro.dynamics: queryInstanceTable: expected {min, max}, [minX..maxZ], or (center, radius)");
        }
        w->queryInstanceTableAabb(rawId(body), mn, mx, hits);
        if (hasThird) targetOut = *radiusOrOut;
        else if (hasFourth) targetOut = *outVal;
    }

    if (!ev::isUndefined(targetOut)) {
        ev::Persistent tp(targetOut);
        if (!ev::isTypedArray(tp.get())) {
            ev::throwTypeError("bro.dynamics: queryInstanceTable: out must be Int32Array");
        }
        const auto oi = ev::typedArrayInfo(tp.get());
        if (oi.elementKind != ev::elements::Int32 || (!oi.data && oi.elementCount > 0)) {
            ev::throwTypeError("bro.dynamics: queryInstanceTable: out must be Int32Array");
        }
        const std::size_t n = std::min<std::size_t>(hits.size(), oi.elementCount);
        auto* dst = reinterpret_cast<int32_t*>(oi.data);
        for (std::size_t i = 0; i < n; ++i) dst[i] = static_cast<int32_t>(hits[i]);
        return ev::Value::fromDouble(static_cast<double>(n));
    }

    std::vector<int32_t> i32(hits.size());
    for (std::size_t i = 0; i < hits.size(); ++i) i32[i] = static_cast<int32_t>(hits[i]);
    return makeI32Array(i32);
}

ev::Value HostDynamicsWorld::awakeInstanceOverlaps(int32_t body, std::optional<ev::Value> optionsVal) {
    World* w = worldOf(worldId);
    if (!w) return ev::createTypedArray(ev::elements::Float32, 0);

    float margin = 0.5f;
    float minEnergy = 0.0f;
    std::uint32_t mask = 0xFFFFFFFFu;
    bool deactivate = false;
    ev::Persistent outP;
    bool hasOut = false;

    if (optionsVal && !ev::isUndefined(*optionsVal) && !ev::isNull(*optionsVal) && ev::isObject(*optionsVal)) {
        ev::Persistent op(*optionsVal);
        margin = static_cast<float>(readNumProp(op.get(), "margin", 0.5));
        minEnergy = static_cast<float>(readNumProp(op.get(), "minEnergy", 0.0));
        mask = parseMask(op.get());
        deactivate = ev::toBool(ev::getProperty(op.get(), "deactivate"));
        ev::Value ov = ev::getProperty(op.get(), "out");
        if (!ev::isUndefined(ov) && !ev::isNull(ov)) {
            outP = ev::Persistent(ov);
            hasOut = true;
        }
    }

    std::vector<InstanceOverlap> overlaps;
    w->awakeInstanceOverlaps(rawId(body), margin, minEnergy, mask, deactivate, overlaps);

    if (hasOut) {
        if (!ev::isTypedArray(outP.get())) {
            ev::throwTypeError("bro.dynamics: awakeInstanceOverlaps: out must be Float32Array");
        }
        const auto oi = ev::typedArrayInfo(outP.get());
        if (oi.elementKind != ev::elements::Float32 || (!oi.data && oi.elementCount > 0)) {
            ev::throwTypeError("bro.dynamics: awakeInstanceOverlaps: out must be Float32Array");
        }
        const std::size_t n = std::min<std::size_t>(overlaps.size(), oi.elementCount / 8);
        auto* dst = reinterpret_cast<float*>(oi.data);
        for (std::size_t i = 0; i < n; ++i) {
            const InstanceOverlap& ov = overlaps[i];
            float* r = dst + i * 8;
            r[0] = static_cast<float>(ov.instance);
            r[1] = static_cast<float>(ov.strikerBody);
            r[2] = ov.point[0]; r[3] = ov.point[1]; r[4] = ov.point[2];
            r[5] = ov.velocity[0]; r[6] = ov.velocity[1]; r[7] = ov.velocity[2];
        }
        return ev::Value::fromDouble(static_cast<double>(n));
    }

    std::vector<float> rows(overlaps.size() * 8);
    for (std::size_t i = 0; i < overlaps.size(); ++i) {
        const InstanceOverlap& ov = overlaps[i];
        float* r = rows.data() + i * 8;
        r[0] = static_cast<float>(ov.instance);
        r[1] = static_cast<float>(ov.strikerBody);
        r[2] = ov.point[0]; r[3] = ov.point[1]; r[4] = ov.point[2];
        r[5] = ov.velocity[0]; r[6] = ov.velocity[1]; r[7] = ov.velocity[2];
    }
    return makeF32Array(rows);
}

ev::Value HostDynamicsWorld::harvestDebris(ev::Value bodiesVal, std::optional<ev::Value> optionsVal) {
    World* w = worldOf(worldId);
    if (!w) return ev::createTypedArray(ev::elements::Float32, 0);

    std::vector<std::uint32_t> candBodies;
    bool useList = false;
    if (!ev::isNull(bodiesVal) && !ev::isUndefined(bodiesVal)) {
        const std::vector<int32_t> raw = readI32List(bodiesVal, "harvestDebris");
        candBodies.resize(raw.size());
        for (std::size_t i = 0; i < raw.size(); ++i) candBodies[i] = rawId(raw[i]);
        useList = true;
    }

    DebrisHarvestDesc desc;
    ev::Persistent outP;
    bool hasOut = false;
    std::size_t byteOffset = 0;

    if (optionsVal && !ev::isUndefined(*optionsVal) && !ev::isNull(*optionsVal) && ev::isObject(*optionsVal)) {
        ev::Persistent op(*optionsVal);
        desc.maxActive = static_cast<std::size_t>(std::max(0, readIntProp(op.get(), "maxActive", 0)));
        desc.sleepSpeed = static_cast<float>(std::max(0.0, readNumProp(op.get(), "sleepSpeed", 0.15)));
        desc.maxMass = static_cast<float>(std::max(0.0, readNumProp(op.get(), "maxMass", 1.0e30)));
        ev::Value layV = ev::getProperty(op.get(), "layers");
        if (!ev::isUndefined(layV)) desc.layersMask = static_cast<std::uint32_t>(static_cast<int64_t>(ev::toDouble(layV)));
        desc.hasEye = readVec3(ev::getProperty(op.get(), "eye"), desc.eye);
        desc.keepRadius = static_cast<float>(std::max(0.0, readNumProp(op.get(), "keepRadius", 0.0)));
        byteOffset = static_cast<std::size_t>(std::max(0.0, readNumProp(op.get(), "byteOffset", 0.0)));
        ev::Value ov = ev::getProperty(op.get(), "out");
        if (!ev::isUndefined(ov) && !ev::isNull(ov)) {
            outP = ev::Persistent(ov);
            hasOut = true;
        }
    }

    std::vector<DemotedBody> demoted;
    w->harvestDebris(useList ? candBodies.data() : nullptr, useList ? candBodies.size() : 0, desc, demoted);

    if (hasOut) {
        if (auto gbuf = brokernel::api::bufferOf(outP.get())) {
            const std::size_t availBytes = byteOffset < gbuf->bytes() ? (gbuf->bytes() - byteOffset) : 0;
            const std::size_t maxCount = availBytes / (16 * sizeof(float));
            const std::size_t n = std::min(demoted.size(), maxCount);
            if (n > 0) {
                std::vector<float> tmp(n * 16);
                packDemotedRows(demoted, n, tmp.data());
                std::string err;
                if (!gbuf->write(byteOffset, tmp.data(), tmp.size() * sizeof(float), &err)) {
                    ev::throwError("bro.dynamics: harvestDebris: " + err);
                }
            }
            return ev::Value::fromDouble(static_cast<double>(n));
        }
        if (ev::isTypedArray(outP.get())) {
            const auto oi = ev::typedArrayInfo(outP.get());
            if (oi.elementKind != ev::elements::Float32 || (!oi.data && oi.elementCount > 0)) {
                ev::throwTypeError("bro.dynamics: harvestDebris: out must be Float32Array or KernelBuffer");
            }
            const std::size_t n = std::min<std::size_t>(demoted.size(), oi.elementCount / 16);
            if (n > 0) packDemotedRows(demoted, n, reinterpret_cast<float*>(oi.data));
            return ev::Value::fromDouble(static_cast<double>(n));
        }
        ev::throwTypeError("bro.dynamics: harvestDebris: out must be Float32Array or KernelBuffer");
    }

    std::vector<float> rows(demoted.size() * 16);
    if (!demoted.empty()) packDemotedRows(demoted, demoted.size(), rows.data());
    return makeF32Array(rows);
}

}  // namespace bro::bronze_host::dynamics_detail
