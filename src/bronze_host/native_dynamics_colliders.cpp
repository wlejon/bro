// Two-way GPU continuum coupling JS bindings for bro.dynamics.World:
//   - syncColliders(bodiesOrNull, target, options?)
//   - applyImpulsesBatch(source, options?)
//   - updateHeightField(body, options)
#include "bronze_host/native_dynamics_internal.h"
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

int32_t HostDynamicsWorld::syncColliders(ev::Value bodiesVal, ev::Value targetVal,
                                         std::optional<ev::Value> optionsVal) {
    ev::Persistent bp(bodiesVal), tp(targetVal);
    bro::dynamics::World* w = worldOf(worldId);
    if (!w) return 0;

    std::uint32_t layersMask = ~0u;
    bool includeStatic = false;
    std::shared_ptr<bro::dynamics::ReferenceFrame> frame;
    double origin[3] = {0.0, 0.0, 0.0};
    bool hasOrigin = false;
    std::size_t byteOffset = 0;

    if (optionsVal && !ev::isUndefined(*optionsVal) && !ev::isNull(*optionsVal) && ev::isObject(*optionsVal)) {
        ev::Persistent op(*optionsVal);
        ev::Value lmV = ev::getProperty(op.get(), "layers");
        if (ev::isNumber(lmV)) {
            layersMask = static_cast<std::uint32_t>(static_cast<std::int64_t>(ev::toDouble(lmV)));
        }
        includeStatic = ev::toBool(ev::getProperty(op.get(), "includeStatic"));
        hasOrigin = readVec3d(ev::getProperty(op.get(), "origin"), origin);
        frame = frameOfValue(ev::getProperty(op.get(), "frame"));
        byteOffset = static_cast<std::size_t>(std::max(0.0, readNumProp(op.get(), "byteOffset", 0.0)));
    }

    std::vector<std::uint32_t> bodySlots;
    const std::uint32_t* bodiesPtr = nullptr;
    std::size_t bodyCount = 0;
    if (!ev::isNull(bp.get()) && !ev::isUndefined(bp.get())) {
        const std::vector<int32_t> raw = readI32List(bp.get(), "syncColliders");
        bodySlots.resize(raw.size());
        for (std::size_t i = 0; i < raw.size(); ++i) bodySlots[i] = rawId(raw[i]);
        bodiesPtr = bodySlots.data();
        bodyCount = bodySlots.size();
        if (bodyCount == 0) return 0;
    }

    if (auto gbuf = brokernel::api::bufferOf(tp.get())) {
        if (byteOffset >= gbuf->bytes()) return 0;
        const std::size_t availBytes = gbuf->bytes() - byteOffset;
        const std::size_t maxRows = availBytes / (16 * sizeof(float));
        if (maxRows == 0) return 0;
        const std::size_t allocRows = bodiesPtr ? std::min(bodyCount, maxRows) : maxRows;
        std::vector<float> staging(allocRows * 16);
        const std::size_t n = w->writeColliders(bodiesPtr, bodyCount, layersMask, includeStatic,
                                                frame.get(), hasOrigin ? origin : nullptr,
                                                staging.data(), allocRows);
        if (n > 0) {
            std::string err;
            if (!gbuf->write(byteOffset, staging.data(), n * 16 * sizeof(float), &err)) {
                ev::throwError("bro.dynamics: syncColliders: " + err);
            }
        }
        return static_cast<int32_t>(n);
    }

    if (ev::isTypedArray(tp.get())) {
        const auto info = ev::typedArrayInfo(tp.get());
        if (!info.data || info.elementKind != ev::elements::Float32) {
            ev::throwTypeError("bro.dynamics: syncColliders: TypedArray target must be Float32Array");
        }
        const std::size_t maxRows = info.elementCount / 16;
        const std::size_t n = w->writeColliders(bodiesPtr, bodyCount, layersMask, includeStatic,
                                                frame.get(), hasOrigin ? origin : nullptr,
                                                reinterpret_cast<float*>(info.data), maxRows);
        return static_cast<int32_t>(n);
    }

    ev::throwTypeError("bro.dynamics: syncColliders: target must be KernelBuffer or Float32Array");
    return 0;
}

int32_t HostDynamicsWorld::applyImpulsesBatch(ev::Value sourceVal, std::optional<ev::Value> optionsVal) {
    ev::Persistent sp(sourceVal);
    bro::dynamics::World* w = worldOf(worldId);
    if (!w) return 0;

    std::size_t reqCount = 0;
    bool hasCount = false;
    double origin[3] = {0.0, 0.0, 0.0};
    bool hasOrigin = false;
    float minImpulse = 1e-6f;
    std::size_t byteOffset = 0;

    if (optionsVal && !ev::isUndefined(*optionsVal) && !ev::isNull(*optionsVal) && ev::isObject(*optionsVal)) {
        ev::Persistent op(*optionsVal);
        ev::Value cntV = ev::getProperty(op.get(), "count");
        if (ev::isNumber(cntV)) {
            reqCount = static_cast<std::size_t>(std::max(0.0, ev::toDouble(cntV)));
            hasCount = true;
        }
        hasOrigin = readVec3d(ev::getProperty(op.get(), "origin"), origin);
        minImpulse = static_cast<float>(std::max(0.0, readNumProp(op.get(), "minImpulse", 1e-6)));
        byteOffset = static_cast<std::size_t>(std::max(0.0, readNumProp(op.get(), "byteOffset", 0.0)));
    }

    if (auto gbuf = brokernel::api::bufferOf(sp.get())) {
        if (byteOffset >= gbuf->bytes()) return 0;
        const std::size_t availRows = (gbuf->bytes() - byteOffset) / (8 * sizeof(float));
        const std::size_t rows = hasCount ? std::min(reqCount, availRows) : availRows;
        if (rows == 0) return 0;
        std::vector<float> host(rows * 8);
        std::string err;
        if (!gbuf->read(byteOffset, host.data(), rows * 8 * sizeof(float), &err)) {
            ev::throwError("bro.dynamics: applyImpulsesBatch: " + err);
        }
        return static_cast<int32_t>(
            w->applyImpulsesBatch(host.data(), rows, hasOrigin ? origin : nullptr, minImpulse));
    }

    if (ev::isTypedArray(sp.get())) {
        const auto info = ev::typedArrayInfo(sp.get());
        if (!info.data || info.elementKind != ev::elements::Float32) {
            ev::throwTypeError("bro.dynamics: applyImpulsesBatch: TypedArray source must be Float32Array");
        }
        const std::size_t availRows = info.elementCount / 8;
        const std::size_t rows = hasCount ? std::min(reqCount, availRows) : availRows;
        if (rows == 0) return 0;
        return static_cast<int32_t>(w->applyImpulsesBatch(reinterpret_cast<const float*>(info.data), rows,
                                                          hasOrigin ? origin : nullptr, minImpulse));
    }

    ev::throwTypeError("bro.dynamics: applyImpulsesBatch: source must be KernelBuffer or Float32Array");
    return 0;
}

bool HostDynamicsWorld::updateHeightField(int32_t body, ev::Value o) {
    ev::Persistent op(o);
    bro::dynamics::World* w = worldOf(worldId);
    if (!w || !ev::isObject(op.get())) return false;

    const int countX = static_cast<int>(readNumProp(op.get(), "countX", 0.0));
    const int countZ = static_cast<int>(readNumProp(op.get(), "countZ", 0.0));
    if (countX < 2 || countZ < 2) {
        ev::throwRangeError("bro.dynamics: updateHeightField: countX and countZ must be >= 2");
        return false;
    }
    const std::size_t need = static_cast<std::size_t>(countX) * static_cast<std::size_t>(countZ);
    float scale[3] = {1.0f, 1.0f, 1.0f};
    readVec3(ev::getProperty(op.get(), "scale"), scale);
    const float minH = static_cast<float>(readNumProp(op.get(), "minHeight", -100.0));
    const float maxH = static_cast<float>(readNumProp(op.get(), "maxHeight", 500.0));
    const std::size_t byteOffset = static_cast<std::size_t>(std::max(0.0, readNumProp(op.get(), "byteOffset", 0.0)));

    ev::Persistent hv(ev::getProperty(op.get(), "heights"));
    std::vector<float> heights;
    if (auto gbuf = brokernel::api::bufferOf(hv.get())) {
        const std::size_t needBytes = need * sizeof(float);
        if (byteOffset + needBytes > gbuf->bytes()) {
            ev::throwRangeError("bro.dynamics: updateHeightField: KernelBuffer smaller than countX * countZ floats");
            return false;
        }
        heights.resize(need);
        std::string err;
        if (!gbuf->read(byteOffset, heights.data(), needBytes, &err)) {
            ev::throwError("bro.dynamics: updateHeightField: " + err);
            return false;
        }
    } else {
        heights = readF32List(hv.get(), "updateHeightField.heights");
        if (heights.size() < need) {
            ev::throwRangeError("bro.dynamics: updateHeightField: heights shorter than countX * countZ");
            return false;
        }
    }
    return w->updateHeightField(rawId(body), heights.data(), countX, countZ, scale, minH, maxH);
}

}  // namespace bro::bronze_host::dynamics_detail
