// Bridges between `bro.dynamics`, `bro.kernel` (@cpu field samplers & KernelBuffers),
// and `bro.scene` (InstancedMeshNode).

#include "bronze_host/native_dynamics_internal.h"
#include "bronze_host/native_scene_internal.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"

#include <brokernel/api.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

namespace {

using bro::dynamics::FieldDesc;
using bro::dynamics::FieldDomain;
using bro::dynamics::FieldSampler;
using bro::dynamics::InstanceFormat;
using bro::dynamics::InstanceShape;
using bro::dynamics::World;

class KernelFieldSamplerAdapter final : public FieldSampler {
public:
    explicit KernelFieldSamplerAdapter(std::shared_ptr<brokernel::api::CpuPointSampler> s)
        : sampler_(std::move(s)) {}

    double eval2(double x, double z) const noexcept override { return sampler_->eval2(x, z); }
    double eval3(double x, double y, double z) const noexcept override { return sampler_->eval3(x, y, z); }
    void evalBatch2(const double* xz, std::size_t count, double* out) const noexcept override {
        sampler_->evalBatch2(xz, count, out);
    }
    void evalBatch3(const double* xyz, std::size_t count, double* out) const noexcept override {
        sampler_->evalBatch3(xyz, count, out);
    }

private:
    std::shared_ptr<brokernel::api::CpuPointSampler> sampler_;
};

std::shared_ptr<const FieldSampler> parseFieldSampler(ev::Value obj, const char* what,
                                                      FieldDomain domain, bool required) {
    ev::Persistent op(obj);
    ev::Value kVal = ev::getProperty(op.get(), "kernel");
    if (ev::isUndefined(kVal) || ev::isNull(kVal)) {
        if (required) ev::throwTypeError(std::string("bro.dynamics: ") + what + ": kernel is required");
        return nullptr;
    }
    std::vector<ev::Value> argsVec;
    std::vector<ev::Persistent> argsPins;
    ev::Value argsVal = ev::getProperty(op.get(), "args");
    if (!ev::isUndefined(argsVal) && !ev::isNull(argsVal) && ev::isObject(argsVal)) {
        ev::Persistent ap(argsVal);
        const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(ap.get(), "length"))));
        argsPins.reserve(len);
        argsVec.reserve(len);
        for (uint32_t i = 0; i < len; ++i) {
            argsPins.emplace_back(ev::getElement(ap.get(), i));
            argsVec.push_back(argsPins.back().get());
        }
    }
    std::string err;
    auto sampler = brokernel::api::pointSamplerOf(kVal, argsVec, &err);
    if (!sampler) {
        ev::throwTypeError(std::string("bro.dynamics: ") + what + ": " + err);
    }
    const uint32_t wantArity = (domain == FieldDomain::Sphere) ? 3u : 2u;
    if (sampler->arity() != wantArity) {
        ev::throwRangeError(std::string("bro.dynamics: ") + what + ": domain '" +
                            (domain == FieldDomain::Sphere ? "sphere" : "plane") + "' expects " +
                            std::to_string(wantArity) + " unbound coordinate(s), got " +
                            std::to_string(sampler->arity()));
    }
    return std::make_shared<KernelFieldSamplerAdapter>(std::move(sampler));
}

FieldDomain parseDomain(ev::Value obj) {
    ev::Value v = ev::getProperty(obj, "domain");
    if (ev::isString(v) && ev::toUtf8(v) == "sphere") return FieldDomain::Sphere;
    return FieldDomain::Plane;
}

InstanceShape parseInstanceShape(ev::Value obj, const char* what, std::size_t& outStride) {
    ev::Value v = ev::getProperty(obj, "shape");
    const std::string s = ev::isString(v) ? ev::toUtf8(v) : "box";
    if (s == "box") { outStride = 10; return InstanceShape::Box; }
    if (s == "yawBox") { outStride = 7; return InstanceShape::YawBox; }
    if (s == "sphere") { outStride = 4; return InstanceShape::Sphere; }
    if (s == "capsule") { outStride = 7; return InstanceShape::Capsule; }
    ev::throwRangeError(std::string("bro.dynamics: ") + what + ": unknown shape '" + s + "'");
    return InstanceShape::Box;
}

std::vector<double> readDoubleRows(ev::Value dataVal, std::size_t stride, std::size_t& ioCount, const char* what) {
    std::vector<double> out;
    if (auto gbuf = brokernel::api::bufferOf(dataVal)) {
        if (gbuf->residency() == brokernel::api::BufferResidency::Gpu) {
            ev::throwTypeError(std::string("bro.dynamics: ") + what +
                               ": KernelBuffer must use 'host' or 'shared' residency");
        }
        std::string err;
        if (!gbuf->prepareForCpu(&err)) {
            ev::throwError(std::string("bro.dynamics: ") + what + ": " + err);
        }
        const std::size_t totalFloats = gbuf->bytes() / sizeof(float);
        const std::size_t maxRows = totalFloats / stride;
        const std::size_t n = (ioCount == 0 || ioCount > maxRows) ? maxRows : ioCount;
        ioCount = n;
        out.resize(n * stride);
        const auto* src = reinterpret_cast<const float*>(gbuf->hostDataForCpu());
        for (std::size_t i = 0; i < n * stride; ++i) out[i] = static_cast<double>(src[i]);
        return out;
    }
    if (ev::isTypedArray(dataVal)) {
        const auto info = ev::typedArrayInfo(dataVal);
        if (!info.data && info.elementCount > 0) {
            ev::throwTypeError(std::string("bro.dynamics: ") + what + ": invalid TypedArray");
        }
        const std::size_t maxRows = info.elementCount / stride;
        const std::size_t n = (ioCount == 0 || ioCount > maxRows) ? maxRows : ioCount;
        ioCount = n;
        out.resize(n * stride);
        if (info.elementKind == ev::elements::Float64) {
            const auto* src = reinterpret_cast<const double*>(info.data);
            std::memcpy(out.data(), src, n * stride * sizeof(double));
        } else if (info.elementKind == ev::elements::Float32) {
            const auto* src = reinterpret_cast<const float*>(info.data);
            for (std::size_t i = 0; i < n * stride; ++i) out[i] = static_cast<double>(src[i]);
        } else {
            ev::throwTypeError(std::string("bro.dynamics: ") + what + ": data must be Float32Array, Float64Array, or host/shared KernelBuffer");
        }
        return out;
    }
    if (ev::isObject(dataVal)) {
        ev::Persistent dp(dataVal);
        const std::size_t len = static_cast<std::size_t>(std::max(0.0, ev::toDouble(ev::getProperty(dp.get(), "length"))));
        const std::size_t maxRows = len / stride;
        const std::size_t n = (ioCount == 0 || ioCount > maxRows) ? maxRows : ioCount;
        ioCount = n;
        out.resize(n * stride);
        for (std::size_t i = 0; i < n * stride; ++i) {
            out[i] = ev::toDouble(ev::getElement(dp.get(), static_cast<uint32_t>(i)));
        }
        return out;
    }
    if (ioCount > 0) {
        ev::throwTypeError(std::string("bro.dynamics: ") + what + ": data is required");
    }
    return out;
}

scene::InstancedMeshNode* unwrapInstancedMesh(ev::Value target) {
    if (!ev::isObject(target)) return nullptr;
    auto* cell = static_cast<HostSceneNodeCell*>(ev::handleData(target));
    if (!cell || cell->tag != kHostSceneNodeTag) return nullptr;
    scene::SceneNode* n = cell->node();
    if (!n || n->type() != scene::SceneNode::Type::InstancedMesh) return nullptr;
    return static_cast<scene::InstancedMeshNode*>(n);
}

}  // namespace

int32_t HostDynamicsWorld::addKernelField(ev::Value o) {
    if (ev::isNull(o) || !ev::isObject(o)) {
        ev::throwTypeError("bro.dynamics: addKernelField takes an options object");
    }
    ev::Persistent op(o);
    World* w = worldOf(worldId);
    if (!w) return -1;

    FieldDesc d;
    d.domain = parseDomain(op.get());
    d.radius = readNumProp(op.get(), "radius", 0.0);
    d.cell = static_cast<float>(readNumProp(op.get(), "cell", 2.0));
    d.patchCells = readIntProp(op.get(), "patchCells", 16);
    d.maxPatches = readIntProp(op.get(), "maxPatches", 192);
    d.minHeight = static_cast<float>(readNumProp(op.get(), "minHeight", -1000.0));
    d.maxHeight = static_cast<float>(readNumProp(op.get(), "maxHeight", 20000.0));
    d.body.mass = 0.0f;
    d.body.friction = static_cast<float>(readNumProp(op.get(), "friction", 0.6));
    d.body.restitution = static_cast<float>(readNumProp(op.get(), "restitution", 0.0));
    d.body.layers = parseLayers(op.get());
    d.body.mask = parseMask(op.get());
    ev::Value matV = ev::getProperty(op.get(), "material");
    if (ev::isString(matV)) d.body.material = ev::toUtf8(matV);

    if (!(d.cell > 0.0f) || !std::isfinite(d.cell)) {
        ev::throwRangeError("bro.dynamics: addKernelField: cell must be > 0");
    }
    if (d.domain == FieldDomain::Sphere && !(d.radius > 1.0)) {
        ev::throwRangeError("bro.dynamics: addKernelField: sphere domain requires radius > 1");
    }

    auto sampler = parseFieldSampler(op.get(), "addKernelField", d.domain, true);
    const std::uint32_t slot = w->addField(d, std::move(sampler));
    if (slot == bro::dynamics::kWorld) {
        ev::throwError("bro.dynamics: addKernelField: failed to create field");
    }
    return namedId(slot);
}

void HostDynamicsWorld::updateKernelField(int32_t body, ev::Value o) {
    World* w = worldOf(worldId);
    if (!w || ev::isNull(o) || !ev::isObject(o)) return;
    ev::Persistent op(o);

    std::shared_ptr<const FieldSampler> sampler;
    ev::Value kVal = ev::getProperty(op.get(), "kernel");
    if (!ev::isUndefined(kVal) && !ev::isNull(kVal)) {
        std::vector<ev::Value> argsVec;
        std::vector<ev::Persistent> argsPins;
        ev::Value argsVal = ev::getProperty(op.get(), "args");
        if (!ev::isUndefined(argsVal) && !ev::isNull(argsVal) && ev::isObject(argsVal)) {
            ev::Persistent ap(argsVal);
            const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(ap.get(), "length"))));
            argsPins.reserve(len);
            argsVec.reserve(len);
            for (uint32_t i = 0; i < len; ++i) {
                argsPins.emplace_back(ev::getElement(ap.get(), i));
                argsVec.push_back(argsPins.back().get());
            }
        }
        std::string err;
        auto s = brokernel::api::pointSamplerOf(kVal, argsVec, &err);
        if (!s) ev::throwTypeError("bro.dynamics: updateKernelField: " + err);
        sampler = std::make_shared<KernelFieldSamplerAdapter>(std::move(s));
    }

    double center[3] = {0, 0, 0};
    const bool hasCenter = readVec3d(ev::getProperty(op.get(), "center"), center);
    const double rad = readNumProp(op.get(), "radius", -1.0);
    w->updateField(rawId(body), std::move(sampler), hasCenter ? center : nullptr, rad);
}

double HostDynamicsWorld::sampleField(int32_t body, ev::Value a, std::optional<double> b) {
    World* w = worldOf(worldId);
    if (!w) return 0.0;
    double coords[3] = {0, 0, 0};
    if (b.has_value()) {
        coords[0] = ev::toDouble(a);
        coords[1] = 0.0;
        coords[2] = *b;
    } else if (ev::isObject(a)) {
        ev::Persistent ap(a);
        const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(ap.get(), "length"))));
        if (len >= 3) {
            coords[0] = ev::toDouble(ev::getElement(ap.get(), 0));
            coords[1] = ev::toDouble(ev::getElement(ap.get(), 1));
            coords[2] = ev::toDouble(ev::getElement(ap.get(), 2));
        } else if (len >= 2) {
            coords[0] = ev::toDouble(ev::getElement(ap.get(), 0));
            coords[2] = ev::toDouble(ev::getElement(ap.get(), 1));
        }
    }
    return w->sampleField(rawId(body), coords);
}

ev::Value HostDynamicsWorld::sampleFieldNormal(int32_t body, ev::Value at, std::optional<double> step) {
    float n[3] = {0, 1, 0};
    if (World* w = worldOf(worldId)) {
        double coords[3] = {0, 0, 0};
        if (ev::isObject(at)) {
            ev::Persistent ap(at);
            const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(ap.get(), "length"))));
            if (len >= 3) {
                coords[0] = ev::toDouble(ev::getElement(ap.get(), 0));
                coords[1] = ev::toDouble(ev::getElement(ap.get(), 1));
                coords[2] = ev::toDouble(ev::getElement(ap.get(), 2));
            } else if (len >= 2) {
                coords[0] = ev::toDouble(ev::getElement(ap.get(), 0));
                coords[2] = ev::toDouble(ev::getElement(ap.get(), 1));
            }
        }
        w->sampleFieldNormal(rawId(body), coords, step.value_or(0.5), n);
    }
    ev::ArrayBuilder arr;
    arr.push(static_cast<double>(n[0]));
    arr.push(static_cast<double>(n[1]));
    arr.push(static_cast<double>(n[2]));
    return arr.build();
}

ev::Value HostDynamicsWorld::sampleFieldBatch(int32_t body, ev::Value coordsVal, ev::Value outVal) {
    World* w = worldOf(worldId);
    if (!w) return outVal;
    if (!ev::isTypedArray(coordsVal) || !ev::isTypedArray(outVal)) {
        ev::throwTypeError("bro.dynamics: sampleFieldBatch requires TypedArrays (coords, out)");
    }
    const auto ci = ev::typedArrayInfo(coordsVal);
    const auto oi = ev::typedArrayInfo(outVal);
    if (!ci.data || !oi.data || oi.elementCount == 0) return outVal;
    const std::size_t count = oi.elementCount;
    const std::size_t dims = ci.elementCount / count;
    if (dims != 2 && dims != 3) {
        ev::throwRangeError("bro.dynamics: sampleFieldBatch: coords length must be 2*out.length or 3*out.length");
    }

    std::vector<double> coordsD;
    const double* coordsPtr = nullptr;
    if (ci.elementKind == ev::elements::Float64) {
        coordsPtr = reinterpret_cast<const double*>(ci.data);
    } else if (ci.elementKind == ev::elements::Float32) {
        coordsD.resize(count * dims);
        const auto* src = reinterpret_cast<const float*>(ci.data);
        for (std::size_t i = 0; i < count * dims; ++i) coordsD[i] = static_cast<double>(src[i]);
        coordsPtr = coordsD.data();
    } else {
        ev::throwTypeError("bro.dynamics: sampleFieldBatch: coords must be Float64Array or Float32Array");
    }

    if (oi.elementKind == ev::elements::Float64) {
        w->sampleFieldBatch(rawId(body), coordsPtr, count, reinterpret_cast<double*>(oi.data));
    } else if (oi.elementKind == ev::elements::Float32) {
        std::vector<double> tmp(count);
        w->sampleFieldBatch(rawId(body), coordsPtr, count, tmp.data());
        auto* dst = reinterpret_cast<float*>(oi.data);
        for (std::size_t i = 0; i < count; ++i) dst[i] = static_cast<float>(tmp[i]);
    } else {
        ev::throwTypeError("bro.dynamics: sampleFieldBatch: out must be Float64Array or Float32Array");
    }
    return outVal;
}

int32_t HostDynamicsWorld::addInstanceTable(ev::Value o) {
    if (ev::isNull(o) || !ev::isObject(o)) {
        ev::throwTypeError("bro.dynamics: addInstanceTable takes an options object");
    }
    ev::Persistent op(o);
    World* w = worldOf(worldId);
    if (!w) return -1;

    std::size_t stride = 10;
    const InstanceShape shape = parseInstanceShape(op.get(), "addInstanceTable", stride);
    std::size_t count = static_cast<std::size_t>(std::max(0, readIntProp(op.get(), "count", 0)));
    const std::vector<double> rows = readDoubleRows(ev::getProperty(op.get(), "data"), stride, count, "addInstanceTable");

    bro::dynamics::BodyDesc bd;
    bd.mass = 0.0f;
    bd.friction = static_cast<float>(readNumProp(op.get(), "friction", 0.6));
    bd.restitution = static_cast<float>(readNumProp(op.get(), "restitution", 0.0));
    bd.layers = parseLayers(op.get());
    bd.mask = parseMask(op.get());
    ev::Value matV = ev::getProperty(op.get(), "material");
    if (ev::isString(matV)) bd.material = ev::toUtf8(matV);
    const int maxCached = readIntProp(op.get(), "maxCached", 512);

    const std::uint32_t slot = w->addInstanceTable(bd, shape, rows.data(), count, maxCached);
    return namedId(slot);
}

void HostDynamicsWorld::updateInstanceTable(int32_t body, ev::Value o) {
    World* w = worldOf(worldId);
    if (!w || ev::isNull(o) || !ev::isObject(o)) return;
    ev::Persistent op(o);
    std::size_t stride = 10;
    const InstanceShape shape = parseInstanceShape(op.get(), "updateInstanceTable", stride);
    std::size_t count = static_cast<std::size_t>(std::max(0, readIntProp(op.get(), "count", 0)));
    const std::vector<double> rows = readDoubleRows(ev::getProperty(op.get(), "data"), stride, count, "updateInstanceTable");
    w->updateInstanceTable(rawId(body), shape, rows.data(), count);
}

void HostDynamicsWorld::setInstanceActive(int32_t body, int32_t index, bool active) noexcept {
    if (index < 0) return;
    if (World* w = worldOf(worldId)) {
        w->setInstanceActive(rawId(body), static_cast<std::uint32_t>(index), active);
    }
}

int32_t HostDynamicsWorld::syncInstances(ev::Value bodiesVal, ev::Value targetVal,
                                         std::optional<ev::Value> optionsVal) {
    World* w = worldOf(worldId);
    if (!w) return 0;
    ev::Persistent bp(bodiesVal), tp(targetVal);
    const std::vector<int32_t> rawBodies = readI32List(bp.get(), "syncInstances");
    if (rawBodies.empty()) {
        if (auto* im = unwrapInstancedMesh(tp.get())) im->setInstanceCount(0);
        return 0;
    }
    std::vector<std::uint32_t> bodies(rawBodies.size());
    for (std::size_t i = 0; i < rawBodies.size(); ++i) bodies[i] = rawId(rawBodies[i]);

    InstanceFormat fmt = InstanceFormat::Instance16;
    double origin[3] = {0.0, 0.0, 0.0};
    bool hasOrigin = false;
    float uniformScale[3] = {1.0f, 1.0f, 1.0f};
    std::vector<float> scalesVec;
    std::size_t scaleStride = 0;
    const float* scalesPtr = nullptr;
    std::vector<float> colorsVec;
    std::size_t colorStride = 0;
    std::size_t byteOffset = 0;

    if (optionsVal && !ev::isUndefined(*optionsVal) && !ev::isNull(*optionsVal) && ev::isObject(*optionsVal)) {
        ev::Persistent op(*optionsVal);
        ev::Value fmtV = ev::getProperty(op.get(), "format");
        if (ev::isString(fmtV)) {
            const std::string fs = ev::toUtf8(fmtV);
            if (fs == "pose8") fmt = InstanceFormat::Pose8;
            else if (fs == "pose7") fmt = InstanceFormat::Pose7;
            else fmt = InstanceFormat::Instance16;
        }
        hasOrigin = readVec3d(ev::getProperty(op.get(), "origin"), origin);
        ev::Value scaleV = ev::getProperty(op.get(), "scale");
        if (ev::isNumber(scaleV)) {
            const float s = static_cast<float>(ev::toDouble(scaleV));
            uniformScale[0] = uniformScale[1] = uniformScale[2] = s;
            scalesPtr = uniformScale;
            scaleStride = 0;
        } else if (ev::isObject(scaleV)) {
            if (readVec3(scaleV, uniformScale)) {
                scalesPtr = uniformScale;
                scaleStride = 0;
            }
        }
        ev::Value scalesV = ev::getProperty(op.get(), "scales");
        if (!ev::isUndefined(scalesV) && !ev::isNull(scalesV)) {
            scalesVec = readF32List(scalesV, "syncInstances.scales");
            if (scalesVec.size() >= bodies.size() * 3) {
                scalesPtr = scalesVec.data();
                scaleStride = 3;
            } else if (scalesVec.size() >= bodies.size()) {
                scalesPtr = scalesVec.data();
                scaleStride = 1;
            }
        }
        ev::Value colorsV = ev::getProperty(op.get(), "colors");
        if (!ev::isUndefined(colorsV) && !ev::isNull(colorsV)) {
            colorsVec = readF32List(colorsV, "syncInstances.colors");
            if (colorsVec.size() >= bodies.size() * 4) colorStride = 4;
        }
        byteOffset = static_cast<std::size_t>(std::max(0.0, readNumProp(op.get(), "byteOffset", 0.0)));
    }

    if (auto* im = unwrapInstancedMesh(tp.get())) {
        std::vector<float> buf(bodies.size() * 16);
        w->writeInstances(bodies.data(), bodies.size(), InstanceFormat::Instance16,
                          hasOrigin ? origin : nullptr, scalesPtr, scaleStride,
                          colorStride == 4 ? colorsVec.data() : nullptr, colorStride, buf.data());
        im->setInstances(buf.data(), bodies.size());
        return static_cast<int32_t>(bodies.size());
    }

    const std::size_t floatsPerRow = (fmt == InstanceFormat::Pose7) ? 7 : (fmt == InstanceFormat::Pose8) ? 8 : 16;
    if (auto gbuf = brokernel::api::bufferOf(tp.get())) {
        std::vector<float> buf(bodies.size() * floatsPerRow);
        w->writeInstances(bodies.data(), bodies.size(), fmt,
                          hasOrigin ? origin : nullptr, scalesPtr, scaleStride,
                          colorStride == 4 ? colorsVec.data() : nullptr, colorStride, buf.data());
        const std::size_t bytes = buf.size() * sizeof(float);
        if (byteOffset + bytes > gbuf->bytes()) {
            ev::throwRangeError("bro.dynamics: syncInstances: KernelBuffer too small for poses");
        }
        std::string err;
        if (!gbuf->write(byteOffset, buf.data(), bytes, &err)) {
            ev::throwError("bro.dynamics: syncInstances: " + err);
        }
        return static_cast<int32_t>(bodies.size());
    }

    if (ev::isTypedArray(tp.get())) {
        const auto info = ev::typedArrayInfo(tp.get());
        if (!info.data || info.elementKind != ev::elements::Float32) {
            ev::throwTypeError("bro.dynamics: syncInstances: TypedArray target must be Float32Array");
        }
        const std::size_t maxCount = info.elementCount / floatsPerRow;
        const std::size_t n = std::min(bodies.size(), maxCount);
        w->writeInstances(bodies.data(), n, fmt,
                          hasOrigin ? origin : nullptr, scalesPtr, scaleStride,
                          colorStride == 4 ? colorsVec.data() : nullptr, colorStride,
                          reinterpret_cast<float*>(info.data));
        return static_cast<int32_t>(n);
    }

    ev::throwTypeError("bro.dynamics: syncInstances: target must be InstancedMesh, KernelBuffer, or Float32Array");
    return 0;
}

}  // namespace bro::bronze_host::dynamics_detail
