// native_scene_lights.cpp — Light, Html, Particles/Particles3D, Decal,
// ReflectionProbe, GaussianSplat, and worldAnchor members on SceneNode.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_shared_tensor.h"
#include "bronze_host/host_tensor_gpu_bridge.h"
#include "bronze_host/host_values.h"
#include "render/vulkan_compute.h"
#include <bromesh/api.h>
#include <brotensor/api.h>
#include <brotensor/tensor.h>
#include "scene/nodes/decal_node.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/html_node.h"
#include "scene/nodes/light_node.h"
#include "scene/nodes/particle_node.h"
#include "scene/nodes/particles3d_node.h"
#include "scene/nodes/reflection_probe_node.h"
#include "scene/nodes/shape_node.h"

#include <bromesh/io/splat_ply.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

template <typename NodeT, scene::SceneNode::Type ExpectedType, auto GetFn, auto SetFn>
void bindNodeFloatProp(ev::ClassBinding<HostSceneNodeCell>& sn, const char* name, double defaultVal) {
    sn.rawProp(name,
        [defaultVal](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == ExpectedType)
                return ev::fromDouble(static_cast<double>((static_cast<NodeT*>(n)->*GetFn)()));
            return ev::fromDouble(defaultVal);
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == ExpectedType && !args.empty())
                (static_cast<NodeT*>(n)->*SetFn)(static_cast<float>(ev::toDouble(args[0])));
            return ev::undefined();
        });
}

// setLightCover({buffer, width, height, cell, origin, altitude}): a
// directional light's cover map (scene::LightNode::Cover); null takes it off.
Value nodeSetLightCover(Value self, std::span<const Value> args) {
    const ev::Persistent selfP(self);
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setLightCover", {scene::SceneNode::Type::Light});
    if (!n) return self;
    scene::LightNode::Cover cover;
    if (!args.empty() && ev::isObject(args[0])) {
        const ev::Persistent opts(args[0]);
        auto number = [&](const char* k) { return ev::toDouble(ev::getProperty(opts.get(), k)); };
        cover.buffer = computeBufferOf(ev::getProperty(opts.get(), "buffer"));
        if (!cover.buffer)
            return ev::throwTypeError("setLightCover: the buffer is not a KernelBuffer (bro.kernel.createBuffer)");
        cover.width = satCast<int>(number("width"));
        cover.height = satCast<int>(number("height"));
        cover.cell = static_cast<float>(number("cell"));
        cover.altitude = number("altitude");
        const ev::Persistent origin(ev::getProperty(opts.get(), "origin"));
        if (!ev::isObject(origin.get())) return ev::throwTypeError("setLightCover: origin is [x, z]");
        for (uint32_t i = 0; i < 2; ++i) cover.origin[i] = ev::toDouble(ev::getElement(origin.get(), i));
        if (cover.width < 2 || cover.height < 2 || !(cover.cell > 0.0f) || !std::isfinite(cover.altitude) ||
            !std::isfinite(cover.origin[0]) || !std::isfinite(cover.origin[1]))
            return ev::throwRangeError("setLightCover: width and height are at least 2, cell over 0, the rest finite");
        if (cover.buffer->size() < static_cast<uint64_t>(cover.width) * static_cast<uint64_t>(cover.height) * sizeof(float))
            return ev::throwRangeError("setLightCover: the buffer is smaller than width * height floats");
    }
    if (auto* node = unwrapSceneNode(selfP.get())) static_cast<scene::LightNode*>(node)->setCover(std::move(cover));
    return selfP.get();
}

void emitPacked(scene::Particles3DNode* pn, const double* d) {
    scene::Particles3DNode::EmitOverride o;
    const int count = static_cast<int>(d[0]);
    o.position = {static_cast<float>(d[1]), static_cast<float>(d[2]), static_cast<float>(d[3])};
    o.direction = {static_cast<float>(d[4]), static_cast<float>(d[5]), static_cast<float>(d[6])};
    o.spreadDeg = static_cast<float>(d[7]);
    o.speed = static_cast<float>(d[8]);
    o.speedSpread = static_cast<float>(d[9]);
    o.sizeScale = static_cast<float>(d[10]);
    o.lifeScale = static_cast<float>(d[11]) > 0.0f ? static_cast<float>(d[11]) : 1.0f;
    float a = static_cast<float>(d[15]);
    o.tint = {static_cast<float>(d[12]), static_cast<float>(d[13]), static_cast<float>(d[14]),
              std::clamp(a, 0.0f, 1.0f)};
    if (count > 0) pn->emit(count, o);
}

Value nodeParticleEmit(Value self, std::span<const Value> args) {
    if (args.empty() || !ev::isObject(args[0])) {
        return ev::throwTypeError("emit expects an options object or a packed Float64Array");
    }
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "emit", {scene::SceneNode::Type::Particles3D});
    auto* pn = (n && n->type() == scene::SceneNode::Type::Particles3D)
                   ? static_cast<scene::Particles3DNode*>(n) : nullptr;

    if (auto ta = ev::typedArrayInfo(args[0]); ta.data && ta.elementKind == ev::elements::Float64) {
        if (pn && ta.elementCount >= 16) {
            double packed[16];
            std::memcpy(packed, reinterpret_cast<const double*>(ta.data), sizeof(packed));
            emitPacked(pn, packed);
        }
        return self;
    }

    if (!pn) return self;

    const ev::Persistent opts(args[0]);
    double d[16] = {1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1, 1, 1};

    Value cntV = ev::getProperty(opts.get(), "count");
    if (!ev::isUndefined(cntV)) d[0] = ev::toDouble(cntV);

    std::vector<double> tmp;
    Value posV = ev::getProperty(opts.get(), "position");
    if (readSceneDoubles(posV, tmp) && tmp.size() >= 3) {
        d[1] = tmp[0]; d[2] = tmp[1]; d[3] = tmp[2];
    }
    Value dirV = ev::getProperty(opts.get(), "direction");
    if (readSceneDoubles(dirV, tmp) && tmp.size() >= 3) {
        d[4] = tmp[0]; d[5] = tmp[1]; d[6] = tmp[2];
    }

    auto readOpt = [&](const char* key, int idx, double def) {
        Value v = ev::getProperty(opts.get(), key);
        d[idx] = ev::isUndefined(v) ? def : ev::toDouble(v);
    };
    Value spV = ev::getProperty(opts.get(), "spread");
    d[7] = ev::toBool(spV) ? ev::toDouble(spV) : 0.0;
    readOpt("speed", 8, 1.0);
    Value ssV = ev::getProperty(opts.get(), "speedSpread");
    d[9] = ev::toBool(ssV) ? ev::toDouble(ssV) : 0.0;
    readOpt("sizeScale", 10, 1.0);
    readOpt("lifeScale", 11, 1.0);

    Value tintV = ev::getProperty(opts.get(), "tint");
    if (ev::toBool(tintV)) {
        float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
        if (parseColorValue(tintV, r, g, b, a)) {
            d[12] = r; d[13] = g; d[14] = b; d[15] = a;
        }
    }
    emitPacked(pn, d);
    return self;
}

Value nodeSetCloud(Value self, std::span<const Value> args) {
    if (args.empty() || !ev::isObject(args[0]))
        return ev::throwTypeError("setCloud: expected { positions, scales, rotations, opacities, sh, shDegree }");
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setCloud", {scene::SceneNode::Type::GaussianSplat});
    if (!n) return self;
    auto* sn = static_cast<scene::GaussianSplatNode*>(n);

    const ev::Persistent c(args[0]);
    bromesh::GaussianSplatCloud cloud;
    auto readField = [&](const char* key, std::vector<float>& dst) {
        Value v = ev::getProperty(c.get(), key);
        if (ev::toBool(v)) readFloatVector(v, dst);
    };
    readField("positions", cloud.positions);
    readField("scales", cloud.scales);
    readField("rotations", cloud.rotations);
    readField("opacities", cloud.opacities);
    readField("sh", cloud.sh);
    Value degV = ev::getProperty(c.get(), "shDegree");
    int32_t deg = ev::isUndefined(degV) ? 0 : satCast<int32_t>(ev::toDouble(degV));
    cloud.shDegree = std::clamp(deg, 0, 3);

    const size_t count = cloud.count();
    if (!cloud.empty() &&
        (cloud.positions.size() % 3 != 0 ||
         cloud.scales.size() != count * 3 ||
         cloud.rotations.size() != count * 4 ||
         cloud.opacities.size() != count ||
         cloud.sh.size() != count * static_cast<size_t>(cloud.shStride()))) {
        return ev::throwTypeError("setCloud: positions (N*3), scales (N*3), rotations (N*4), "
                                  "opacities (N) and sh (N*(shDegree+1)^2*3) must all describe the same N splats");
    }
    sn->setCloud(std::move(cloud));
    return self;
}

std::shared_ptr<render::ComputeBuffer> resolveSplatBufferArg(Value arg, size_t& inferredCount, std::string& err) {
    inferredCount = 0;
    if (auto cb = computeBufferOf(arg)) return cb;
    brotensor::Tensor* t = brotensor::api::getTensorFromHandle(arg);
    if (!t && ev::isObject(arg)) {
        ev::Persistent root(arg);
        if (auto cb = computeBufferOf(ev::getProperty(root.get(), "buffer"))) {
            if (auto* st = brotensor::api::getTensorFromHandle(ev::getProperty(root.get(), "tensor"))) {
                if (st->cols == 16 && st->rows > 0) inferredCount = static_cast<size_t>(st->rows);
            }
            return cb;
        }
        t = brotensor::api::getTensorFromHandle(ev::getProperty(root.get(), "tensor"));
    }
    if (t) {
        if (t->cols != 16 || t->rows <= 0 || t->dtype != brotensor::Dtype::FP32) {
            err = "tensor must be (N, 16) FP32";
            return nullptr;
        }
        inferredCount = static_cast<size_t>(t->rows);
        if (auto cb = lookupSharedComputeBufferForTensor(*t)) return cb;
        auto* comp = engineCompute();
        auto* vkCtx = engineVulkanContext();
        if (!comp || !vkCtx) {
            err = "GPU compute unavailable for non-shared GpuTensor copy";
            return nullptr;
        }
        const size_t nbytes = static_cast<size_t>(t->rows) * 16u * sizeof(float);
        auto cb = comp->createBuffer(nbytes, &err);
        if (!cb) return nullptr;
        comp->flush();
        if (!copyTensorToComputeBuffer(vkCtx, *t, *cb, 0, nbytes, &err)) return nullptr;
        return cb;
    }
    err = "expected a KernelBuffer, SharedBuffer, or (N, 16) FP32 GpuTensor";
    return nullptr;
}

scene::GaussianSplatNode::SplatProxyOptions parseSplatProxyOpts(Value obj) {
    scene::GaussianSplatNode::SplatProxyOptions opts;
    if (!ev::isObject(obj)) return opts;
    const ev::Persistent root(obj);
    if (Value v = ev::getProperty(root.get(), "resolution"); ev::isNumber(v)) {
        opts.resolution = std::clamp(static_cast<int>(ev::toDouble(v)), 16, 192);
    }
    if (Value v = ev::getProperty(root.get(), "isoLevel"); ev::isNumber(v)) {
        opts.isoLevel = static_cast<float>(ev::toDouble(v));
    }
    if (Value v = ev::getProperty(root.get(), "minOpacity"); ev::isNumber(v)) {
        opts.minOpacity = static_cast<float>(ev::toDouble(v));
    }
    if (Value v = ev::getProperty(root.get(), "paddingCells"); ev::isNumber(v)) {
        opts.paddingCells = static_cast<float>(ev::toDouble(v));
    }
    if (Value v = ev::getProperty(root.get(), "method"); ev::isString(v)) {
        opts.marchingCubes = (ev::toUtf8(v) == "marchingCubes");
    } else if (Value v2 = ev::getProperty(root.get(), "marchingCubes"); !ev::isUndefined(v2) && !ev::isNull(v2)) {
        opts.marchingCubes = ev::toBool(v2);
    }
    return opts;
}

Value nodeSetSplatBuffer(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setSplatBuffer", {scene::SceneNode::Type::GaussianSplat});
    if (!n) return self;
    auto* sn = static_cast<scene::GaussianSplatNode*>(n);
    if (args.empty() || ev::isNull(args[0]) || ev::isUndefined(args[0])) {
        sn->clearExternalSplatBuffer();
        return self;
    }
    size_t inferredCount = 0;
    std::string err;
    std::shared_ptr<render::ComputeBuffer> cb = resolveSplatBufferArg(args[0], inferredCount, err);
    if (!cb) {
        return ev::throwTypeError("setSplatBuffer: " + err);
    }
    size_t count = inferredCount;
    if (args.size() >= 2 && ev::isNumber(args[1])) {
        const double d = ev::toDouble(args[1]);
        if (d < 0.0) return ev::throwRangeError("setSplatBuffer: count must be >= 0");
        count = static_cast<size_t>(d);
    } else if (count == 0) {
        count = static_cast<size_t>(cb->size() / (16u * sizeof(float)));
    }
    if (count > 0 && cb->size() < static_cast<VkDeviceSize>(count) * 16u * sizeof(float)) {
        return ev::throwRangeError("setSplatBuffer: buffer too small for count * 16 floats");
    }
    std::optional<bromath::AABB3> bounds;
    float maxSigma = 1.0f;
    if (args.size() >= 3 && ev::isObject(args[2])) {
        const ev::Persistent bObj(args[2]);
        std::vector<float> lo, hi;
        if (readFloatVector(ev::getProperty(bObj.get(), "min"), lo) && lo.size() >= 3 &&
            readFloatVector(ev::getProperty(bObj.get(), "max"), hi) && hi.size() >= 3) {
            bounds = bromath::AABB3{{lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]}};
        }
        Value msV = ev::getProperty(bObj.get(), "maxSigma");
        if (ev::isNumber(msV) && ev::toDouble(msV) > 0.0) maxSigma = static_cast<float>(ev::toDouble(msV));
    }
    sn->setExternalSplatBuffer(std::move(cb), count, bounds, maxSigma);
    return self;
}

Value nodeClearSplatBuffer(Value self, std::span<const Value>) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "clearSplatBuffer", {scene::SceneNode::Type::GaussianSplat});
    if (!n) return self;
    static_cast<scene::GaussianSplatNode*>(n)->clearExternalSplatBuffer();
    return self;
}

Value nodeExtractProxyMesh(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    if (!n || n->type() != scene::SceneNode::Type::GaussianSplat) {
        return ev::throwTypeError("extractProxyMesh: node is not a GaussianSplat");
    }
    auto* sn = static_cast<scene::GaussianSplatNode*>(n);
    const Value optsV = args.empty() ? ev::undefined() : args[0];
    const auto opts = parseSplatProxyOpts(optsV);
    bool install = true;
    if (ev::isObject(optsV)) {
        Value iv = ev::getProperty(optsV, "install");
        if (!ev::isUndefined(iv) && !ev::isNull(iv)) install = ev::toBool(iv);
    }
    bromesh::MeshData mesh = sn->extractProxyMesh(engineCompute(), opts);
    if (install) {
        bromesh::MeshData copy = mesh;
        sn->setProxyMesh(std::move(copy));
    }
    return bromesh::api::makeMeshValue(std::move(mesh));
}

Value nodeSetRaytraceProxy(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setRaytraceProxy", {scene::SceneNode::Type::GaussianSplat});
    if (!n) return self;
    auto* sn = static_cast<scene::GaussianSplatNode*>(n);
    if (args.empty() || ev::isNull(args[0]) || ev::isUndefined(args[0])) {
        sn->setRaytraceProxy(false);
        return self;
    }
    if (ev::isBool(args[0])) {
        const bool en = ev::toBool(args[0]);
        if (en && sn->proxyMesh().empty()) {
            sn->setProxyMesh(sn->extractProxyMesh(engineCompute()));
        }
        sn->setRaytraceProxy(en);
        return self;
    }
    if (ev::isObject(args[0])) {
        const ev::Persistent root(args[0]);
        if (const bromesh::MeshData* customMesh = bromesh::api::meshDataOf(root.get())) {
            bromesh::MeshData copy = *customMesh;
            sn->setProxyMesh(std::move(copy));
            sn->setRaytraceProxy(true);
            return self;
        }
        const auto opts = parseSplatProxyOpts(root.get());
        if (Value csV = ev::getProperty(root.get(), "castsShadow"); !ev::isUndefined(csV) && !ev::isNull(csV)) {
            sn->setCastsShadow(ev::toBool(csV));
        }
        bool rebuild = true;
        if (Value rbV = ev::getProperty(root.get(), "rebuild"); !ev::isUndefined(rbV) && !ev::isNull(rbV)) {
            rebuild = ev::toBool(rbV);
        }
        if (rebuild || sn->proxyMesh().empty()) {
            sn->setProxyMesh(sn->extractProxyMesh(engineCompute(), opts));
        }
        sn->setRaytraceProxy(true);
        return self;
    }
    sn->setRaytraceProxy(ev::toBool(args[0]));
    return self;
}

Value nodeClearRaytraceProxy(Value self, std::span<const Value>) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "clearRaytraceProxy", {scene::SceneNode::Type::GaussianSplat});
    if (!n) return self;
    static_cast<scene::GaussianSplatNode*>(n)->clearProxyMesh();
    return self;
}

Value nodeSavePly(Value self, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0]))
        return ev::throwTypeError("bro.scene.SceneNode.prototype.savePly: path is required");
    auto* n = unwrapSceneNode(self);
    if (!n || n->type() != scene::SceneNode::Type::GaussianSplat)
        return ev::throwTypeError("savePly: node is not a GaussianSplat");
    auto* sn = static_cast<scene::GaussianSplatNode*>(n);
    if (sn->splatCount() == 0)
        return ev::throwTypeError("savePly: splat cloud is empty");
    std::string path = ev::toUtf8(args[0]);
    requirePathAccess(path, true);
    if (!bromesh::saveSplatPLY(sn->cloud(), path))
        return ev::throwError("savePly: failed to write file " + path);
    return ev::fromBool(true);
}

Value nodeColorGet(Value self, std::span<const Value>) {
    auto* n = unwrapSceneNode(self);
    if (n && n->type() == scene::SceneNode::Type::Light) {
        const auto& c = static_cast<scene::LightNode*>(n)->color();
        return makeSceneNumArray({c.x, c.y, c.z});
    }
    if (n && n->type() == scene::SceneNode::Type::Mesh) {
        const auto* c = static_cast<scene::MeshNode*>(n)->color();
        return makeSceneNumArray({c[0], c[1], c[2]});
    }
    if (n && n->type() == scene::SceneNode::Type::InstancedMesh) {
        const auto* c = static_cast<scene::InstancedMeshNode*>(n)->color();
        return makeSceneNumArray({c[0], c[1], c[2]});
    }
    return makeSceneNumArray({1.0, 1.0, 1.0});
}

Value nodeColorSet(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    if (!n || args.empty()) return ev::undefined();
    float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
    if (!parseColorValue(args[0], r, g, b, a)) return ev::undefined();
    if (n->type() == scene::SceneNode::Type::Light) {
        static_cast<scene::LightNode*>(n)->setColor(r, g, b);
    } else if (n->type() == scene::SceneNode::Type::Mesh) {
        static_cast<scene::MeshNode*>(n)->setColor(r, g, b, a);
    } else if (n->type() == scene::SceneNode::Type::InstancedMesh) {
        static_cast<scene::InstancedMeshNode*>(n)->setColor(r, g, b, a);
    } else if (n->type() == scene::SceneNode::Type::Shape) {
        static_cast<scene::ShapeNode*>(n)->setFillColor(bromath::Color{r, g, b, a});
    }
    return ev::undefined();
}

Value nodeParticleCountGet(Value self, std::span<const Value>) {
    auto* n = unwrapSceneNode(self);
    if (n && n->type() == scene::SceneNode::Type::Particles3D)
        return ev::fromDouble(static_cast<scene::Particles3DNode*>(n)->liveCount());
    if (n && n->type() == scene::SceneNode::Type::Particles)
        return ev::fromDouble(static_cast<scene::ParticleNode*>(n)->liveCount());
    return ev::fromDouble(0);
}

bool readRgbaBytes(Value dVal, std::vector<uint8_t>& out) {
    out.clear();
    if (auto ta = ev::typedArrayInfo(dVal); ta.data) {
        out.assign(ta.data, ta.data + ta.byteLength);
        return true;
    }
    if (auto ab = ev::arrayBufferInfo(dVal); ab.data) {
        out.assign(ab.data, ab.data + ab.byteLength);
        return true;
    }
    if (!ev::isObject(dVal)) return false;
    const ev::Persistent root(dVal);
    Value lenV = ev::getProperty(root.get(), "length");
    uint32_t len = 0;
    if (!ev::isNumber(lenV) || !lengthWithin(ev::toDouble(lenV), kMaxHostListLength, len)) return false;
    out.resize(len);
    for (uint32_t i = 0; i < len; ++i) {
        Value e = ev::getElement(root.get(), i);
        out[i] = ev::isNumber(e) ? satCast<uint8_t>(ev::toDouble(e)) : 0u;
    }
    return true;
}

bool rgbaUploadFits(const char* who, int32_t width, int32_t height, const std::vector<uint8_t>& data) {
    if (data.empty() || width <= 0 || height <= 0) return true;
    if (!rgbaBufferFits(width, height) ||
        static_cast<uint64_t>(data.size()) < static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4u) {
        ev::throwRangeError(std::string(who) + ": data holds fewer than width * height * 4 bytes");
        return false;
    }
    return true;
}

void clearBaseColorTex(scene::SceneNode* n) {
    if (!n) return;
    if (n->type() == scene::SceneNode::Type::Mesh) static_cast<scene::MeshNode*>(n)->clearBaseColorTexture();
    else if (n->type() == scene::SceneNode::Type::Decal) static_cast<scene::DecalNode*>(n)->clearAlbedoTexture();
    else if (n->type() == scene::SceneNode::Type::Particles3D) static_cast<scene::Particles3DNode*>(n)->clearTexture();
}

void clearEmissionTex(scene::SceneNode* n) {
    if (!n) return;
    if (n->type() == scene::SceneNode::Type::Decal) static_cast<scene::DecalNode*>(n)->clearEmissionTexture();
    else if (n->type() == scene::SceneNode::Type::Mesh) static_cast<scene::MeshNode*>(n)->clearEmissiveTexture();
}

Value nodeSetBaseColorTexture(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setBaseColorTexture", {scene::SceneNode::Type::Mesh, scene::SceneNode::Type::Decal, scene::SceneNode::Type::Particles3D});
    if (args.empty() || !ev::toBool(args[0])) {
        clearBaseColorTex(n);
        return self;
    }
    const auto unread = [] { ev::throwTypeError("setBaseColorTexture: expected { data, width, height } (RGBA bytes), an ImageData, a scene or scene.asTexture(), or null"); };
    if (!ev::isObject(args[0])) unread();
    const ev::Persistent src(args[0]);
    scene::SceneGraph* srcGraph = unwrapSceneGraph(src.get());
    if (!srcGraph) {
        Value scnVal = ev::getProperty(src.get(), "_scene");
        if (ev::isObject(scnVal)) srcGraph = unwrapSceneGraph(scnVal);
    }
    if (srcGraph) {
        if (n && n->type() == scene::SceneNode::Type::Mesh) {
            auto srcToken = srcGraph->outputTextureSource();
            std::weak_ptr<scene::SceneGraph::OutputTextureSource> weak = srcToken;
            static_cast<scene::MeshNode*>(n)->setExternalSceneProvider([weak]() -> scene::SceneGraph* {
                auto locked = weak.lock();
                return locked ? locked->graph : nullptr;
            });
        }
        return self;
    }
    Value dataVal = ev::getProperty(src.get(), "data");
    Value wVal = ev::getProperty(src.get(), "width");
    Value hVal = ev::getProperty(src.get(), "height");
    if (!ev::isObject(dataVal) || !ev::isNumber(wVal) || !ev::isNumber(hVal)) unread();
    {
        int32_t w = satCast<int32_t>(ev::toDouble(wVal));
        int32_t h = satCast<int32_t>(ev::toDouble(hVal));
        std::vector<uint8_t> bytes;
        if (!readRgbaBytes(dataVal, bytes)) unread();
        if (n) {
            if (!rgbaUploadFits("setBaseColorTexture", w, h, bytes)) return self;
            if (bytes.empty() || w <= 0 || h <= 0) clearBaseColorTex(n);
            else if (n->type() == scene::SceneNode::Type::Mesh)
                static_cast<scene::MeshNode*>(n)->setBaseColorTexture(w, h, bytes.data());
            else if (n->type() == scene::SceneNode::Type::Decal)
                static_cast<scene::DecalNode*>(n)->setAlbedoTexture(w, h, bytes.data());
            else if (n->type() == scene::SceneNode::Type::Particles3D)
                static_cast<scene::Particles3DNode*>(n)->setTexturePixels(w, h, bytes.data());
        }
    }
    return self;
}

Value nodeSetEmissionTexture(Value self, std::span<const Value> args) {
    auto* n = unwrapSceneNode(self);
    requireNodeType(n, "setEmissionTexture", {scene::SceneNode::Type::Mesh, scene::SceneNode::Type::Decal});
    if (args.empty() || !ev::toBool(args[0])) {
        clearEmissionTex(n);
        return self;
    }
    const auto unread = [] { ev::throwTypeError("setEmissionTexture: expected { data, width, height } (RGBA bytes), an ImageData or null"); };
    if (!ev::isObject(args[0])) unread();
    const ev::Persistent src(args[0]);
    Value dataVal = ev::getProperty(src.get(), "data");
    Value wVal = ev::getProperty(src.get(), "width");
    Value hVal = ev::getProperty(src.get(), "height");
    if (!ev::isObject(dataVal) || !ev::isNumber(wVal) || !ev::isNumber(hVal)) unread();
    {
        int32_t w = satCast<int32_t>(ev::toDouble(wVal));
        int32_t h = satCast<int32_t>(ev::toDouble(hVal));
        std::vector<uint8_t> bytes;
        if (!readRgbaBytes(dataVal, bytes)) unread();
        if (n) {
            if (!rgbaUploadFits("setEmissionTexture", w, h, bytes)) return self;
            if (bytes.empty() || w <= 0 || h <= 0) clearEmissionTex(n);
            else if (n->type() == scene::SceneNode::Type::Decal)
                static_cast<scene::DecalNode*>(n)->setEmissionTexture(w, h, bytes.data());
            else if (n->type() == scene::SceneNode::Type::Mesh)
                static_cast<scene::MeshNode*>(n)->setEmissiveTexture(w, h, bytes.data());
        }
    }
    return self;
}

}  // namespace

void setSplatOpaque(scene::GaussianSplatNode& node, Value v) {
    if (!ev::toBool(v)) {
        node.setOpaque(std::nullopt);
        return;
    }
    scene::GaussianSplatNode::Surface surface;
    if (ev::isObject(v)) {
        const ev::Persistent opts(v);
        const auto num = [&](const char* key, float& out) {
            if (Value n = ev::getProperty(opts.get(), key); ev::isNumber(n))
                out = std::clamp(static_cast<float>(ev::toDouble(n)), 0.0f, 1.0f);
        };
        num("roughness", surface.roughness);
        num("metallic", surface.metallic);
        surface.oriented = ev::toBool(ev::getProperty(opts.get(), "oriented"));
    }
    node.setOpaque(surface);
}

void installSceneNodeLightMethods(ev::ClassBinding<HostSceneNodeCell>& sn) {
    sn.rawProp("kind", [](Value self, std::span<const Value>) -> Value {
        auto* n = unwrapSceneNode(self);
        if (n && n->type() == scene::SceneNode::Type::Light) {
            switch (static_cast<scene::LightNode*>(n)->kind()) {
                case scene::LightNode::Kind::Directional: return ev::fromUtf8("directional");
                case scene::LightNode::Kind::Point: return ev::fromUtf8("point");
                case scene::LightNode::Kind::Spot: return ev::fromUtf8("spot");
            }
        }
        return ev::fromUtf8("");
    });
    sn.rawProp("direction",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::Light) {
                const auto& d = static_cast<scene::LightNode*>(n)->direction();
                return makeSceneNumArray({d.x, d.y, d.z});
            }
            return makeSceneNumArray({0.0, -1.0, 0.0});
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            std::vector<double> v;
            if (n && n->type() == scene::SceneNode::Type::Light && !args.empty() &&
                readSceneDoubles(args[0], v) && v.size() >= 3) {
                static_cast<scene::LightNode*>(n)->setDirection(
                    {static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])});
            }
            return ev::undefined();
        });
    sn.rawProp("color", nodeColorGet, nodeColorSet);
    sn.rawProp("intensity",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::Light)
                return ev::fromDouble(static_cast<double>(static_cast<scene::LightNode*>(n)->intensity()));
            if (n && n->type() == scene::SceneNode::Type::ReflectionProbe)
                return ev::fromDouble(static_cast<double>(static_cast<scene::ReflectionProbeNode*>(n)->intensity()));
            return ev::fromDouble(1.0);
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n || args.empty()) return ev::undefined();
            float v = static_cast<float>(ev::toDouble(args[0]));
            if (n->type() == scene::SceneNode::Type::Light)
                static_cast<scene::LightNode*>(n)->setIntensity(v);
            else if (n->type() == scene::SceneNode::Type::ReflectionProbe)
                static_cast<scene::ReflectionProbeNode*>(n)->setIntensity(v);
            return ev::undefined();
        });

    bindNodeFloatProp<scene::LightNode, scene::SceneNode::Type::Light,
                      &scene::LightNode::range, &scene::LightNode::setRange>(sn, "range", 10.0);
    bindNodeFloatProp<scene::LightNode, scene::SceneNode::Type::Light,
                      &scene::LightNode::innerAngle, &scene::LightNode::setInnerAngle>(sn, "innerAngle", 0.35);
    bindNodeFloatProp<scene::LightNode, scene::SceneNode::Type::Light,
                      &scene::LightNode::outerAngle, &scene::LightNode::setOuterAngle>(sn, "outerAngle", 0.52);
    bindNodeFloatProp<scene::LightNode, scene::SceneNode::Type::Light,
                      &scene::LightNode::shadowBias, &scene::LightNode::setShadowBias>(sn, "shadowBias", 0.0);
    bindNodeFloatProp<scene::LightNode, scene::SceneNode::Type::Light,
                      &scene::LightNode::shadowNormalBias, &scene::LightNode::setShadowNormalBias>(sn, "shadowNormalBias", 0.03);
    bindNodeFloatProp<scene::LightNode, scene::SceneNode::Type::Light,
                      &scene::LightNode::shadowDistance, &scene::LightNode::setShadowDistance>(sn, "shadowDistance", 0.0);
    sn.rawMethod("setLightCover", 1, nodeSetLightCover);

    // HtmlNode
    sn.rawMethod("setHtml", 1, [](Value self, std::span<const Value> args) -> Value {
        if (args.empty() || ev::isUndefined(args[0]))
            return ev::throwTypeError("bro.scene.SceneNode.prototype.setHtml: html is required");
        auto* n = unwrapSceneNode(self);
        requireNodeType(n, "setHtml", {scene::SceneNode::Type::Html});
        if (n && n->type() == scene::SceneNode::Type::Html) {
            static_cast<scene::HtmlNode*>(n)->setHtml(ev::toUtf8(args[0]));
        }
        return self;
    });
    sn.rawMethod("markHtmlDirty", 0, [](Value self, std::span<const Value>) -> Value {
        auto* n = unwrapSceneNode(self);
        requireNodeType(n, "markHtmlDirty", {scene::SceneNode::Type::Html});
        if (n && n->type() == scene::SceneNode::Type::Html) {
            static_cast<scene::HtmlNode*>(n)->markHtmlDirty();
        }
        return ev::undefined();
    });

    // Particles / Particles3D
    sn.rawProp("particleCount", nodeParticleCountGet);
    sn.rawProp("liveCount", nodeParticleCountGet);
    sn.rawProp("rate",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::Particles3D)
                return ev::fromDouble(static_cast<scene::Particles3DNode*>(n)->rate());
            if (n && n->type() == scene::SceneNode::Type::Particles)
                return ev::fromDouble(static_cast<scene::ParticleNode*>(n)->rate());
            return ev::fromDouble(0.0);
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n || args.empty()) return ev::undefined();
            float r = static_cast<float>(ev::toDouble(args[0]));
            if (n->type() == scene::SceneNode::Type::Particles3D)
                static_cast<scene::Particles3DNode*>(n)->setRate(r);
            else if (n->type() == scene::SceneNode::Type::Particles)
                static_cast<scene::ParticleNode*>(n)->setRate(r);
            return ev::undefined();
        });
    bindNodeFloatProp<scene::Particles3DNode, scene::SceneNode::Type::Particles3D,
                      &scene::Particles3DNode::softness, &scene::Particles3DNode::setSoftness>(sn, "softness", 0.0);
    sn.rawMethod("burst", 1, [](Value self, std::span<const Value> args) -> Value {
        auto* n = unwrapSceneNode(self);
        requireNodeType(n, "burst", {scene::SceneNode::Type::Particles, scene::SceneNode::Type::Particles3D});
        int32_t cnt = args.empty() ? 0 : satCast<int32_t>(ev::toDouble(args[0]));
        if (n && n->type() == scene::SceneNode::Type::Particles)
            static_cast<scene::ParticleNode*>(n)->burst(cnt);
        else if (n && n->type() == scene::SceneNode::Type::Particles3D)
            static_cast<scene::Particles3DNode*>(n)->burst(cnt);
        return self;
    });
    sn.rawMethod("emit", 1, nodeParticleEmit);
    sn.rawMethod("clear", 0, [](Value self, std::span<const Value>) -> Value {
        auto* n = unwrapSceneNode(self);
        requireNodeType(n, "clear", {scene::SceneNode::Type::Particles, scene::SceneNode::Type::Particles3D});
        if (n && n->type() == scene::SceneNode::Type::Particles)
            static_cast<scene::ParticleNode*>(n)->clear();
        else if (n && n->type() == scene::SceneNode::Type::Particles3D)
            static_cast<scene::Particles3DNode*>(n)->clear();
        return self;
    });
    sn.rawProp("onFinished",
        [](Value self, std::span<const Value>) -> Value {
            return ev::isObject(self) ? ev::getProperty(self, "_onFinished") : ev::undefined();
        },
        [](Value self, std::span<const Value> args) -> Value {
            Value cb = args.empty() ? ev::undefined() : args[0];
            if (ev::isObject(self)) {
                const ev::Persistent selfP(self);
                const ev::Persistent valP(cb);
                ev::setProperty(selfP.get(), "_onFinished", valP.get());
            }
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::Particles3D) {
                auto* pn = static_cast<scene::Particles3DNode*>(n);
                if (ev::isFunction(cb)) {
                    auto p = std::make_shared<ev::Persistent>(cb);
                    pn->setOnFinished([p]() {
                        if (p && ev::isFunction(p->get())) ev::call(p->get(), ev::undefined(), {});
                    });
                } else {
                    pn->setOnFinished(nullptr);
                }
            }
            return ev::undefined();
        });

    // DecalNode
    sn.rawProp("renderPriority",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            return ev::fromDouble((n && n->type() == scene::SceneNode::Type::Decal)
                                      ? static_cast<scene::DecalNode*>(n)->renderPriority() : 0);
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::Decal && !args.empty()) {
                static_cast<scene::DecalNode*>(n)->setRenderPriority(satCast<int32_t>(ev::toDouble(args[0])));
            }
            return ev::undefined();
        });
    bindNodeFloatProp<scene::DecalNode, scene::SceneNode::Type::Decal,
                      &scene::DecalNode::emissionStrength, &scene::DecalNode::setEmissionStrength>(sn, "emissionStrength", 1.0);
    bindNodeFloatProp<scene::DecalNode, scene::SceneNode::Type::Decal,
                      &scene::DecalNode::upperFade, &scene::DecalNode::setUpperFade>(sn, "upperFade", 0.0);
    bindNodeFloatProp<scene::DecalNode, scene::SceneNode::Type::Decal,
                      &scene::DecalNode::lowerFade, &scene::DecalNode::setLowerFade>(sn, "lowerFade", 0.0);
    bindNodeFloatProp<scene::DecalNode, scene::SceneNode::Type::Decal,
                      &scene::DecalNode::normalFade, &scene::DecalNode::setNormalFade>(sn, "normalFade", 0.0);
    sn.rawProp("modulate",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::Decal) {
                const float* m = static_cast<scene::DecalNode*>(n)->modulate();
                return makeSceneNumArray({m[0], m[1], m[2], m[3]});
            }
            return makeSceneNumArray({1.0, 1.0, 1.0, 1.0});
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n || n->type() != scene::SceneNode::Type::Decal) return ev::undefined();
            float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
            if (!args.empty()) parseColorValue(args[0], r, g, b, a);
            static_cast<scene::DecalNode*>(n)->setModulate(r, g, b, a);
            return ev::undefined();
        });

    // ReflectionProbeNode
    sn.rawMethod("probeCapture", 0, [](Value self, std::span<const Value>) -> Value {
        auto* n = unwrapSceneNode(self);
        requireNodeType(n, "probeCapture", {scene::SceneNode::Type::ReflectionProbe});
        if (n && n->type() == scene::SceneNode::Type::ReflectionProbe)
            static_cast<scene::ReflectionProbeNode*>(n)->requestCapture();
        return ev::undefined();
    });
    sn.rawMethod("capture", 0, [](Value self, std::span<const Value> args) -> Value {
        auto* n = unwrapSceneNode(self);
        requireNodeType(n, "capture", {scene::SceneNode::Type::ReflectionProbe});
        if (n && n->type() == scene::SceneNode::Type::ReflectionProbe) {
            bool spread = false;
            if (!args.empty() && ev::isObject(args[0])) spread = ev::toBool(ev::getProperty(args[0], "spread"));
            static_cast<scene::ReflectionProbeNode*>(unwrapSceneNode(self))->requestCapture(spread);
        }
        return self;
    });
    sn.rawProp("updateMode",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::ReflectionProbe) {
                return ev::fromUtf8(static_cast<scene::ReflectionProbeNode*>(n)->updateMode() ==
                                            scene::ReflectionProbeNode::UpdateMode::Once ? "once" : "manual");
            }
            return ev::fromUtf8("");
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::ReflectionProbe && !args.empty()) {
                auto* rp = static_cast<scene::ReflectionProbeNode*>(n);
                rp->setUpdateMode(ev::toUtf8(args[0]) == "manual"
                                      ? scene::ReflectionProbeNode::UpdateMode::Manual
                                      : scene::ReflectionProbeNode::UpdateMode::Once);
            }
            return ev::undefined();
        });
    sn.rawProp("resolution",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            return ev::fromDouble((n && n->type() == scene::SceneNode::Type::ReflectionProbe)
                                      ? static_cast<scene::ReflectionProbeNode*>(n)->resolution() : 0);
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::ReflectionProbe && !args.empty()) {
                static_cast<scene::ReflectionProbeNode*>(n)->setResolution(satCast<int32_t>(ev::toDouble(args[0])));
            }
            return ev::undefined();
        });
    sn.rawProp("boxProjection",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            return ev::fromBool((n && n->type() == scene::SceneNode::Type::ReflectionProbe)
                                    ? static_cast<scene::ReflectionProbeNode*>(n)->boxProjection() : true);
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::ReflectionProbe && !args.empty()) {
                static_cast<scene::ReflectionProbeNode*>(n)->setBoxProjection(ev::toBool(args[0]));
            }
            return ev::undefined();
        });

    // GaussianSplatNode
    sn.rawProp("splatCount", [](Value self, std::span<const Value>) -> Value {
        auto* n = unwrapSceneNode(self);
        return ev::fromDouble((n && n->type() == scene::SceneNode::Type::GaussianSplat)
                                  ? static_cast<int32_t>(static_cast<scene::GaussianSplatNode*>(n)->splatCount()) : 0);
    });
    sn.rawProp("opaque",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n || n->type() != scene::SceneNode::Type::GaussianSplat) return ev::undefined();
            const auto& surface = static_cast<scene::GaussianSplatNode*>(n)->opaque();
            if (!surface) return ev::fromBool(false);
            ev::ObjectBuilder o;
            o.set("roughness", static_cast<double>(surface->roughness));
            o.set("metallic", static_cast<double>(surface->metallic));
            o.set("oriented", ev::fromBool(surface->oriented));
            return o.get();
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (n && n->type() == scene::SceneNode::Type::GaussianSplat)
                setSplatOpaque(*static_cast<scene::GaussianSplatNode*>(n), args.empty() ? ev::undefined() : args[0]);
            return ev::undefined();
        });
    sn.rawMethod("savePly", 1, nodeSavePly);
    sn.rawMethod("setCloud", 1, nodeSetCloud);
    sn.rawMethod("setSplatBuffer", 3, nodeSetSplatBuffer);
    sn.rawMethod("clearSplatBuffer", 0, nodeClearSplatBuffer);
    sn.rawMethod("extractProxyMesh", 1, nodeExtractProxyMesh);
    sn.rawMethod("setRaytraceProxy", 1, nodeSetRaytraceProxy);
    sn.rawMethod("clearRaytraceProxy", 0, nodeClearRaytraceProxy);

    // worldAnchor
    sn.rawProp("worldAnchor",
        [](Value self, std::span<const Value>) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n) return ev::null();
            if (n->hasWorldAnchor()) {
                const auto& a = n->worldAnchor();
                return makeSceneNumArray({a.x, a.y, a.z});
            }
            return makeSceneNumArray({0.0, 0.0, 0.0});
        },
        [](Value self, std::span<const Value> args) -> Value {
            auto* n = unwrapSceneNode(self);
            if (!n) return ev::undefined();
            std::vector<double> v;
            if (args.empty() || !ev::toBool(args[0]) || !readSceneDoubles(args[0], v) || v.size() < 3) {
                n->clearWorldAnchor();
            } else {
                n->setWorldAnchor(bromath::Vec3{
                    static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])});
            }
            return ev::undefined();
        });

    sn.rawMethod("setBaseColorTexture", 1, nodeSetBaseColorTexture);
    sn.rawMethod("setEmissionTexture", 1, nodeSetEmissionTexture);
}

}  // namespace bro::bronze_host
