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
    const uint32_t wantArity = (domain == FieldDomain::Plane) ? 2u : 3u;
    if (sampler->arity() != wantArity) {
        const char* domName = (domain == FieldDomain::Sphere) ? "sphere"
                            : (domain == FieldDomain::Sdf)    ? "sdf"
                                                              : "plane";
        ev::throwRangeError(std::string("bro.dynamics: ") + what + ": domain '" +
                            domName + "' expects " +
                            std::to_string(wantArity) + " unbound coordinate(s), got " +
                            std::to_string(sampler->arity()));
    }
    return std::make_shared<KernelFieldSamplerAdapter>(std::move(sampler));
}

FieldDomain parseDomain(ev::Value obj) {
    ev::Value v = ev::getProperty(obj, "domain");
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        if (s == "sphere") return FieldDomain::Sphere;
        if (s == "sdf") return FieldDomain::Sdf;
    }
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

void quatFromBasisD(const double rx[3], const double ry[3], const double rz[3], double q[4]) noexcept {
    const double m00 = rx[0], m01 = ry[0], m02 = rz[0];
    const double m10 = rx[1], m11 = ry[1], m12 = rz[1];
    const double m20 = rx[2], m21 = ry[2], m22 = rz[2];
    const double tr = m00 + m11 + m22;
    if (tr > 0.0) {
        const double s = std::sqrt(std::max(1e-12, tr + 1.0)) * 2.0;
        q[3] = 0.25 * s;
        q[0] = (m21 - m12) / s;
        q[1] = (m02 - m20) / s;
        q[2] = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const double s = std::sqrt(std::max(1e-12, 1.0 + m00 - m11 - m22)) * 2.0;
        q[3] = (m21 - m12) / s;
        q[0] = 0.25 * s;
        q[1] = (m01 + m10) / s;
        q[2] = (m02 + m20) / s;
    } else if (m11 > m22) {
        const double s = std::sqrt(std::max(1e-12, 1.0 + m11 - m00 - m22)) * 2.0;
        q[3] = (m02 - m20) / s;
        q[0] = (m01 + m10) / s;
        q[1] = 0.25 * s;
        q[2] = (m12 + m21) / s;
    } else {
        const double s = std::sqrt(std::max(1e-12, 1.0 + m22 - m00 - m11)) * 2.0;
        q[3] = (m10 - m01) / s;
        q[0] = (m02 + m20) / s;
        q[1] = (m12 + m21) / s;
        q[2] = 0.25 * s;
    }
    const double l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (l > 1e-12 && std::isfinite(l)) {
        q[0] /= l; q[1] /= l; q[2] /= l; q[3] /= l;
    } else {
        q[0] = 0.0; q[1] = 0.0; q[2] = 0.0; q[3] = 1.0;
    }
}

std::vector<double> extractInstancedMeshRows(const scene::InstancedMeshNode* im, ev::Value opts,
                                             InstanceShape shape, std::size_t stride,
                                             std::size_t& ioCount) {
    const std::size_t avail = std::min(im->instanceCount(), im->instanceData().size() / 16);
    const std::size_t n = (ioCount == 0 || ioCount > avail) ? avail : ioCount;
    ioCount = n;
    std::vector<double> out(n * stride, 0.0);
    if (n == 0) return out;

    double origin[3] = {0.0, 0.0, 0.0};
    readVec3d(ev::getProperty(opts, "origin"), origin);

    double localCenter[3] = {0.0, 0.0, 0.0};
    double localHalf[3] = {0.5, 0.5, 0.5};
    float halfOverride[3] = {0.0f, 0.0f, 0.0f};
    const bool hasHalf = readVec3(ev::getProperty(opts, "half"), halfOverride);
    if (hasHalf) {
        localHalf[0] = std::max(1e-4, static_cast<double>(std::fabs(halfOverride[0])));
        localHalf[1] = std::max(1e-4, static_cast<double>(std::fabs(halfOverride[1])));
        localHalf[2] = std::max(1e-4, static_cast<double>(std::fabs(halfOverride[2])));
    } else {
        const bromath::AABB3& b = im->localBounds();
        if (!bromath::aisEmpty(b)) {
            const bromath::Vec3 c = bromath::acenter(b);
            const bromath::Vec3 h = bromath::ahalfExtent(b);
            localCenter[0] = c.x; localCenter[1] = c.y; localCenter[2] = c.z;
            localHalf[0] = std::max(1e-4, static_cast<double>(h.x));
            localHalf[1] = std::max(1e-4, static_cast<double>(h.y));
            localHalf[2] = std::max(1e-4, static_cast<double>(h.z));
        }
    }
    readVec3d(ev::getProperty(opts, "center"), localCenter);
    const double radOverride = readNumProp(opts, "radius", -1.0);

    const float* src = im->instanceData().data();
    for (std::size_t i = 0; i < n; ++i) {
        const float* r = src + i * 16;
        const double m00 = r[0], m01 = r[1], m02 = r[2], tx = r[3];
        const double m10 = r[4], m11 = r[5], m12 = r[6], ty = r[7];
        const double m20 = r[8], m21 = r[9], m22 = r[10], tz = r[11];

        double sx = std::sqrt(m00 * m00 + m10 * m10 + m20 * m20);
        double sy = std::sqrt(m01 * m01 + m11 * m11 + m21 * m21);
        double sz = std::sqrt(m02 * m02 + m12 * m12 + m22 * m22);
        const double invX = sx > 1e-9 ? 1.0 / sx : 0.0;
        const double invY = sy > 1e-9 ? 1.0 / sy : 0.0;
        const double invZ = sz > 1e-9 ? 1.0 / sz : 0.0;
        double rx[3] = {sx > 1e-9 ? m00 * invX : 1.0, sx > 1e-9 ? m10 * invX : 0.0, sx > 1e-9 ? m20 * invX : 0.0};
        double ry[3] = {sy > 1e-9 ? m01 * invY : 0.0, sy > 1e-9 ? m11 * invY : 1.0, sy > 1e-9 ? m21 * invY : 0.0};
        double rz[3] = {sz > 1e-9 ? m02 * invZ : 0.0, sz > 1e-9 ? m12 * invZ : 0.0, sz > 1e-9 ? m22 * invZ : 1.0};
        const double cx = rx[1] * ry[2] - rx[2] * ry[1];
        const double cy = rx[2] * ry[0] - rx[0] * ry[2];
        const double cz = rx[0] * ry[1] - rx[1] * ry[0];
        if (cx * rz[0] + cy * rz[1] + cz * rz[2] < 0.0) {
            rz[0] = -rz[0]; rz[1] = -rz[1]; rz[2] = -rz[2];
        }

        const double px = origin[0] + tx + m00 * localCenter[0] + m01 * localCenter[1] + m02 * localCenter[2];
        const double py = origin[1] + ty + m10 * localCenter[0] + m11 * localCenter[1] + m12 * localCenter[2];
        const double pz = origin[2] + tz + m20 * localCenter[0] + m21 * localCenter[1] + m22 * localCenter[2];
        const double hx = std::max(1e-4, localHalf[0] * std::max(1e-4, sx));
        const double hy = std::max(1e-4, localHalf[1] * std::max(1e-4, sy));
        const double hz = std::max(1e-4, localHalf[2] * std::max(1e-4, sz));

        double* dst = out.data() + i * stride;
        if (shape == InstanceShape::Box) {
            double q[4];
            quatFromBasisD(rx, ry, rz, q);
            dst[0] = px; dst[1] = py; dst[2] = pz;
            dst[3] = q[0]; dst[4] = q[1]; dst[5] = q[2]; dst[6] = q[3];
            dst[7] = hx; dst[8] = hy; dst[9] = hz;
        } else if (shape == InstanceShape::YawBox) {
            const double yaw = std::atan2(-rx[2], rx[0]);
            dst[0] = px; dst[1] = py; dst[2] = pz;
            dst[3] = yaw;
            dst[4] = hx; dst[5] = hy; dst[6] = hz;
        } else if (shape == InstanceShape::Sphere) {
            const double maxS = std::max(sx, std::max(sy, sz));
            const double rad = radOverride > 0.0 ? radOverride * std::max(1e-4, maxS)
                                                 : std::max(hx, std::max(hy, hz));
            dst[0] = px; dst[1] = py; dst[2] = pz; dst[3] = std::max(1e-4, rad);
        } else {
            const double rad = radOverride > 0.0 ? radOverride * std::max(1e-4, std::max(sx, sz))
                                                 : std::max(hx, hz);
            const double hh = std::max(0.0, hy - rad);
            dst[0] = px - ry[0] * hh; dst[1] = py - ry[1] * hh; dst[2] = pz - ry[2] * hh;
            dst[3] = px + ry[0] * hh; dst[4] = py + ry[1] * hh; dst[5] = pz + ry[2] * hh;
            dst[6] = std::max(1e-4, rad);
        }
    }
    return out;
}

std::vector<double> readDoubleList(ev::Value v, const char* what) {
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
    d.cell = static_cast<float>(readNumProp(op.get(), "cell", d.domain == FieldDomain::Sdf ? 1.0 : 2.0));
    d.patchCells = readIntProp(op.get(), "patchCells", d.domain == FieldDomain::Sdf ? 12 : 16);
    d.maxPatches = readIntProp(op.get(), "maxPatches", 192);
    d.minHeight = static_cast<float>(readNumProp(op.get(), "minHeight", -1000.0));
    d.maxHeight = static_cast<float>(readNumProp(op.get(), "maxHeight", 20000.0));
    readVec3d(ev::getProperty(op.get(), "origin"), d.origin);
    d.iso = readNumProp(op.get(), "iso", 0.0);
    ev::Value boundsV = ev::getProperty(op.get(), "bounds");
    if (!ev::isUndefined(boundsV) && !ev::isNull(boundsV) && ev::isObject(boundsV)) {
        ev::Persistent bp(boundsV);
        if (readVec3d(ev::getProperty(bp.get(), "min"), d.boundsMin) &&
            readVec3d(ev::getProperty(bp.get(), "max"), d.boundsMax)) {
            d.hasBounds = true;
        } else {
            const uint32_t blen = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(bp.get(), "length"))));
            if (blen >= 6) {
                for (int k = 0; k < 3; ++k) {
                    d.boundsMin[k] = ev::toDouble(ev::getElement(bp.get(), static_cast<uint32_t>(k)));
                    d.boundsMax[k] = ev::toDouble(ev::getElement(bp.get(), static_cast<uint32_t>(k + 3)));
                }
                d.hasBounds = true;
            }
        }
    }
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
    double origin[3] = {0, 0, 0};
    const bool hasOrigin = readVec3d(ev::getProperty(op.get(), "origin"), origin);
    const double rad = readNumProp(op.get(), "radius", -1.0);
    w->updateField(rawId(body), std::move(sampler), hasCenter ? center : nullptr, rad,
                   hasOrigin ? origin : nullptr);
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
    ev::Value dataVal = ev::getProperty(op.get(), "data");
    std::vector<double> rows;
    if (auto* im = unwrapInstancedMesh(dataVal)) {
        rows = extractInstancedMeshRows(im, op.get(), shape, stride, count);
    } else {
        rows = readDoubleRows(dataVal, stride, count, "addInstanceTable");
    }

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
    ev::Value dataVal = ev::getProperty(op.get(), "data");
    std::vector<double> rows;
    if (auto* im = unwrapInstancedMesh(dataVal)) {
        rows = extractInstancedMeshRows(im, op.get(), shape, stride, count);
    } else {
        rows = readDoubleRows(dataVal, stride, count, "updateInstanceTable");
    }
    w->updateInstanceTable(rawId(body), shape, rows.data(), count);
}

ev::Value HostDynamicsWorld::poseD(int32_t body, std::optional<ev::Value> outVal) {
    bro::dynamics::PoseD p;
    if (World* w = worldOf(worldId)) {
        p = w->poseD(rawId(body));
    }
    if (outVal.has_value() && !ev::isUndefined(*outVal) && !ev::isNull(*outVal)) {
        ev::Persistent outP(*outVal);
        if (!ev::isTypedArray(outP.get())) {
            ev::throwTypeError("bro.dynamics: poseD: out must be Float64Array");
        }
        const auto oi = ev::typedArrayInfo(outP.get());
        if (!oi.data || oi.elementKind != ev::elements::Float64 || oi.elementCount < 7) {
            ev::throwRangeError("bro.dynamics: poseD: out must be Float64Array of length >= 7");
        }
        auto* dst = reinterpret_cast<double*>(oi.data);
        dst[0] = p.p[0]; dst[1] = p.p[1]; dst[2] = p.p[2];
        dst[3] = p.q[0]; dst[4] = p.q[1]; dst[5] = p.q[2]; dst[6] = p.q[3];
        return outP.get();
    }
    ev::Value arr = ev::createTypedArray(ev::elements::Float64, 7);
    const auto oi = ev::typedArrayInfo(arr);
    if (oi.data) {
        auto* dst = reinterpret_cast<double*>(oi.data);
        dst[0] = p.p[0]; dst[1] = p.p[1]; dst[2] = p.p[2];
        dst[3] = p.q[0]; dst[4] = p.q[1]; dst[5] = p.q[2]; dst[6] = p.q[3];
    }
    return arr;
}

ev::Value HostDynamicsWorld::raycastBatch(ev::Value originsVal, ev::Value dirsVal,
                                          ev::Value maxDistVal,
                                          std::optional<ev::Value> outVal,
                                          std::optional<int32_t> maskVal) {
    World* w = worldOf(worldId);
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
        originsTmp = readDoubleList(op.get(), "raycastBatch.origins");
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
        dirsTmp = readDoubleList(dp.get(), "raycastBatch.directions");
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
            maxDistsTmp = readDoubleList(mp.get(), "raycastBatch.maxDistance");
            count = std::min(count, maxDistsTmp.size());
            maxDistPtr = maxDistsTmp.data();
            maxDistStride = 1;
        }
    } else if (!ev::isUndefined(mp.get()) && !ev::isNull(mp.get())) {
        maxDistsTmp = readDoubleList(mp.get(), "raycastBatch.maxDistance");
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
            w->raycastBatchD(originsPtr, dirsPtr, maxDistPtr, maxDistStride, count, mask,
                             reinterpret_cast<double*>(oi.data));
        }
        return arr;
    }

    ev::Persistent outP(*outVal);
    if (!ev::isTypedArray(outP.get())) {
        ev::throwTypeError("bro.dynamics: raycastBatch: out must be Float64Array or Float32Array");
    }
    const auto oi = ev::typedArrayInfo(outP.get());
    if (!oi.data && count > 0) {
        ev::throwTypeError("bro.dynamics: raycastBatch: invalid out TypedArray");
    }
    count = std::min<std::size_t>(count, oi.elementCount / 9);
    if (count == 0) return ev::Value::fromDouble(0.0);

    if (oi.elementKind == ev::elements::Float64) {
        const std::size_t hits = w->raycastBatchD(originsPtr, dirsPtr, maxDistPtr, maxDistStride,
                                                  count, mask, reinterpret_cast<double*>(oi.data));
        return ev::Value::fromDouble(static_cast<double>(hits));
    }
    if (oi.elementKind == ev::elements::Float32) {
        std::vector<double> tmp(count * 9);
        const std::size_t hits = w->raycastBatchD(originsPtr, dirsPtr, maxDistPtr, maxDistStride,
                                                  count, mask, tmp.data());
        auto* dst = reinterpret_cast<float*>(oi.data);
        for (std::size_t i = 0; i < count * 9; ++i) dst[i] = static_cast<float>(tmp[i]);
        return ev::Value::fromDouble(static_cast<double>(hits));
    }
    ev::throwTypeError("bro.dynamics: raycastBatch: out must be Float64Array or Float32Array");
    return ev::Value::fromDouble(0.0);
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
