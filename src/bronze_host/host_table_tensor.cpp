// bro.table's tensors: Table / TableSnapshot toTensor and bro.table.fromTensor,
// columns to a brotensor GpuTensor and back.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_table_ecs.h"
#include "bronze_host/host_values.h"
#include <brotable/api.h>
#include <brotable/table.h>

#include <brotensor/api.h>
#include <brotensor/kernel_interop.h>
#include <brotensor/runtime.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

using namespace brotable;

bool parseTensorDtypeString(const std::string& s, brotensor::Dtype& out) {
    if (s == "f32" || s == "fp32" || s == "float32") { out = brotensor::Dtype::FP32; return true; }
    if (s == "f64" || s == "fp64" || s == "float64") { out = brotensor::Dtype::F64; return true; }
    if (s == "i32" || s == "int32") { out = brotensor::Dtype::INT32; return true; }
    if (s == "i8" || s == "int8" || s == "bool") { out = brotensor::Dtype::INT8; return true; }
    return false;
}

bool parseTensorDeviceString(const std::string& s, brotensor::Device& out) {
    if (s == "cpu") { out = brotensor::Device::CPU; return true; }
    if (s == "vulkan" || s == "vk") { out = brotensor::Device::vulkan(0); return true; }
    if (s == "cuda") { out = brotensor::Device::cuda(0); return true; }
    if (s == "metal") { out = brotensor::Device::metal(0); return true; }
    return false;
}

double scalarToDoubleVal(const ScalarValue& sv) {
    if (colTypeIsFloat(sv.type)) return sv.f64;
    if (colTypeIsUnsignedInt(sv.type)) return static_cast<double>(sv.u64);
    return static_cast<double>(sv.i64);
}

int64_t scalarToI64Val(const ScalarValue& sv) {
    if (colTypeIsFloat(sv.type)) return static_cast<int64_t>(sv.f64);
    if (colTypeIsUnsignedInt(sv.type)) return static_cast<int64_t>(sv.u64);
    return sv.i64;
}

}  // namespace

Value exportSnapshotToTensor(const TableSnapshot& snap, Value colsArg, Value optsArg) {
    using namespace brotable;
    std::vector<size_t> colIndices;
    if (hostIsArray(colsArg)) {
        ev::Persistent arr(colsArg);
        const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(arr.get(), "length")));
        colIndices.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            int idx = brotable::api::resolveColumnArg(snap.schema, ev::getElement(arr.get(), i));
            if (idx < 0) return ev::throwRangeError("toTensor: invalid column in array");
            colIndices.push_back(static_cast<size_t>(idx));
        }
    } else if (!colsArg.isUndefined() && !colsArg.isNull()) {
        int idx = brotable::api::resolveColumnArg(snap.schema, colsArg);
        if (idx < 0) return ev::throwRangeError("toTensor: invalid column");
        colIndices.push_back(static_cast<size_t>(idx));
    } else {
        return ev::throwTypeError("toTensor: expects column name/index or array of columns");
    }

    if (colIndices.empty()) return ev::throwTypeError("toTensor: empty column list");
    for (size_t c : colIndices) {
        if (snap.schema.columns[c].type == ColType::String) {
            return ev::throwTypeError("toTensor: cannot export string column '" +
                                      snap.schema.columns[c].name + "'");
        }
    }

    bool allF64 = true;
    bool allI32 = true;
    bool allBool = true;
    for (size_t c : colIndices) {
        ColType ct = snap.schema.columns[c].type;
        if (ct != ColType::F64) allF64 = false;
        if (ct != ColType::I32) allI32 = false;
        if (ct != ColType::Bool) allBool = false;
    }

    brotensor::Dtype dt = brotensor::Dtype::FP32;
    if (allF64) dt = brotensor::Dtype::F64;
    else if (allI32) dt = brotensor::Dtype::INT32;
    else if (allBool) dt = brotensor::Dtype::INT8;

    brotensor::Device dev = brotensor::default_device();
    Value outTargetVal = ev::undefined();
    brotensor::Tensor* outTarget = nullptr;
    if (ev::isObject(optsArg)) {
        ev::Persistent o(optsArg);
        Value dVal = ev::getProperty(o.get(), "dtype");
        if (ev::isString(dVal) && !parseTensorDtypeString(ev::toUtf8(dVal), dt)) {
            return ev::throwTypeError("toTensor: unsupported dtype '" + ev::toUtf8(dVal) + "'");
        }
        Value devVal = ev::getProperty(o.get(), "device");
        if (ev::isString(devVal) && !parseTensorDeviceString(ev::toUtf8(devVal), dev)) {
            return ev::throwTypeError("toTensor: unsupported device '" + ev::toUtf8(devVal) + "'");
        }
        Value outV = ev::getProperty(o.get(), "out");
        if (!ev::isUndefined(outV) && !ev::isNull(outV)) {
            outTarget = brotensor::api::getTensorFromHandle(outV);
            if (outTarget) {
                outTargetVal = outV;
            } else if (ev::isObject(outV)) {
                Value innerT = ev::getProperty(outV, "tensor");
                outTarget = brotensor::api::getTensorFromHandle(innerT);
                if (outTarget) outTargetVal = innerT;
            }
            if (!outTarget) {
                return ev::throwTypeError("toTensor: opts.out must be a GpuTensor or SharedBuffer");
            }
        }
    }

    const int rows = static_cast<int>(snap.rowCount());
    const int cols = static_cast<int>(colIndices.size());
    ensureTensorApi();
    if (outTarget) {
        if (outTarget->rows < rows || outTarget->cols != cols || outTarget->dtype != dt) {
            return ev::throwRangeError("toTensor: opts.out shape or dtype mismatch");
        }
        if (rows == 0) return outTargetVal;
    } else if (rows == 0) {
        return brotensor::api::createGpuTensorValue(brotensor::Tensor::empty_on(dev, 0, cols, dt));
    }

    const size_t numel = static_cast<size_t>(rows) * static_cast<size_t>(cols);
    const size_t elemSize = static_cast<size_t>(brotensor::dtype_size_bytes(dt));
    std::vector<uint8_t> raw(numel * elemSize);

    if (dt == brotensor::Dtype::FP32) {
        brotable::packSnapshotColumnsF32(snap, colIndices, reinterpret_cast<float*>(raw.data()),
                                         static_cast<size_t>(rows));
    } else if (dt == brotensor::Dtype::INT32) {
        brotable::packSnapshotColumnsI32(snap, colIndices, reinterpret_cast<int32_t*>(raw.data()),
                                         static_cast<size_t>(rows));
    } else {
        auto writeElem = [&](size_t flatIdx, const ScalarValue& sv) {
            uint8_t* dst = raw.data() + flatIdx * elemSize;
            if (dt == brotensor::Dtype::F64) {
                double v = scalarToDoubleVal(sv);
                std::memcpy(dst, &v, sizeof(double));
            } else {
                int8_t v = static_cast<int8_t>(scalarToI64Val(sv));
                std::memcpy(dst, &v, sizeof(int8_t));
            }
        };
        size_t rowOut = 0;
        for (uint32_t ci = 0; ci < snap.chunks.size(); ++ci) {
            const auto& fc = snap.chunks[ci];
            for (uint32_t r = 0; r < fc.rowCount; ++r) {
                if (!fc.isAlive(r)) continue;
                for (size_t k = 0; k < colIndices.size(); ++k) {
                    ScalarValue sv = fc.columns[colIndices[k]]->readCell(r, nullptr);
                    writeElem(rowOut * static_cast<size_t>(cols) + k, sv);
                }
                ++rowOut;
            }
        }
    }

    try {
        if (outTarget) {
            outTarget->copy_from_host_raw(raw.data(), raw.size());
            return outTargetVal;
        }
        brotensor::Tensor t =
            brotensor::Tensor::from_raw_bytes_on(dev, raw.data(), rows, cols, dt, raw.size());
        return brotensor::api::createGpuTensorValue(std::move(t));
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("toTensor: ") + ex.what());
    }
}

namespace {

void tableTensorMembers(ev::ObjectBuilder& proto) {
    proto.def("toTensor", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto tbl = brotable::api::tableOf(thisVal);
        if (!tbl) return ev::throwTypeError("Table.toTensor: invalid receiver");
        return exportSnapshotToTensor(*tbl->snapshot(), argAt(args, 0), argAt(args, 1));
    });
    attachTableEcsMembers(proto);
}

void snapshotTensorMembers(ev::ObjectBuilder& proto) {
    proto.def("toTensor", 2, [](Value thisVal, std::span<const Value> args) -> Value {
        auto snap = brotable::api::snapshotOf(thisVal);
        if (!snap) return ev::throwTypeError("TableSnapshot.toTensor: invalid receiver");
        return exportSnapshotToTensor(*snap, argAt(args, 0), argAt(args, 1));
    });
    attachSnapshotEcsMembers(proto);
}

void namespaceTensorMembers(ev::ObjectBuilder& ns) {
    ns.def("fromTensor", 2, [](Value, std::span<const Value> args) -> Value {
        if (!hasArg(args, 0)) {
            return ev::throwTypeError("bro.table.fromTensor: expects (tensor, colNamesOrSchema?)");
        }
        brotensor::Tensor* t = brotensor::api::getTensorFromHandle(args[0]);
        if (!t) return ev::throwTypeError("bro.table.fromTensor: expected GpuTensor");

        const int rows = std::max(0, t->rows);
        const int cols = std::max(1, t->cols);
        ColType defaultCt = ColType::F32;
        if (t->dtype == brotensor::Dtype::FP32) defaultCt = ColType::F32;
        else if (t->dtype == brotensor::Dtype::F64) defaultCt = ColType::F64;
        else if (t->dtype == brotensor::Dtype::INT32) defaultCt = ColType::I32;
        else if (t->dtype == brotensor::Dtype::INT8) defaultCt = ColType::I32;
        else return ev::throwTypeError("bro.table.fromTensor: unsupported tensor dtype");

        std::vector<ColumnDef> defs(static_cast<size_t>(cols));
        for (int c = 0; c < cols; ++c) {
            defs[static_cast<size_t>(c)] = ColumnDef{"c" + std::to_string(c), defaultCt};
        }

        if (hasArg(args, 1) && hostIsArray(args[1])) {
            ev::Persistent arr(args[1]);
            const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(arr.get(), "length")));
            for (uint32_t c = 0; c < std::min<uint32_t>(n, static_cast<uint32_t>(cols)); ++c) {
                defs[c].name = ev::toUtf8(ev::getElement(arr.get(), c));
            }
        } else if (hasArg(args, 1) && ev::isObject(args[1])) {
            ev::Persistent obj(args[1]);
            auto gObj = ev::globalValue("Object");
            if (gObj.found) {
                ev::Persistent keysFn(ev::getProperty(gObj.value, "keys"));
                Value arg = obj.get();
                ev::CallResult kr = ev::call(keysFn.get(), ev::undefined(), std::span<const Value>(&arg, 1));
                if (!kr.thrown && ev::isObject(kr.value)) {
                    ev::Persistent keysArr(kr.value);
                    const uint32_t n =
                        static_cast<uint32_t>(ev::toDouble(ev::getProperty(keysArr.get(), "length")));
                    for (uint32_t c = 0; c < std::min<uint32_t>(n, static_cast<uint32_t>(cols)); ++c) {
                        std::string name = ev::toUtf8(ev::getElement(keysArr.get(), c));
                        std::string typeStr = ev::toUtf8(ev::getProperty(obj.get(), name));
                        ColType ct = defaultCt;
                        if (parseColType(typeStr, ct)) defs[c].type = ct;
                        defs[c].name = std::move(name);
                    }
                }
            }
        } else if (hasArg(args, 1) && ev::isString(args[1]) && cols == 1) {
            defs[0].name = ev::toUtf8(args[1]);
        }

        const size_t nbytes = t->bytes();
        std::vector<uint8_t> raw(nbytes);
        std::string err;
        if (nbytes > 0 && !brotensor::interop::copy_bytes_from_tensor(*t, raw.data(), nbytes, &err)) {
            return ev::throwError("bro.table.fromTensor: " + err);
        }

        auto tbl = std::make_shared<Table>(defs);
        if (rows == 0) return brotable::api::wrapTable(std::move(tbl));

        if (t->dtype == brotensor::Dtype::INT8) {
            const int8_t* src = reinterpret_cast<const int8_t*>(raw.data());
            std::vector<int32_t> i32Cols;
            std::vector<uint8_t> boolCols;
            std::vector<const void*> ptrs(static_cast<size_t>(cols), nullptr);
            bool anyBool = false;
            for (const auto& d : defs) {
                if (d.type == ColType::Bool) anyBool = true;
            }
            i32Cols.resize(static_cast<size_t>(rows) * static_cast<size_t>(cols));
            if (anyBool) boolCols.resize(static_cast<size_t>(rows) * static_cast<size_t>(cols));
            for (int r = 0; r < rows; ++r) {
                for (int c = 0; c < cols; ++c) {
                    const int8_t v = src[static_cast<size_t>(r) * cols + c];
                    const size_t off = static_cast<size_t>(c) * rows + r;
                    if (defs[static_cast<size_t>(c)].type == ColType::Bool) boolCols[off] = (v != 0) ? 1 : 0;
                    else i32Cols[off] = static_cast<int32_t>(v);
                }
            }
            for (int c = 0; c < cols; ++c) {
                ptrs[static_cast<size_t>(c)] =
                    (defs[static_cast<size_t>(c)].type == ColType::Bool)
                        ? static_cast<const void*>(boolCols.data() + static_cast<size_t>(c) * rows)
                        : static_cast<const void*>(i32Cols.data() + static_cast<size_t>(c) * rows);
            }
            tbl->appendTypedBatch(static_cast<uint32_t>(rows), ptrs.data());
            return brotable::api::wrapTable(std::move(tbl));
        }

        const size_t elemBytes = static_cast<size_t>(brotensor::dtype_size_bytes(t->dtype));
        if (cols == 1) {
            const void* ptrs[1] = {raw.data()};
            tbl->appendTypedBatch(static_cast<uint32_t>(rows), ptrs);
            return brotable::api::wrapTable(std::move(tbl));
        }

        std::vector<uint8_t> colMajor(static_cast<size_t>(rows) * static_cast<size_t>(cols) * elemBytes);
        std::vector<const void*> ptrs(static_cast<size_t>(cols), nullptr);
        for (int c = 0; c < cols; ++c) {
            uint8_t* dst = colMajor.data() + static_cast<size_t>(c) * rows * elemBytes;
            ptrs[static_cast<size_t>(c)] = dst;
            for (int r = 0; r < rows; ++r) {
                const uint8_t* s = raw.data() + (static_cast<size_t>(r) * cols + c) * elemBytes;
                std::memcpy(dst + static_cast<size_t>(r) * elemBytes, s, elemBytes);
            }
        }
        tbl->appendTypedBatch(static_cast<uint32_t>(rows), ptrs.data());
        return brotable::api::wrapTable(std::move(tbl));
    });
}

}  // namespace

// bro.table's tensor members, added to brotable's api (brotable::api::Extension):
// brotable knows nothing of brotensor, so bro, which has both, joins them.
void addTableTensorExtension() {
    brotable::api::Extension ext;
    ext.table = &tableTensorMembers;
    ext.snapshot = &snapshotTensorMembers;
    ext.ns = &namespaceTensorMembers;
    ext.timeline = &attachTimelineEcsMembers;
    brotable::api::addExtension(ext);
}

}  // namespace bro::bronze_host
