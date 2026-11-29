#include "bronze_host/host_table.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"
#include "embed/embed_host_class.h"
#include "embed/embed_typed_array.h"
#include <brokernel/api.h>
#include <brotable/table_arrow_ipc.h>
#include <brotable/table_stream.h>
#include "util/asset_path.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

using namespace brotable;

ev::HostClass g_streamClass;

struct HostStreamHandle {
    std::unique_ptr<StreamIngestor> stream;
};

HostStreamHandle* streamOf(Value v) {
    return g_streamClass.installed()
               ? static_cast<HostStreamHandle*>(g_streamClass.unwrap(v))
               : nullptr;
}

bool parsePackDtypeJs(const std::string& s, PackDtype& out) {
    if (s == "f32" || s == "fp32" || s == "float32") { out = PackDtype::F32; return true; }
    if (s == "f64" || s == "fp64" || s == "float64") { out = PackDtype::F64; return true; }
    if (s == "i32" || s == "int32") { out = PackDtype::I32; return true; }
    if (s == "u32" || s == "uint32") { out = PackDtype::U32; return true; }
    return false;
}

bool parsePackSpecJs(const Schema& schema, Value specVal, PackSpec& out, std::string& err) {
    if (!ev::isObject(specVal)) {
        err = "pack spec must be an object";
        return false;
    }
    ev::Persistent sp(specVal);
    Value lVal = ev::getProperty(sp.get(), "layout");
    if (ev::isString(lVal)) {
        const std::string ls = ev::toUtf8(lVal);
        if (ls == "soa" || ls == "SoA") out.layout = PackLayout::SoA;
        else out.layout = PackLayout::AoS;
    }
    Value stVal = ev::getProperty(sp.get(), "aosStrideBytes");
    if (stVal.isUndefined()) stVal = ev::getProperty(sp.get(), "strideBytes");
    if (stVal.isNumber()) out.aosStrideBytes = static_cast<uint32_t>(std::max(0.0, stVal.asNumber()));

    Value fVal = ev::getProperty(sp.get(), "fields");
    if (fVal.isUndefined()) fVal = ev::getProperty(sp.get(), "cols");
    if (!isJsArray(fVal)) {
        err = "pack spec requires fields array";
        return false;
    }
    ev::Persistent arr(fVal);
    const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length"))));
    out.fields.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        Value el = ev::getElement(arr.get(), i);
        PackField pf;
        if (ev::isString(el)) {
            pf.colName = ev::toUtf8(el);
            pf.dtype = PackDtype::F32;
        } else if (ev::isObject(el)) {
            ev::Persistent fo(el);
            Value cn = ev::getProperty(fo.get(), "col");
            if (cn.isUndefined()) cn = ev::getProperty(fo.get(), "colName");
            if (ev::isString(cn)) pf.colName = ev::toUtf8(cn);
            else if (cn.isNumber()) pf.colIdx = static_cast<int32_t>(cn.asNumber());
            Value dt = ev::getProperty(fo.get(), "dtype");
            if (ev::isString(dt) && !parsePackDtypeJs(ev::toUtf8(dt), pf.dtype)) {
                err = "invalid pack dtype";
                return false;
            }
            Value sc = ev::getProperty(fo.get(), "scale");
            if (sc.isNumber()) pf.scale = sc.asNumber();
            Value bi = ev::getProperty(fo.get(), "bias");
            if (bi.isNumber()) pf.bias = bi.asNumber();
            Value bo = ev::getProperty(fo.get(), "byteOffset");
            if (bo.isNumber()) pf.byteOffset = static_cast<uint32_t>(std::max(0.0, bo.asNumber()));
        } else {
            err = "invalid pack field entry";
            return false;
        }
        if (pf.colIdx < 0 && !pf.colName.empty()) {
            pf.colIdx = schema.findColumn(pf.colName);
        }
        if (pf.colIdx < 0 || static_cast<size_t>(pf.colIdx) >= schema.columns.size()) {
            err = "unknown pack column '" + pf.colName + "'";
            return false;
        }
        out.fields.push_back(std::move(pf));
    }
    return !out.fields.empty();
}

Value packResultToJs(const PackResult& r) {
    ObjectBuilder ob;
    ob.set("ok", ev::fromBool(r.ok));
    if (!r.error.empty()) ob.set("error", ev::fromUtf8(r.error));
    ob.set("rowsPacked", ev::fromDouble(static_cast<double>(r.rowsPacked)));
    ob.set("bytesWritten", ev::fromDouble(static_cast<double>(r.bytesWritten)));
    ob.set("strideBytes", ev::fromDouble(static_cast<double>(r.strideBytes)));
    ob.set("chunksTouched", ev::fromDouble(static_cast<double>(r.chunksTouched)));
    return ob.get();
}

Value runPackIntoTypedArray(const TableSnapshot& snap, Value targetVal, Value specVal,
                            bool dirtyOnly, uint64_t sinceVer) {
    auto ta = ev::typedArrayInfo(targetVal);
    if (!ta || !ta.data) {
        return ev::throwTypeError("packInto: arg 0 must be a TypedArray");
    }
    PackSpec spec;
    std::string err;
    if (!parsePackSpecJs(snap.schema, specVal, spec, err)) {
        return ev::throwTypeError("packInto: " + err);
    }
    PackResult r = dirtyOnly
                       ? packDirtyChunksInto(snap, sinceVer, spec, ta.data, ta.byteLength)
                       : packSnapshotInto(snap, spec, ta.data, ta.byteLength);
    if (!r.ok) return ev::throwError("packInto: " + r.error);
    return packResultToJs(r);
}

Value runPackDirtyToKernelBuffer(const TableSnapshot& snap, uint64_t sinceVer,
                                  Value specVal, Value kbVal) {
    auto kb = brokernel::api::bufferOf(kbVal);
    if (!kb) return ev::throwTypeError("packDirtyToKernelBuffer: expects KernelBuffer target");
    PackSpec spec;
    std::string err;
    if (!parsePackSpecJs(snap.schema, specVal, spec, err)) {
        return ev::throwTypeError("packDirtyToKernelBuffer: " + err);
    }
    spec.layout = PackLayout::AoS;
    size_t stride = 0;
    const size_t reqBytes = computePackedBytes(spec, snap.rowCount(), &stride);
    if (kb->bytes() < reqBytes) {
        return ev::throwRangeError("packDirtyToKernelBuffer: KernelBuffer smaller than required bytes");
    }
    if (kb->residency() == brokernel::api::BufferResidency::Host && kb->hostDataForCpu()) {
        PackResult r = packDirtyChunksInto(snap, sinceVer, spec, kb->hostDataForCpu(), kb->bytes());
        if (!r.ok) return ev::throwError("packDirtyToKernelBuffer: " + r.error);
        return packResultToJs(r);
    }

    // GPU residency: pack each dirty chunk into a small staging scratch and upload only its slice.
    std::vector<uint8_t> stage(reqBytes, 0);
    PackResult r = packDirtyChunksInto(snap, sinceVer, spec, stage.data(), stage.size());
    if (!r.ok) return ev::throwError("packDirtyToKernelBuffer: " + r.error);
    size_t rowOff = 0;
    for (const auto& fc : snap.chunks) {
        if (fc.aliveCount == 0) continue;
        if (fc.dirtyVersion > sinceVer) {
            const size_t byteOff = rowOff * stride;
            const size_t byteLen = static_cast<size_t>(fc.aliveCount) * stride;
            if (byteLen > 0 && !kb->write(byteOff, stage.data() + byteOff, byteLen, &err)) {
                return ev::throwError("packDirtyToKernelBuffer: " + err);
            }
        }
        rowOff += fc.aliveCount;
    }
    return packResultToJs(r);
}

Value runPackChunkToKernelBuffer(const TableSnapshot& snap, size_t chunkIdx, size_t dstRowOffset,
                                 Value specVal, Value kbVal) {
    auto kb = brokernel::api::bufferOf(kbVal);
    if (!kb) return ev::throwTypeError("packChunkToKernelBuffer: expects KernelBuffer target");
    if (chunkIdx >= snap.chunks.size()) {
        return ev::throwRangeError("packChunkToKernelBuffer: chunkIdx out of bounds");
    }
    PackSpec spec;
    std::string err;
    if (!parsePackSpecJs(snap.schema, specVal, spec, err)) {
        return ev::throwTypeError("packChunkToKernelBuffer: " + err);
    }
    spec.layout = PackLayout::AoS;
    size_t stride = 0;
    const auto& fc = snap.chunks[chunkIdx];
    const size_t chunkBytes = computePackedBytes(spec, fc.aliveCount, &stride);
    const size_t byteOff = dstRowOffset * stride;
    if (byteOff > kb->bytes() || chunkBytes > kb->bytes() - byteOff) {
        return ev::throwRangeError("packChunkToKernelBuffer: destination slice exceeds KernelBuffer size");
    }
    if (fc.aliveCount == 0) {
        PackResult empty;
        empty.strideBytes = stride;
        return packResultToJs(empty);
    }
    if (kb->residency() == brokernel::api::BufferResidency::Host && kb->hostDataForCpu()) {
        uint8_t* dst = static_cast<uint8_t*>(kb->hostDataForCpu()) + byteOff;
        PackResult r = packChunkInto(snap, chunkIdx, spec, dst, chunkBytes);
        if (!r.ok) return ev::throwError("packChunkToKernelBuffer: " + r.error);
        return packResultToJs(r);
    }
    std::vector<uint8_t> stage(chunkBytes, 0);
    PackResult r = packChunkInto(snap, chunkIdx, spec, stage.data(), stage.size());
    if (!r.ok) return ev::throwError("packChunkToKernelBuffer: " + r.error);
    if (r.bytesWritten > 0 && !kb->write(byteOff, stage.data(), r.bytesWritten, &err)) {
        return ev::throwError("packChunkToKernelBuffer: " + err);
    }
    return packResultToJs(r);
}

Value bytesVecToUint8(const std::vector<uint8_t>& bytes) {
    Value arr = ev::createTypedArray(ev::elements::Uint8, static_cast<uint32_t>(bytes.size()));
    if (!bytes.empty()) {
        if (auto ta = ev::typedArrayInfo(arr); ta && ta.data && ta.byteLength >= bytes.size()) {
            std::memcpy(ta.data, bytes.data(), bytes.size());
        }
    }
    return arr;
}

bool parseSchemaObj(Value arg, Schema& outSchema, std::string& err) {
    if (!ev::isObject(arg)) { err = "schema must be object"; return false; }
    ev::Persistent root(arg);
    auto gObj = ev::globalValue("Object");
    ev::Persistent keysFn(ev::getProperty(gObj.value, "keys"));
    Value argV = root.get();
    ev::CallResult keysRes = ev::call(keysFn.get(), ev::undefined(), std::span<const Value>(&argV, 1));
    if (keysRes.thrown || !ev::isObject(keysRes.value)) { err = "invalid schema keys"; return false; }
    ev::Persistent arr(keysRes.value);
    const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length"))));
    for (uint32_t i = 0; i < n; ++i) {
        std::string name = ev::toUtf8(ev::getElement(arr.get(), i));
        std::string typeStr = ev::toUtf8(ev::getProperty(root.get(), name));
        ColType ct{};
        if (name.empty() || !parseColType(typeStr, ct)) {
            err = "invalid schema entry '" + name + "'";
            return false;
        }
        outSchema.addColumn(std::move(name), ct);
    }
    return !outSchema.columns.empty();
}

void decorateStreamProto(ev::ObjectBuilder& proto) {
    proto.def("pushRow", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = streamOf(thisVal);
        if (!h || !h->stream || !hasArg(args, 0) || !ev::isObject(args[0])) return ev::fromBool(false);
        const auto& schema = h->stream->schema();
        const size_t nCols = schema.columns.size();
        std::vector<ScalarValue> row(nCols, ScalarValue::makeNull());
        ev::Persistent arg(args[0]);
        if (isJsArray(arg.get())) {
            const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(arg.get(), "length"))));
            for (size_t c = 0; c < nCols && c < n; ++c) {
                row[c] = jsValueToScalar(ev::getElement(arg.get(), static_cast<uint32_t>(c)),
                                         schema.columns[c].type);
            }
        } else {
            for (size_t c = 0; c < nCols; ++c) {
                Value v = ev::getProperty(arg.get(), schema.columns[c].name);
                if (!v.isUndefined()) row[c] = jsValueToScalar(v, schema.columns[c].type);
            }
        }
        return ev::fromBool(h->stream->pushRow(row));
    });

    proto.def("pushTypedBatch", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = streamOf(thisVal);
        if (!h || !h->stream || args.size() < 2 || !ev::isObject(args[1])) {
            return ev::throwTypeError("Stream.pushTypedBatch: expects (count, { col: TypedArray })");
        }
        const uint32_t count = static_cast<uint32_t>(std::max(0.0, ev::toDouble(args[0])));
        const auto& schema = h->stream->schema();
        const size_t nCols = schema.columns.size();
        ev::Persistent mapObj(args[1]);
        std::vector<ev::Persistent> pins;
        pins.reserve(nCols);
        for (size_t c = 0; c < nCols; ++c) {
            pins.emplace_back(ev::getProperty(mapObj.get(), schema.columns[c].name));
        }
        std::vector<const void*> ptrs(nCols, nullptr);
        for (size_t c = 0; c < nCols; ++c) {
            if (!pins[c].get().isUndefined() && !pins[c].get().isNull()) {
                if (auto ta = ev::typedArrayInfo(pins[c].get()); ta && ta.data && ta.elementCount >= count) {
                    ptrs[c] = ta.data;
                }
            }
        }
        return ev::fromDouble(static_cast<double>(h->stream->pushTypedBatch(count, ptrs.data())));
    });

    proto.def("flush", 0, [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = streamOf(thisVal);
        if (h && h->stream) h->stream->flush();
        return ev::undefined();
    });

    proto.def("drain", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = streamOf(thisVal);
        auto tbl = hasArg(args, 0) ? hostMutableTableOf(args[0]) : nullptr;
        if (!h || !h->stream || !tbl) return ev::throwTypeError("Stream.drain: expects mutable Table");
        return ev::fromDouble(static_cast<double>(h->stream->drain(*tbl)));
    });

    proto.def("drainAndSnapshot", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto* h = streamOf(thisVal);
        auto tbl = hasArg(args, 0) ? hostMutableTableOf(args[0]) : nullptr;
        if (!h || !h->stream || !tbl) {
            return ev::throwTypeError("Stream.drainAndSnapshot: expects mutable Table");
        }
        auto snap = h->stream->drainAndSnapshot(*tbl);
        return snap ? wrapHostTableSnapshot(std::move(snap)) : ev::null();
    });

    proto.def("stats", 0, [](Value thisVal, std::span<const Value>) -> Value {
        auto* h = streamOf(thisVal);
        if (!h || !h->stream) return ev::null();
        StreamStats s = h->stream->stats();
        ObjectBuilder ob;
        ob.set("rowsPushed", ev::fromDouble(static_cast<double>(s.rowsPushed)));
        ob.set("rowsPublished", ev::fromDouble(static_cast<double>(s.rowsPublished)));
        ob.set("chunksPublished", ev::fromDouble(static_cast<double>(s.chunksPublished)));
        ob.set("chunksEvicted", ev::fromDouble(static_cast<double>(s.chunksEvicted)));
        ob.set("droppedRows", ev::fromDouble(static_cast<double>(s.droppedRows)));
        ob.set("pendingChunks", ev::fromDouble(static_cast<double>(s.pendingChunks)));
        return ob.get();
    });
}

void ensureStreamClassInstalled() {
    if (!g_streamClass.installed()) {
        g_streamClass.install("TableStream", 0, nullptr, decorateStreamProto, /*global=*/false);
    }
}

}  // namespace

void attachTableStreamArrowProto(ev::ObjectBuilder& proto) {
    proto.def("evictOldestChunks", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.evictOldestChunks: invalid receiver");
        const size_t cnt = hasArg(args, 0) ? static_cast<size_t>(std::max(0.0, ev::toDouble(args[0]))) : 1;
        return ev::fromDouble(static_cast<double>(tbl->evictOldestChunks(cnt)));
    });

    proto.def("appendZeroCopyChunk", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl || args.size() < 2 || !ev::isObject(args[1])) {
            return ev::throwTypeError("Table.appendZeroCopyChunk: expects (rowCount, { col: TypedArray })");
        }
        const uint32_t rowCount = static_cast<uint32_t>(std::max(0.0, ev::toDouble(args[0])));
        const auto& cols = tbl->schema().columns;
        const size_t nCols = cols.size();
        ev::Persistent colObj(args[1]);
        std::vector<ev::Persistent> taVals;
        taVals.reserve(nCols);
        for (size_t c = 0; c < nCols; ++c) {
            taVals.emplace_back(ev::getProperty(colObj.get(), cols[c].name));
        }

        std::vector<Table::ZeroCopyColumnRef> refs(nCols);
        for (size_t c = 0; c < nCols; ++c) {
            if (cols[c].type == ColType::String) {
                return ev::throwTypeError("Table.appendZeroCopyChunk: string columns unsupported");
            }
            ev::ExternalBytes eb = ev::externalizeArrayBuffer(taVals[c].get());
            if (!eb) {
                return ev::throwTypeError("Table.appendZeroCopyChunk: column '" + cols[c].name +
                                          "' must be a non-detached TypedArray");
            }
            std::shared_ptr<void> owner(eb.store, [](void* st) {
                if (st) ev::releaseExternalStore(st);
            });
            refs[c].fixedData = eb.data;
            refs[c].fixedBytes = eb.byteLength;
            refs[c].owner = std::move(owner);
        }
        std::string err;
        if (!tbl->appendZeroCopyChunk(rowCount, refs, &err)) {
            return ev::throwError("Table.appendZeroCopyChunk: " + err);
        }
        return ev::fromBool(true);
    });

    proto.def("restoreRow", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl || args.size() < 2 || !ev::isObject(args[0]) || !ev::isObject(args[1])) {
            return ev::throwTypeError("Table.restoreRow: expects ({ chunkIdx, rowIdx }, rowObjOrArr)");
        }
        RowLoc loc{};
        loc.chunkIdx = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(args[0], "chunkIdx"))));
        loc.rowIdx = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(args[0], "rowIdx"))));
        const auto& schema = tbl->schema();
        const size_t nCols = schema.columns.size();
        std::vector<ScalarValue> vals(nCols, ScalarValue::makeNull());
        ev::Persistent rowObj(args[1]);
        if (isJsArray(rowObj.get())) {
            const uint32_t len = static_cast<uint32_t>(
                std::max(0.0, ev::toDouble(ev::getProperty(rowObj.get(), "length"))));
            for (size_t c = 0; c < nCols && c < len; ++c) {
                vals[c] = jsValueToScalar(ev::getElement(rowObj.get(), static_cast<uint32_t>(c)),
                                          schema.columns[c].type);
            }
        } else {
            for (size_t c = 0; c < nCols; ++c) {
                Value cv = ev::getProperty(rowObj.get(), schema.columns[c].name);
                if (!cv.isUndefined()) vals[c] = jsValueToScalar(cv, schema.columns[c].type);
            }
        }
        return ev::fromBool(tbl->restoreRow(loc, vals));
    });

    proto.def("packInto", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl || args.size() < 2) {
            return ev::throwTypeError("Table.packInto: expects (targetTypedArray, packSpec)");
        }
        return runPackIntoTypedArray(*tbl->snapshot(), args[0], args[1], false, 0);
    });

    proto.def("packDirtyInto", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl || args.size() < 3) {
            return ev::throwTypeError("Table.packDirtyInto: expects (targetTypedArray, sinceVersion, packSpec)");
        }
        const uint64_t since = static_cast<uint64_t>(std::max(0.0, ev::toDouble(args[1])));
        return runPackIntoTypedArray(*tbl->snapshot(), args[0], args[2], true, since);
    });

    proto.def("packDirtyToKernelBuffer", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl || args.size() < 3) {
            return ev::throwTypeError("Table.packDirtyToKernelBuffer: expects (sinceVersion, packSpec, targetKb)");
        }
        const uint64_t since = static_cast<uint64_t>(std::max(0.0, ev::toDouble(args[0])));
        return runPackDirtyToKernelBuffer(*tbl->snapshot(), since, args[1], args[2]);
    });

    proto.def("packChunkToKernelBuffer", 4, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl || args.size() < 4) {
            return ev::throwTypeError("Table.packChunkToKernelBuffer: expects (chunkIdx, dstRowOffset, packSpec, targetKb)");
        }
        const size_t ci = static_cast<size_t>(std::max(0.0, ev::toDouble(args[0])));
        const size_t dstRow = static_cast<size_t>(std::max(0.0, ev::toDouble(args[1])));
        return runPackChunkToKernelBuffer(*tbl->snapshot(), ci, dstRow, args[2], args[3]);
    });

    proto.def("toArrowIpc", 0, [](Value thisVal, std::span<const Value>) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.toArrowIpc: invalid receiver");
        std::vector<uint8_t> bytes;
        std::string err;
        if (!serializeArrowIpcStream(*tbl->snapshot(), bytes, &err)) {
            return ev::throwError("Table.toArrowIpc: " + err);
        }
        return bytesVecToUint8(bytes);
    });

    proto.def("saveArrowIpc", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = hostMutableTableOf(thisVal);
        if (!tbl || !hasArg(args, 0) || !ev::isString(args[0])) {
            return ev::throwTypeError("Table.saveArrowIpc: expects path string");
        }
        std::string resolved = util::resolveAssetWritePath(ev::toUtf8(args[0]));
        requirePathAccess(resolved, true);
        std::string err;
        if (!saveArrowIpcFile(*tbl->snapshot(), resolved, &err)) {
            return ev::throwError("Table.saveArrowIpc: " + err);
        }
        return ev::fromBool(true);
    });
}

void attachSnapshotStreamArrowProto(ev::ObjectBuilder& proto) {
    proto.def("packInto", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = hostTableSnapshotOf(thisVal);
        if (!snap || args.size() < 2) {
            return ev::throwTypeError("TableSnapshot.packInto: expects (targetTypedArray, packSpec)");
        }
        return runPackIntoTypedArray(*snap, args[0], args[1], false, 0);
    });

    proto.def("packDirtyToKernelBuffer", 3, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = hostTableSnapshotOf(thisVal);
        if (!snap || args.size() < 3) {
            return ev::throwTypeError("TableSnapshot.packDirtyToKernelBuffer: expects (sinceVersion, packSpec, targetKb)");
        }
        const uint64_t since = static_cast<uint64_t>(std::max(0.0, ev::toDouble(args[0])));
        return runPackDirtyToKernelBuffer(*snap, since, args[1], args[2]);
    });

    proto.def("packChunkToKernelBuffer", 4, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = hostTableSnapshotOf(thisVal);
        if (!snap || args.size() < 4) {
            return ev::throwTypeError("TableSnapshot.packChunkToKernelBuffer: expects (chunkIdx, dstRowOffset, packSpec, targetKb)");
        }
        const size_t ci = static_cast<size_t>(std::max(0.0, ev::toDouble(args[0])));
        const size_t dstRow = static_cast<size_t>(std::max(0.0, ev::toDouble(args[1])));
        return runPackChunkToKernelBuffer(*snap, ci, dstRow, args[2], args[3]);
    });

    proto.def("toArrowIpc", 0, [](Value thisVal, std::span<const Value>) -> Value {
        auto snap = hostTableSnapshotOf(thisVal);
        if (!snap) return ev::throwTypeError("TableSnapshot.toArrowIpc: invalid receiver");
        std::vector<uint8_t> bytes;
        std::string err;
        if (!serializeArrowIpcStream(*snap, bytes, &err)) {
            return ev::throwError("TableSnapshot.toArrowIpc: " + err);
        }
        return bytesVecToUint8(bytes);
    });

    proto.def("saveArrowIpc", 1, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = hostTableSnapshotOf(thisVal);
        if (!snap || !hasArg(args, 0) || !ev::isString(args[0])) {
            return ev::throwTypeError("TableSnapshot.saveArrowIpc: expects path string");
        }
        std::string resolved = util::resolveAssetWritePath(ev::toUtf8(args[0]));
        requirePathAccess(resolved, true);
        std::string err;
        if (!saveArrowIpcFile(*snap, resolved, &err)) {
            return ev::throwError("TableSnapshot.saveArrowIpc: " + err);
        }
        return ev::fromBool(true);
    });
}

void populateTableStreamArrowNamespace(ev::ObjectBuilder& ns) {
    ensureStreamClassInstalled();

    ns.def("createStream", 2, [](Value, std::span<const Value> args) -> Value {
        Schema schema;
        std::string err;
        if (!hasArg(args, 0) || !parseSchemaObj(args[0], schema, err)) {
            return ev::throwTypeError("bro.table.createStream: " + err);
        }
        StreamOptions opts;
        if (hasArg(args, 1) && ev::isObject(args[1])) {
            ev::Persistent o(args[1]);
            Value mc = ev::getProperty(o.get(), "maxChunks");
            if (mc.isNumber()) opts.maxChunks = static_cast<size_t>(std::max(0.0, mc.asNumber()));
            Value mp = ev::getProperty(o.get(), "maxPendingChunks");
            if (mp.isNumber()) opts.maxPendingChunks = static_cast<size_t>(std::max(1.0, mp.asNumber()));
            Value dr = ev::getProperty(o.get(), "dropOnOverflow");
            if (!dr.isUndefined()) opts.dropOnOverflow = ev::toBool(dr);
        }
        auto h = std::make_unique<HostStreamHandle>();
        h->stream = std::make_unique<StreamIngestor>(std::move(schema), opts);
        return g_streamClass.make(
            h.release(), [](void* p) { delete static_cast<HostStreamHandle*>(p); }, ev::Finalize::Deferred);
    });

    ns.def("fromArrowIpc", 1, [](Value, std::span<const Value> args) -> Value {
        if (!hasArg(args, 0)) return ev::throwTypeError("bro.table.fromArrowIpc: expects Uint8Array");
        auto ta = ev::typedArrayInfo(args[0]);
        if (!ta || !ta.data) return ev::throwTypeError("bro.table.fromArrowIpc: expects TypedArray");
        std::vector<uint8_t> copy(ta.data, ta.data + ta.byteLength);
        std::shared_ptr<Table> tbl;
        std::string err;
        if (!deserializeArrowIpcStream(copy.data(), copy.size(), tbl, &err)) {
            return ev::throwError("bro.table.fromArrowIpc: " + err);
        }
        return wrapHostTable(std::move(tbl));
    });

    ns.def("loadArrowIpc", 1, [](Value, std::span<const Value> args) -> Value {
        if (!hasArg(args, 0) || !ev::isString(args[0])) {
            return ev::throwTypeError("bro.table.loadArrowIpc: path must be string");
        }
        std::string resolved = readableAssetPath(ev::toUtf8(args[0]));
        std::string err;
        auto tbl = loadArrowIpcFile(resolved, &err);
        if (!tbl) return ev::throwError("bro.table.loadArrowIpc: " + err);
        return wrapHostTable(std::move(tbl));
    });

    ns.def("mmapArrowIpc", 1, [](Value, std::span<const Value> args) -> Value {
        if (!hasArg(args, 0) || !ev::isString(args[0])) {
            return ev::throwTypeError("bro.table.mmapArrowIpc: path must be string");
        }
        std::string resolved = readableAssetPath(ev::toUtf8(args[0]));
        std::string err;
        auto snap = mmapArrowIpcFile(resolved, &err);
        if (!snap) return ev::throwError("bro.table.mmapArrowIpc: " + err);
        return wrapHostTableSnapshot(std::move(snap));
    });
}

}  // namespace bro::bronze_host
