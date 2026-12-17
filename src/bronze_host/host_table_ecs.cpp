// Zero-copy / SIMD bridges from bro.table & TableTimeline into GPU SharedBuffers,
// InstancedMeshNode, and GaussianSplatNode.

#include "bronze_host/host_table_ecs.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_shared_tensor.h"
#include "bronze_host/host_values.h"
#include "bronze_host/native_scene_internal.h"
#include "render/vulkan_compute.h"

#include <brokernel/api.h>
#include <brotable/api.h>
#include <brotable/table.h>
#include <brotable/table_timeline.h>
#include <brotensor/api.h>
#include <brotensor/kernel_interop.h>
#include <brotensor/runtime.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

using namespace brotable;

bool resolveColumnList(const Schema& schema, Value colsArg, std::vector<size_t>& out, std::string& err) {
    out.clear();
    if (hostIsArray(colsArg)) {
        ev::Persistent arr(colsArg);
        const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length"))));
        out.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            int idx = brotable::api::resolveColumnArg(schema, ev::getElement(arr.get(), i));
            if (idx < 0) { err = "invalid column in array"; return false; }
            out.push_back(static_cast<size_t>(idx));
        }
    } else if (!colsArg.isUndefined() && !colsArg.isNull()) {
        int idx = brotable::api::resolveColumnArg(schema, colsArg);
        if (idx < 0) { err = "invalid column"; return false; }
        out.push_back(static_cast<size_t>(idx));
    } else {
        err = "expects column name/index or array of columns";
        return false;
    }
    if (out.empty()) { err = "empty column list"; return false; }
    for (size_t c : out) {
        if (schema.columns[c].type == ColType::String) {
            err = "cannot pack/unpack string column '" + schema.columns[c].name + "'";
            return false;
        }
    }
    return true;
}

inline float readChunkColF32(const ColumnChunk& col, uint32_t row, float fallback = 0.0f) noexcept {
    if (col.hasNulls() && col.isNull(row)) return fallback;
    switch (col.type()) {
        case ColType::F32: return col.as<float>()[row];
        case ColType::F64: return static_cast<float>(col.as<double>()[row]);
        case ColType::I32: return static_cast<float>(col.as<int32_t>()[row]);
        case ColType::U32: return static_cast<float>(col.as<uint32_t>()[row]);
        case ColType::I64: return static_cast<float>(col.as<int64_t>()[row]);
        case ColType::U64: return static_cast<float>(col.as<uint64_t>()[row]);
        case ColType::Bool: return col.as<uint8_t>()[row] ? 1.0f : 0.0f;
        case ColType::Dict: return static_cast<float>(col.as<uint32_t>()[row]);
        case ColType::String: return fallback;
    }
    return fallback;
}

int findColAny(const Schema& schema, std::initializer_list<const char*> names) {
    for (const char* n : names) {
        int idx = schema.findColumn(n);
        if (idx >= 0) return idx;
    }
    return -1;
}

void resolveOptionalColGroup(const Schema& schema, Value optsObj, const char* key,
                             std::initializer_list<std::initializer_list<const char*>> defaults,
                             int* outIdx, size_t count) {
    for (size_t i = 0; i < count; ++i) outIdx[i] = -1;
    if (ev::isObject(optsObj)) {
        Value prop = ev::getProperty(optsObj, key);
        if (hostIsArray(prop)) {
            ev::Persistent arr(prop);
            const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length"))));
            for (size_t i = 0; i < count && i < n; ++i) {
                outIdx[i] = brotable::api::resolveColumnArg(schema, ev::getElement(arr.get(), static_cast<uint32_t>(i)));
            }
            return;
        }
    }
    size_t i = 0;
    for (const auto& alts : defaults) {
        if (i >= count) break;
        outIdx[i++] = findColAny(schema, alts);
    }
}

std::shared_ptr<render::ComputeBuffer> unwrapReusableComputeBuffer(Value optsObj, size_t needBytes) {
    if (!ev::isObject(optsObj)) return nullptr;
    Value bv = ev::getProperty(optsObj, "buffer");
    if (ev::isUndefined(bv) || ev::isNull(bv)) return nullptr;
    auto cb = computeBufferOf(bv);
    if (!cb && ev::isObject(bv)) cb = computeBufferOf(ev::getProperty(bv, "buffer"));
    if (cb && cb->size() >= needBytes) return cb;
    return nullptr;
}

Value packSnapshotToShared(const TableSnapshot& snap, Value colsArg, Value optsArg) {
    std::vector<size_t> colIndices;
    std::string err;
    if (!resolveColumnList(snap.schema, colsArg, colIndices, err)) {
        return ev::throwTypeError("packToShared: " + err);
    }

    brotensor::Dtype dt = brotensor::Dtype::FP32;
    Value outObj = ev::undefined();
    if (ev::isObject(optsArg)) {
        ev::Persistent o(optsArg);
        Value dv = ev::getProperty(o.get(), "dtype");
        if (ev::isString(dv)) {
            std::string s = ev::toUtf8(dv);
            if (s == "i32" || s == "int32") dt = brotensor::Dtype::INT32;
            else if (s != "f32" && s != "fp32" && s != "float32") {
                return ev::throwTypeError("packToShared: dtype must be 'f32' or 'i32'");
            }
        }
        Value ov = ev::getProperty(o.get(), "out");
        if (ev::isObject(ov)) outObj = ov;
    }

    auto* comp = engineCompute();
    if (!comp) return ev::throwError("packToShared: Vulkan compute device unavailable");

    const size_t rows = snap.rowCount();
    const size_t cols = colIndices.size();
    const size_t byteLen = rows * cols * 4u;

    if (!ev::isUndefined(outObj)) {
        ev::Persistent root(outObj);
        auto cb = computeBufferOf(outObj);
        if (!cb) cb = computeBufferOf(ev::getProperty(root.get(), "buffer"));
        if (!cb) return ev::throwTypeError("packToShared: opts.out must be a SharedBuffer or KernelBuffer");
        if (cb->size() < byteLen) {
            return ev::throwRangeError("packToShared: opts.out buffer is smaller than rows * cols * 4 bytes");
        }
        if (byteLen > 0) {
            bool ok = comp->write(*cb, 0, byteLen, [&](uint8_t* staging) {
                if (dt == brotensor::Dtype::INT32) {
                    brotable::packSnapshotColumnsI32(snap, colIndices, reinterpret_cast<int32_t*>(staging), rows);
                } else {
                    brotable::packSnapshotColumnsF32(snap, colIndices, reinterpret_cast<float*>(staging), rows);
                }
            });
            if (!ok) return ev::throwError("packToShared: GPU buffer write failed");
            comp->flush();
        }
        return root.get();
    }

    ensureTensorApi();
    SharedTensorAllocation alloc;
    const int allocRows = static_cast<int>(std::max<size_t>(1, rows));
    if (!createZeroCopySharedTensor(allocRows, static_cast<int>(cols), dt, brotensor::default_device(), alloc, &err)) {
        return ev::throwError("packToShared: " + err);
    }
    if (byteLen > 0) {
        bool ok = comp->write(*alloc.computeBuffer, 0, byteLen, [&](uint8_t* staging) {
            if (dt == brotensor::Dtype::INT32) {
                brotable::packSnapshotColumnsI32(snap, colIndices, reinterpret_cast<int32_t*>(staging), rows);
            } else {
                brotable::packSnapshotColumnsF32(snap, colIndices, reinterpret_cast<float*>(staging), rows);
            }
        });
        if (!ok) return ev::throwError("packToShared: GPU buffer write failed");
        comp->flush();
    }
    ev::Persistent bufJs(alloc.bufferJs);
    ev::Persistent tenJs(alloc.tensorJs);
    ObjectBuilder ob;
    ob.set("buffer", bufJs.get());
    ob.set("tensor", tenJs.get());
    ob.set("rows", ev::fromDouble(static_cast<double>(rows)));
    ob.set("cols", ev::fromDouble(static_cast<double>(cols)));
    ob.set("byteLength", ev::fromDouble(static_cast<double>(alloc.byteLength)));
    ob.set("zeroCopy", ev::fromBool(alloc.zeroCopy));
    if (!alloc.why.empty()) ob.set("why", ev::fromUtf8(alloc.why));
    return ob.get();
}

Value unpackSharedToTable(const std::shared_ptr<Table>& tbl, Value srcArg, Value colsArg, Value optsArg) {
    std::vector<size_t> colIndices;
    std::string err;
    if (!resolveColumnList(tbl->schema(), colsArg, colIndices, err)) {
        return ev::throwTypeError("unpackFromShared: " + err);
    }

    std::shared_ptr<render::ComputeBuffer> cb = computeBufferOf(srcArg);
    brotensor::Tensor* tensor = brotensor::api::getTensorFromHandle(srcArg);
    if (!cb && !tensor && ev::isObject(srcArg)) {
        ev::Persistent root(srcArg);
        cb = computeBufferOf(ev::getProperty(root.get(), "buffer"));
        tensor = brotensor::api::getTensorFromHandle(ev::getProperty(root.get(), "tensor"));
    }
    if (!cb && !tensor) {
        return ev::throwTypeError("unpackFromShared: source must be a SharedBuffer, KernelBuffer, or GpuTensor");
    }

    size_t stride = colIndices.size();
    if (tensor && static_cast<size_t>(tensor->cols) >= colIndices.size()) {
        stride = static_cast<size_t>(tensor->cols);
    }
    size_t maxRows = tbl->rowCount();
    if (ev::isObject(optsArg)) {
        ev::Persistent o(optsArg);
        Value sv = ev::getProperty(o.get(), "stride");
        if (ev::isNumber(sv)) stride = std::max(colIndices.size(), static_cast<size_t>(ev::toDouble(sv)));
        Value rv = ev::getProperty(o.get(), "rows");
        if (ev::isNumber(rv)) maxRows = std::min(maxRows, static_cast<size_t>(std::max(0.0, ev::toDouble(rv))));
    }
    if (maxRows == 0) return ev::fromDouble(0.0);

    const size_t needFloats = maxRows * stride;
    const size_t needBytes = needFloats * sizeof(float);
    std::vector<float> host(needFloats);

    if (cb) {
        auto* comp = engineCompute();
        if (!comp) return ev::throwError("unpackFromShared: Vulkan compute device unavailable");
        if (cb->size() < needBytes) {
            return ev::throwRangeError("unpackFromShared: source buffer too small for rows * stride * 4 bytes");
        }
        if (!comp->read(*cb, 0, host.data(), needBytes)) {
            return ev::throwError("unpackFromShared: GPU buffer readback failed");
        }
    } else {
        if (tensor->dtype != brotensor::Dtype::FP32) {
            return ev::throwTypeError("unpackFromShared: GpuTensor source must be FP32");
        }
        if (tensor->bytes() < needBytes) {
            return ev::throwRangeError("unpackFromShared: source GpuTensor too small");
        }
        if (!brotensor::interop::copy_bytes_from_tensor(*tensor, host.data(), needBytes, &err)) {
            return ev::throwError("unpackFromShared: " + err);
        }
    }

    const size_t written = brotable::unpackTableColumnsF32(*tbl, colIndices, host.data(), maxRows, stride);
    return ev::fromDouble(static_cast<double>(written));
}

void writeQuatScalePosRow16(float* dst, float px, float py, float pz,
                            float qx, float qy, float qz, float qw,
                            float sx, float sy, float sz,
                            float r, float g, float b, float a) noexcept {
    const float qlen2 = qx * qx + qy * qy + qz * qz + qw * qw;
    if (qlen2 > 1e-12f) {
        const float inv = 1.0f / std::sqrt(qlen2);
        qx *= inv; qy *= inv; qz *= inv; qw *= inv;
    } else {
        qx = 0.0f; qy = 0.0f; qz = 0.0f; qw = 1.0f;
    }
    const float xx = qx * qx, yy = qy * qy, zz = qz * qz;
    const float xy = qx * qy, xz = qx * qz, yz = qy * qz;
    const float wx = qw * qx, wy = qw * qy, wz = qw * qz;

    dst[0] = (1.0f - 2.0f * (yy + zz)) * sx;
    dst[1] = 2.0f * (xy - wz) * sy;
    dst[2] = 2.0f * (xz + wy) * sz;
    dst[3] = px;

    dst[4] = 2.0f * (xy + wz) * sx;
    dst[5] = (1.0f - 2.0f * (xx + zz)) * sy;
    dst[6] = 2.0f * (yz - wx) * sz;
    dst[7] = py;

    dst[8]  = 2.0f * (xz - wy) * sx;
    dst[9]  = 2.0f * (yz + wx) * sy;
    dst[10] = (1.0f - 2.0f * (xx + yy)) * sz;
    dst[11] = pz;

    dst[12] = r;
    dst[13] = g;
    dst[14] = b;
    dst[15] = a;
}

Value syncSnapshotToInstancedMesh(const TableSnapshot& snap, Value nodeArg, Value optsArg) {
    auto* n = unwrapSceneNode(nodeArg);
    if (!n || n->type() != scene::SceneNode::Type::InstancedMesh) {
        return ev::throwTypeError("syncToInstancedMesh: arg 0 must be an InstancedMeshNode");
    }
    auto* instNode = static_cast<scene::InstancedMeshNode*>(n);
    auto* comp = engineCompute();
    if (!comp) return ev::throwError("syncToInstancedMesh: Vulkan compute device unavailable");

    const size_t count = snap.rowCount();
    const size_t byteLen = std::max<size_t>(64u, count * 16u * sizeof(float));

    std::vector<size_t> explicitCols;
    bool useExplicit = false;
    float uniformScale = 1.0f;
    std::array<float, 4> defColor = {1.0f, 1.0f, 1.0f, 1.0f};
    std::shared_ptr<render::ComputeBuffer> cb;

    ev::Persistent optsRoot(ev::isObject(optsArg) ? optsArg : ev::undefined());
    if (!ev::isUndefined(optsRoot.get())) {
        Value cv = ev::getProperty(optsRoot.get(), "cols");
        if (hostIsArray(cv)) {
            std::string err;
            if (!resolveColumnList(snap.schema, cv, explicitCols, err) || explicitCols.size() != 16) {
                return ev::throwTypeError("syncToInstancedMesh: opts.cols must have exactly 16 columns");
            }
            useExplicit = true;
        }
        Value sv = ev::getProperty(optsRoot.get(), "scale");
        if (ev::isNumber(sv)) uniformScale = static_cast<float>(ev::toDouble(sv));
        Value colV = ev::getProperty(optsRoot.get(), "color");
        if (hostIsArray(colV)) {
            ev::Persistent ca(colV);
            const uint32_t cn = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(ca.get(), "length"))));
            for (uint32_t i = 0; i < std::min<uint32_t>(4, cn); ++i) {
                defColor[i] = static_cast<float>(ev::toDouble(ev::getElement(ca.get(), i)));
            }
        }
        cb = unwrapReusableComputeBuffer(optsRoot.get(), byteLen);
    }

    int posCols[3], quatCols[4], scaleCols[3], colorCols[4];
    if (!useExplicit) {
        resolveOptionalColGroup(snap.schema, optsRoot.get(), "posCols", {{"px", "x"}, {"py", "y"}, {"pz", "z"}}, posCols, 3);
        resolveOptionalColGroup(snap.schema, optsRoot.get(), "quatCols", {{"qx"}, {"qy"}, {"qz"}, {"qw"}}, quatCols, 4);
        resolveOptionalColGroup(snap.schema, optsRoot.get(), "scaleCols", {{"sx"}, {"sy"}, {"sz"}}, scaleCols, 3);
        resolveOptionalColGroup(snap.schema, optsRoot.get(), "colorCols", {{"r"}, {"g"}, {"b"}, {"a"}}, colorCols, 4);
        if (posCols[0] < 0 || posCols[1] < 0 || posCols[2] < 0) {
            return ev::throwTypeError("syncToInstancedMesh: table must have (px,py,pz) or (x,y,z) columns or opts.cols");
        }
    }

    if (!cb) {
        std::string err;
        cb = comp->createBuffer(byteLen, &err);
        if (!cb) return ev::throwError("syncToInstancedMesh: " + err);
    }

    if (count > 0) {
        const size_t writeBytes = count * 16u * sizeof(float);
        bool ok = comp->write(*cb, 0, writeBytes, [&](uint8_t* staging) {
            float* out = reinterpret_cast<float*>(staging);
            if (useExplicit) {
                brotable::packSnapshotColumnsF32(snap, explicitCols, out, count);
                return;
            }
            size_t outRow = 0;
            for (const auto& fc : snap.chunks) {
                if (fc.aliveCount == 0) continue;
                const ColumnChunk* cPx = fc.columns[posCols[0]].get();
                const ColumnChunk* cPy = fc.columns[posCols[1]].get();
                const ColumnChunk* cPz = fc.columns[posCols[2]].get();
                const bool hasQ = quatCols[0] >= 0 && quatCols[1] >= 0 && quatCols[2] >= 0 && quatCols[3] >= 0;
                const ColumnChunk* cQx = hasQ ? fc.columns[quatCols[0]].get() : nullptr;
                const ColumnChunk* cQy = hasQ ? fc.columns[quatCols[1]].get() : nullptr;
                const ColumnChunk* cQz = hasQ ? fc.columns[quatCols[2]].get() : nullptr;
                const ColumnChunk* cQw = hasQ ? fc.columns[quatCols[3]].get() : nullptr;
                const ColumnChunk* cSx = scaleCols[0] >= 0 ? fc.columns[scaleCols[0]].get() : nullptr;
                const ColumnChunk* cSy = scaleCols[1] >= 0 ? fc.columns[scaleCols[1]].get() : nullptr;
                const ColumnChunk* cSz = scaleCols[2] >= 0 ? fc.columns[scaleCols[2]].get() : nullptr;
                const ColumnChunk* cR = colorCols[0] >= 0 ? fc.columns[colorCols[0]].get() : nullptr;
                const ColumnChunk* cG = colorCols[1] >= 0 ? fc.columns[colorCols[1]].get() : nullptr;
                const ColumnChunk* cB = colorCols[2] >= 0 ? fc.columns[colorCols[2]].get() : nullptr;
                const ColumnChunk* cA = colorCols[3] >= 0 ? fc.columns[colorCols[3]].get() : nullptr;

                auto emitRow = [&](uint32_t r) {
                    const float px = readChunkColF32(*cPx, r, 0.0f);
                    const float py = readChunkColF32(*cPy, r, 0.0f);
                    const float pz = readChunkColF32(*cPz, r, 0.0f);
                    const float qx = cQx ? readChunkColF32(*cQx, r, 0.0f) : 0.0f;
                    const float qy = cQy ? readChunkColF32(*cQy, r, 0.0f) : 0.0f;
                    const float qz = cQz ? readChunkColF32(*cQz, r, 0.0f) : 0.0f;
                    const float qw = cQw ? readChunkColF32(*cQw, r, 1.0f) : 1.0f;
                    const float sx = cSx ? readChunkColF32(*cSx, r, uniformScale) : uniformScale;
                    const float sy = cSy ? readChunkColF32(*cSy, r, sx) : (cSx ? sx : uniformScale);
                    const float sz = cSz ? readChunkColF32(*cSz, r, sx) : (cSx ? sx : uniformScale);
                    const float cr = cR ? readChunkColF32(*cR, r, defColor[0]) : defColor[0];
                    const float cg = cG ? readChunkColF32(*cG, r, defColor[1]) : defColor[1];
                    const float cbv = cB ? readChunkColF32(*cB, r, defColor[2]) : defColor[2];
                    const float ca = cA ? readChunkColF32(*cA, r, defColor[3]) : defColor[3];
                    writeQuatScalePosRow16(out + outRow * 16u, px, py, pz, qx, qy, qz, qw, sx, sy, sz, cr, cg, cbv, ca);
                    ++outRow;
                };

                if (fc.allAlive()) {
                    for (uint32_t r = 0; r < fc.rowCount && outRow < count; ++r) emitRow(r);
                } else {
                    const uint32_t nWords = (fc.rowCount + 63u) >> 6;
                    for (uint32_t w = 0; w < nWords && outRow < count; ++w) {
                        uint64_t word = fc.aliveWords[w];
                        while (word != 0 && outRow < count) {
                            const uint32_t bit = static_cast<uint32_t>(std::countr_zero(word));
                            word &= (word - 1ULL);
                            const uint32_t r = (w << 6) + bit;
                            if (r < fc.rowCount) emitRow(r);
                        }
                    }
                }
            }
        });
        if (!ok) return ev::throwError("syncToInstancedMesh: GPU write failed");
        comp->flush();
    }

    instNode->setInstanceRows(cb, count);
    ev::Persistent bufJs(brokernel::api::bufferValue(wrapEngineComputeBuffer(cb)));
    ObjectBuilder res;
    res.set("count", ev::fromDouble(static_cast<double>(count)));
    res.set("buffer", bufJs.get());
    return res.get();
}

Value syncSnapshotToGaussianSplat(const TableSnapshot& snap, Value nodeArg, Value optsArg) {
    auto* n = unwrapSceneNode(nodeArg);
    if (!n || n->type() != scene::SceneNode::Type::GaussianSplat) {
        return ev::throwTypeError("syncToGaussianSplat: arg 0 must be a GaussianSplatNode");
    }
    auto* splatNode = static_cast<scene::GaussianSplatNode*>(n);
    auto* comp = engineCompute();
    if (!comp) return ev::throwError("syncToGaussianSplat: Vulkan compute device unavailable");

    const size_t count = snap.rowCount();
    const size_t byteLen = std::max<size_t>(64u, count * 16u * sizeof(float));

    std::vector<size_t> explicitCols;
    bool useExplicit = false;
    float defScale = 0.1f;
    float defOpacity = 1.0f;
    std::array<float, 3> defColor = {0.85f, 0.85f, 0.85f};
    std::shared_ptr<render::ComputeBuffer> cb;

    ev::Persistent optsRoot(ev::isObject(optsArg) ? optsArg : ev::undefined());
    if (!ev::isUndefined(optsRoot.get())) {
        Value cv = ev::getProperty(optsRoot.get(), "cols");
        if (hostIsArray(cv)) {
            std::string err;
            if (!resolveColumnList(snap.schema, cv, explicitCols, err) || explicitCols.size() != 16) {
                return ev::throwTypeError("syncToGaussianSplat: opts.cols must have exactly 16 columns");
            }
            useExplicit = true;
        }
        Value sv = ev::getProperty(optsRoot.get(), "scale");
        if (ev::isNumber(sv)) defScale = static_cast<float>(std::max(1e-4, ev::toDouble(sv)));
        Value ov = ev::getProperty(optsRoot.get(), "opacity");
        if (ev::isNumber(ov)) defOpacity = static_cast<float>(std::clamp(ev::toDouble(ov), 0.0, 1.0));
        Value colV = ev::getProperty(optsRoot.get(), "color");
        if (hostIsArray(colV)) {
            ev::Persistent ca(colV);
            const uint32_t cn = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(ca.get(), "length"))));
            for (uint32_t i = 0; i < std::min<uint32_t>(3, cn); ++i) {
                defColor[i] = static_cast<float>(ev::toDouble(ev::getElement(ca.get(), i)));
            }
        }
        cb = unwrapReusableComputeBuffer(optsRoot.get(), byteLen);
    }

    int posCols[3], quatCols[4], scaleCols[3], colorCols[3];
    int opCol = -1;
    if (!useExplicit) {
        resolveOptionalColGroup(snap.schema, optsRoot.get(), "posCols", {{"px", "x"}, {"py", "y"}, {"pz", "z"}}, posCols, 3);
        resolveOptionalColGroup(snap.schema, optsRoot.get(), "quatCols", {{"qx"}, {"qy"}, {"qz"}, {"qw"}}, quatCols, 4);
        resolveOptionalColGroup(snap.schema, optsRoot.get(), "scaleCols", {{"sx"}, {"sy"}, {"sz"}}, scaleCols, 3);
        resolveOptionalColGroup(snap.schema, optsRoot.get(), "colorCols", {{"r"}, {"g"}, {"b"}}, colorCols, 3);
        opCol = findColAny(snap.schema, {"opacity", "alpha", "a"});
        if (posCols[0] < 0 || posCols[1] < 0 || posCols[2] < 0) {
            return ev::throwTypeError("syncToGaussianSplat: table must have (px,py,pz) or (x,y,z) columns or opts.cols");
        }
    }

    if (!cb) {
        std::string err;
        cb = comp->createBuffer(byteLen, &err);
        if (!cb) return ev::throwError("syncToGaussianSplat: " + err);
    }

    bromath::AABB3 bounds{{1e9f, 1e9f, 1e9f}, {-1e9f, -1e9f, -1e9f}};
    float maxSigma = defScale;
    if (count > 0) {
        const size_t writeBytes = count * 16u * sizeof(float);
        bool ok = comp->write(*cb, 0, writeBytes, [&](uint8_t* staging) {
            float* out = reinterpret_cast<float*>(staging);
            if (useExplicit) {
                brotable::packSnapshotColumnsF32(snap, explicitCols, out, count);
                for (size_t i = 0; i < count; ++i) {
                    const float* r = out + i * 16u;
                    bounds.min.x = std::min(bounds.min.x, r[0]);
                    bounds.min.y = std::min(bounds.min.y, r[1]);
                    bounds.min.z = std::min(bounds.min.z, r[2]);
                    bounds.max.x = std::max(bounds.max.x, r[0]);
                    bounds.max.y = std::max(bounds.max.y, r[1]);
                    bounds.max.z = std::max(bounds.max.z, r[2]);
                    maxSigma = std::max({maxSigma, std::abs(r[8]), std::abs(r[9]), std::abs(r[10])});
                }
                return;
            }
            size_t outRow = 0;
            for (const auto& fc : snap.chunks) {
                if (fc.aliveCount == 0) continue;
                const ColumnChunk* cPx = fc.columns[posCols[0]].get();
                const ColumnChunk* cPy = fc.columns[posCols[1]].get();
                const ColumnChunk* cPz = fc.columns[posCols[2]].get();
                const ColumnChunk* cOp = opCol >= 0 ? fc.columns[opCol].get() : nullptr;
                const bool hasQ = quatCols[0] >= 0 && quatCols[1] >= 0 && quatCols[2] >= 0 && quatCols[3] >= 0;
                const ColumnChunk* cQx = hasQ ? fc.columns[quatCols[0]].get() : nullptr;
                const ColumnChunk* cQy = hasQ ? fc.columns[quatCols[1]].get() : nullptr;
                const ColumnChunk* cQz = hasQ ? fc.columns[quatCols[2]].get() : nullptr;
                const ColumnChunk* cQw = hasQ ? fc.columns[quatCols[3]].get() : nullptr;
                const ColumnChunk* cSx = scaleCols[0] >= 0 ? fc.columns[scaleCols[0]].get() : nullptr;
                const ColumnChunk* cSy = scaleCols[1] >= 0 ? fc.columns[scaleCols[1]].get() : nullptr;
                const ColumnChunk* cSz = scaleCols[2] >= 0 ? fc.columns[scaleCols[2]].get() : nullptr;
                const ColumnChunk* cR = colorCols[0] >= 0 ? fc.columns[colorCols[0]].get() : nullptr;
                const ColumnChunk* cG = colorCols[1] >= 0 ? fc.columns[colorCols[1]].get() : nullptr;
                const ColumnChunk* cB = colorCols[2] >= 0 ? fc.columns[colorCols[2]].get() : nullptr;

                auto emitRow = [&](uint32_t r) {
                    float* dst = out + outRow * 16u;
                    const float px = readChunkColF32(*cPx, r, 0.0f);
                    const float py = readChunkColF32(*cPy, r, 0.0f);
                    const float pz = readChunkColF32(*cPz, r, 0.0f);
                    const float sx = std::max(1e-4f, cSx ? readChunkColF32(*cSx, r, defScale) : defScale);
                    const float sy = std::max(1e-4f, cSy ? readChunkColF32(*cSy, r, sx) : (cSx ? sx : defScale));
                    const float sz = std::max(1e-4f, cSz ? readChunkColF32(*cSz, r, sx) : (cSx ? sx : defScale));
                    dst[0] = px; dst[1] = py; dst[2] = pz;
                    dst[3] = cOp ? std::clamp(readChunkColF32(*cOp, r, defOpacity), 0.0f, 1.0f) : defOpacity;
                    dst[4] = cQx ? readChunkColF32(*cQx, r, 0.0f) : 0.0f;
                    dst[5] = cQy ? readChunkColF32(*cQy, r, 0.0f) : 0.0f;
                    dst[6] = cQz ? readChunkColF32(*cQz, r, 0.0f) : 0.0f;
                    dst[7] = cQw ? readChunkColF32(*cQw, r, 1.0f) : 1.0f;
                    dst[8] = sx; dst[9] = sy; dst[10] = sz; dst[11] = 0.0f;
                    dst[12] = cR ? readChunkColF32(*cR, r, defColor[0]) : defColor[0];
                    dst[13] = cG ? readChunkColF32(*cG, r, defColor[1]) : defColor[1];
                    dst[14] = cB ? readChunkColF32(*cB, r, defColor[2]) : defColor[2];
                    dst[15] = 0.0f;
                    bounds.min.x = std::min(bounds.min.x, px);
                    bounds.min.y = std::min(bounds.min.y, py);
                    bounds.min.z = std::min(bounds.min.z, pz);
                    bounds.max.x = std::max(bounds.max.x, px);
                    bounds.max.y = std::max(bounds.max.y, py);
                    bounds.max.z = std::max(bounds.max.z, pz);
                    maxSigma = std::max({maxSigma, sx, sy, sz});
                    ++outRow;
                };

                if (fc.allAlive()) {
                    for (uint32_t r = 0; r < fc.rowCount && outRow < count; ++r) emitRow(r);
                } else {
                    const uint32_t nWords = (fc.rowCount + 63u) >> 6;
                    for (uint32_t w = 0; w < nWords && outRow < count; ++w) {
                        uint64_t word = fc.aliveWords[w];
                        while (word != 0 && outRow < count) {
                            const uint32_t bit = static_cast<uint32_t>(std::countr_zero(word));
                            word &= (word - 1ULL);
                            const uint32_t r = (w << 6) + bit;
                            if (r < fc.rowCount) emitRow(r);
                        }
                    }
                }
            }
        });
        if (!ok) return ev::throwError("syncToGaussianSplat: GPU write failed");
        comp->flush();
        const float pad = 3.0f * maxSigma;
        bounds.min.x -= pad; bounds.min.y -= pad; bounds.min.z -= pad;
        bounds.max.x += pad; bounds.max.y += pad; bounds.max.z += pad;
    } else {
        bounds = bromath::AABB3{{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}};
    }

    splatNode->setExternalSplatBuffer(cb, count, bounds, maxSigma);
    ev::Persistent bufJs(brokernel::api::bufferValue(wrapEngineComputeBuffer(cb)));
    ObjectBuilder res;
    res.set("count", ev::fromDouble(static_cast<double>(count)));
    res.set("buffer", bufJs.get());
    return res.get();
}

}  // namespace

void attachTableEcsMembers(ev::ObjectBuilder& proto) {
    proto.def("packToShared", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = brotable::api::tableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.packToShared: invalid receiver");
        return packSnapshotToShared(*tbl->snapshot(), argAt(args, 0), argAt(args, 1));
    });
    proto.def("unpackFromShared", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = brotable::api::tableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.unpackFromShared: invalid receiver");
        return unpackSharedToTable(tbl, argAt(args, 0), argAt(args, 1), argAt(args, 2));
    });
    proto.def("syncToInstancedMesh", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = brotable::api::tableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.syncToInstancedMesh: invalid receiver");
        return syncSnapshotToInstancedMesh(*tbl->snapshot(), argAt(args, 0), argAt(args, 1));
    });
    proto.def("syncToGaussianSplat", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = brotable::api::tableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.syncToGaussianSplat: invalid receiver");
        return syncSnapshotToGaussianSplat(*tbl->snapshot(), argAt(args, 0), argAt(args, 1));
    });
}

void attachSnapshotEcsMembers(ev::ObjectBuilder& proto) {
    proto.def("packToShared", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = brotable::api::snapshotOf(thisVal);
        if (!snap) return ev::throwTypeError("TableSnapshot.packToShared: invalid receiver");
        return packSnapshotToShared(*snap, argAt(args, 0), argAt(args, 1));
    });
    proto.def("syncToInstancedMesh", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = brotable::api::snapshotOf(thisVal);
        if (!snap) return ev::throwTypeError("TableSnapshot.syncToInstancedMesh: invalid receiver");
        return syncSnapshotToInstancedMesh(*snap, argAt(args, 0), argAt(args, 1));
    });
    proto.def("syncToGaussianSplat", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = brotable::api::snapshotOf(thisVal);
        if (!snap) return ev::throwTypeError("TableSnapshot.syncToGaussianSplat: invalid receiver");
        return syncSnapshotToGaussianSplat(*snap, argAt(args, 0), argAt(args, 1));
    });
}

void attachTimelineEcsMembers(ev::ObjectBuilder& proto) {
    proto.def("toTensorAt", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tl = brotable::api::timelineOf(thisVal);
        if (!tl) return ev::throwTypeError("Timeline.toTensorAt: invalid receiver");
        const int64_t tick = hasArg(args, 0) ? static_cast<int64_t>(ev::toDouble(args[0])) : 0;
        auto snap = tl->snapshotAt(tick);
        if (!snap) return ev::throwRangeError("Timeline.toTensorAt: no snapshot available at tick");
        return exportSnapshotToTensor(*snap, argAt(args, 1), argAt(args, 2));
    });
    proto.def("packToSharedAt", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tl = brotable::api::timelineOf(thisVal);
        if (!tl) return ev::throwTypeError("Timeline.packToSharedAt: invalid receiver");
        const int64_t tick = hasArg(args, 0) ? static_cast<int64_t>(ev::toDouble(args[0])) : 0;
        auto snap = tl->snapshotAt(tick);
        if (!snap) return ev::throwRangeError("Timeline.packToSharedAt: no snapshot available at tick");
        return packSnapshotToShared(*snap, argAt(args, 1), argAt(args, 2));
    });
    proto.def("syncToInstancedMeshAt", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tl = brotable::api::timelineOf(thisVal);
        if (!tl) return ev::throwTypeError("Timeline.syncToInstancedMeshAt: invalid receiver");
        const int64_t tick = hasArg(args, 0) ? static_cast<int64_t>(ev::toDouble(args[0])) : 0;
        auto snap = tl->snapshotAt(tick);
        if (!snap) return ev::throwRangeError("Timeline.syncToInstancedMeshAt: no snapshot available at tick");
        return syncSnapshotToInstancedMesh(*snap, argAt(args, 1), argAt(args, 2));
    });
    proto.def("syncToGaussianSplatAt", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tl = brotable::api::timelineOf(thisVal);
        if (!tl) return ev::throwTypeError("Timeline.syncToGaussianSplatAt: invalid receiver");
        const int64_t tick = hasArg(args, 0) ? static_cast<int64_t>(ev::toDouble(args[0])) : 0;
        auto snap = tl->snapshotAt(tick);
        if (!snap) return ev::throwRangeError("Timeline.syncToGaussianSplatAt: no snapshot available at tick");
        return syncSnapshotToGaussianSplat(*snap, argAt(args, 1), argAt(args, 2));
    });
}

}  // namespace bro::bronze_host
