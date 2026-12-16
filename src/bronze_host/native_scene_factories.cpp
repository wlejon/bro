// native_scene_factories.cpp — SceneGraph node creation factories.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/native_creature.h"
#include "bronze_host/host_rooted.h"
#include "bronze_host/host_shared_tensor.h"
#include "bronze_host/host_tensor_gpu_bridge.h"
#include "bronze_host/host_values.h"
#include "render/vulkan_compute.h"
#include "scene/animation_player.h"
#include "scene/nodes/particles3d_node.h"
#include "util/log.h"

#include <bromesh/api.h>
#include <bromesh/io/splat_ply.h>
#include <bromesh/manipulation/normals.h>
#include <bromesh/primitives/primitives.h>
#include <brotensor/api.h>
#include <brotensor/tensor.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

inline constexpr int kMaxPrimitiveAxis = 4096;

float optFloat(Value obj, const char* key, float def) {
    Value v = ev::getProperty(obj, key);
    return ev::isNumber(v) ? static_cast<float>(ev::toDouble(v)) : def;
}

template <typename Fn>
void optNum(Value obj, const char* key, Fn&& fn) {
    if (Value v = ev::getProperty(obj, key); ev::isNumber(v)) fn(static_cast<float>(ev::toDouble(v)));
}

template <typename Fn>
void optFlag(Value obj, const char* key, Fn&& fn) {
    if (Value v = ev::getProperty(obj, key); !ev::isUndefined(v)) fn(ev::toBool(v));
}

bool hasProp(Value obj, const char* key) {
    return !ev::isUndefined(ev::getProperty(obj, key));
}

std::vector<std::string> objectKeys(Value objIn) {
    const Rooted obj(objIn);
    const Rooted objCtor(ev::globalValue("Object").value);
    const Rooted keysFn(ev::getProperty(objCtor, "keys"));
    Value arg = obj;
    ev::CallResult r = ev::call(keysFn, objCtor, std::span<const Value>(&arg, 1));
    std::vector<std::string> out;
    if (r.thrown || !ev::isObject(r.value)) return out;
    const Rooted arr(r.value);
    Value lenV = ev::getProperty(arr, "length");
    const int32_t n = ev::isNumber(lenV) ? std::max(0, satCast<int32_t>(ev::toDouble(lenV))) : 0;
    out.reserve(static_cast<size_t>(n));
    for (int32_t i = 0; i < n; ++i) {
        out.push_back(ev::toUtf8(ev::getElement(arr, static_cast<uint32_t>(i))));
    }
    return out;
}

template <typename Fn>
void withRgbaTexture(Value texIn, Fn&& fn) {
    const Rooted tex(texIn);
    if (!ev::isObject(tex)) return;
    Value wV = ev::getProperty(tex, "width");
    Value hV = ev::getProperty(tex, "height");
    if (!ev::isNumber(wV) || !ev::isNumber(hV)) return;
    const int w = satCast<int>(ev::toDouble(wV));
    const int h = satCast<int>(ev::toDouble(hV));
    auto info = ev::typedArrayInfo(ev::getProperty(tex, "data"));
    if (info && w > 0 && h > 0 && info.byteLength >= static_cast<size_t>(w) * static_cast<size_t>(h) * 4) {
        fn(w, h, info.data);
    }
}

template <typename NodeT>
void applyTexMaps(NodeT* node, Value opts) {
    withRgbaTexture(ev::getProperty(opts, "texture"),
                    [&](int w, int h, const uint8_t* p) { node->setBaseColorTexture(w, h, p); });
    withRgbaTexture(ev::getProperty(opts, "normalTexture"),
                    [&](int w, int h, const uint8_t* p) { node->setNormalTexture(w, h, p); });
    withRgbaTexture(ev::getProperty(opts, "metallicRoughnessTexture"),
                    [&](int w, int h, const uint8_t* p) { node->setMetallicRoughnessTexture(w, h, p); });
    withRgbaTexture(ev::getProperty(opts, "occlusionTexture"),
                    [&](int w, int h, const uint8_t* p) { node->setOcclusionTexture(w, h, p); });
    withRgbaTexture(ev::getProperty(opts, "emissiveTexture"),
                    [&](int w, int h, const uint8_t* p) { node->setEmissiveTexture(w, h, p); });
}

void applyPosOpt(scene::SceneNode* node, Value opts) {
    std::vector<double> vec;
    if (readSceneDoubles(ev::getProperty(opts, "position"), vec) && vec.size() >= 3 &&
        std::isfinite(vec[0]) && std::isfinite(vec[1]) && std::isfinite(vec[2])) {
        node->setPosition(static_cast<float>(vec[0]), static_cast<float>(vec[1]), static_cast<float>(vec[2]));
    }
}

void applyNodeColor(scene::SceneNode* n, Value v) {
    float r = 1, g = 1, b = 1, a = 1;
    std::vector<double> d;
    bool ok = ev::isString(v) ? parseColorValue(v, r, g, b, a)
                              : (readSceneDoubles(v, d) && d.size() >= 3 &&
                                 (r = static_cast<float>(d[0]), g = static_cast<float>(d[1]),
                                  b = static_cast<float>(d[2]),
                                  a = d.size() >= 4 ? static_cast<float>(d[3]) : 1.0f, true));
    if (!ok) return;
    switch (n->type()) {
        case scene::SceneNode::Type::Light:
            static_cast<scene::LightNode*>(n)->setColor(r, g, b);
            break;
        case scene::SceneNode::Type::Mesh:
            static_cast<scene::MeshNode*>(n)->setColor(r, g, b, a);
            break;
        case scene::SceneNode::Type::InstancedMesh:
            static_cast<scene::InstancedMeshNode*>(n)->setColor(r, g, b, a);
            break;
        case scene::SceneNode::Type::Shape:
            static_cast<scene::ShapeNode*>(n)->setFillColor(bromath::Color{r, g, b, a});
            break;
        default:
            break;
    }
}

void applyNodeOpts(scene::SceneNode* node, Value optsIn, scene::SceneGraph* g = nullptr) {
    if (!node || !ev::isObject(optsIn)) return;
    const Rooted opts(optsIn);
    if (Value v = ev::getProperty(opts, "name"); !ev::isUndefined(v)) node->setName(hostDomString(v));

    std::vector<double> origVec;
    if (readSceneDoubles(ev::getProperty(opts, "origin"), origVec) && origVec.size() >= 3 &&
        std::isfinite(origVec[0]) && std::isfinite(origVec[1]) && std::isfinite(origVec[2])) {
        node->setOrigin(origVec[0], origVec[1], origVec[2]);
        if (g) node->rebaseOrigin(g->cameraOrigin());
    }

    auto pos = node->position();
    bool posDirty = false;
    auto axisPos = [&](const char* k, float& dst) {
        if (Value v = ev::getProperty(opts, k); ev::isNumber(v) && std::isfinite(ev::toDouble(v))) {
            dst = static_cast<float>(ev::toDouble(v));
            posDirty = true;
        }
    };
    axisPos("x", pos.x);
    axisPos("y", pos.y);
    axisPos("z", pos.z);
    if (posDirty) node->setPosition(pos);
    applyPosOpt(node, opts);

    std::vector<double> vec;
    if (Value v = ev::getProperty(opts, "rotation"); ev::isNumber(v) && std::isfinite(ev::toDouble(v))) {
        auto e = node->rotationEuler();
        node->setRotationEuler(e.x, e.y, static_cast<float>(ev::toDouble(v)));
    } else if (readSceneDoubles(v, vec)) {
        if (vec.size() >= 4 && std::isfinite(vec[0]) && std::isfinite(vec[1]) &&
            std::isfinite(vec[2]) && std::isfinite(vec[3])) {
            node->setRotation({static_cast<float>(vec[0]), static_cast<float>(vec[1]),
                               static_cast<float>(vec[2]), static_cast<float>(vec[3])});
        } else if (vec.size() == 3 && std::isfinite(vec[0]) && std::isfinite(vec[1]) && std::isfinite(vec[2])) {
            node->setRotationEuler(static_cast<float>(vec[0]), static_cast<float>(vec[1]), static_cast<float>(vec[2]));
        }
    }
    if (Value v = ev::getProperty(opts, "scale"); ev::isNumber(v) && std::isfinite(ev::toDouble(v))) {
        float s = static_cast<float>(ev::toDouble(v));
        node->setScale(s, s, s);
    } else if (readSceneDoubles(v, vec) && !vec.empty()) {
        float sx = static_cast<float>(vec[0]);
        float sy = vec.size() > 1 ? static_cast<float>(vec[1]) : 1.0f;
        float sz = vec.size() > 2 ? static_cast<float>(vec[2]) : 1.0f;
        if (std::isfinite(sx) && std::isfinite(sy) && std::isfinite(sz)) node->setScale(sx, sy, sz);
    }

    auto eulerAxis = [&](const char* k1, const char* k2, int axis) {
        Value v = ev::getProperty(opts, k1);
        if (ev::isUndefined(v)) v = ev::getProperty(opts, k2);
        if (ev::isNumber(v) && std::isfinite(ev::toDouble(v))) {
            auto e = node->rotationEuler();
            float f = static_cast<float>(ev::toDouble(v));
            node->setRotationEuler(axis == 0 ? f : e.x, axis == 1 ? f : e.y, axis == 2 ? f : e.z);
        }
    };
    eulerAxis("rx", "rotationX", 0);
    eulerAxis("ry", "rotationY", 1);
    eulerAxis("rz", "rotationZ", 2);

    Value colV = ev::getProperty(opts, "color");
    if (!ev::isUndefined(colV)) {
        if (!(ev::isObject(colV) && !hostIsArray(colV) && !ev::isTypedArray(colV))) applyNodeColor(node, colV);
    } else if (Value fillV = ev::getProperty(opts, "fill"); !ev::isUndefined(fillV)) {
        applyNodeColor(node, fillV);
    }

    auto* mn = node->type() == scene::SceneNode::Type::Mesh ? static_cast<scene::MeshNode*>(node) : nullptr;
    auto* im = node->type() == scene::SceneNode::Type::InstancedMesh ? static_cast<scene::InstancedMeshNode*>(node) : nullptr;
    auto* lt = node->type() == scene::SceneNode::Type::Light ? static_cast<scene::LightNode*>(node) : nullptr;
    auto* rp = node->type() == scene::SceneNode::Type::ReflectionProbe ? static_cast<scene::ReflectionProbeNode*>(node) : nullptr;
    auto* iv = node->type() == scene::SceneNode::Type::InteriorVolume ? static_cast<scene::InteriorVolumeNode*>(node) : nullptr;

    auto setMeshNum = [&](const char* k, auto fnM, auto fnI) {
        if (Value v = ev::getProperty(opts, k); ev::isNumber(v)) {
            float f = static_cast<float>(ev::toDouble(v));
            if (mn) (mn->*fnM)(f);
            else if (im) (im->*fnI)(f);
        }
    };
    setMeshNum("metallic", &scene::MeshNode::setMetallic, &scene::InstancedMeshNode::setMetallic);
    setMeshNum("roughness", &scene::MeshNode::setRoughness, &scene::InstancedMeshNode::setRoughness);
    setMeshNum("emissive", &scene::MeshNode::setEmissive, &scene::InstancedMeshNode::setEmissive);
    setMeshNum("cullMargin", &scene::MeshNode::setCullMargin, &scene::InstancedMeshNode::setCullMargin);

    if (Value v = ev::getProperty(opts, "castsShadow"); !ev::isUndefined(v)) {
        bool b = ev::toBool(v);
        if (lt) lt->setCastsShadow(b); else if (mn) mn->setCastsShadow(b); else if (im) im->setCastsShadow(b);
    }
    optFlag(opts, "receivesShadow", [&](bool b) { if (mn) mn->setReceivesShadow(b); else if (im) im->setReceivesShadow(b); });
    optFlag(opts, "visible", [&](bool b) { node->setVisible(b); });
    if (Value v = ev::getProperty(opts, "updateMode"); ev::isString(v) && rp) {
        rp->setUpdateMode(ev::toUtf8(v) == "manual" ? scene::ReflectionProbeNode::UpdateMode::Manual
                                                    : scene::ReflectionProbeNode::UpdateMode::Once);
    }
    optNum(opts, "resolution", [&](float f) { if (rp) rp->setResolution(satCast<int32_t>(f)); });
    optFlag(opts, "boxProjection", [&](bool b) { if (rp) rp->setBoxProjection(b); });
    optNum(opts, "intensity", [&](float f) { if (lt) lt->setIntensity(f); else if (rp) rp->setIntensity(f); });
    optNum(opts, "interior", [&](float f) { if (rp) rp->setInterior(f); });
    optNum(opts, "priority", [&](float f) { int32_t p = satCast<int32_t>(f); if (rp) rp->setPriority(p); else if (iv) iv->setPriority(p); });
    if (Value v = ev::getProperty(opts, "worldAnchor"); !ev::isUndefined(v)) {
        if (!ev::toBool(v)) node->clearWorldAnchor();
        else if (readSceneDoubles(v, vec) && vec.size() >= 3) {
            node->setWorldAnchor({static_cast<float>(vec[0]), static_cast<float>(vec[1]), static_cast<float>(vec[2])});
        }
    }
}

template <typename NodeT>
void applyCommonMeshOpts(NodeT* node, Value opts) {
    float cr = 1, cg = 1, cb = 1, ca = 1;
    if (parseColorValue(ev::getProperty(opts, "color"), cr, cg, cb, ca)) node->setColor(cr, cg, cb, ca);

    Value emissVal = ev::getProperty(opts, "emissive");
    const float emissive = ev::isNumber(emissVal) ? static_cast<float>(ev::toDouble(emissVal)) : 0.0f;
    if (ev::isNumber(emissVal)) node->setEmissive(emissive);
    float er = 1, eg = 1, eb = 1, ea = 1;
    if (parseColorValue(ev::getProperty(opts, "emissiveColor"), er, eg, eb, ea)) {
        node->setEmissiveColor(er, eg, eb);
    } else if (emissive > 0.0f) {
        const float* c = node->color();
        node->setEmissiveColor(c[0], c[1], c[2]);
    }

    optNum(opts, "metallic", [&](float v) { node->setMetallic(v); });
    optNum(opts, "roughness", [&](float v) { node->setRoughness(v); });
    optNum(opts, "alphaCutoff", [&](float v) { node->setAlphaCutoff(v); });
    optFlag(opts, "unlit", [&](bool v) { node->setUnlit(v); });
    optFlag(opts, "vertexColorTint", [&](bool v) { node->setVertexColorTint(v); });
    optFlag(opts, "castsShadow", [&](bool v) { node->setCastsShadow(v); });
    optFlag(opts, "shadowOnly", [&](bool v) { node->setShadowOnly(v); });
    if (Value v = ev::getProperty(opts, "shadowRange"); ev::isString(v)) node->setShadowRange(shadowRangeOf(ev::toUtf8(v)));
    optFlag(opts, "alphaToCoverage", [&](bool v) { node->setAlphaToCoverage(v); });
    optFlag(opts, "receivesShadow", [&](bool v) { node->setReceivesShadow(v); });
    optFlag(opts, "probed", [&](bool v) { node->setProbed(v); });
    optFlag(opts, "fleeting", [&](bool v) { node->setFleeting(v); });
    optFlag(opts, "restless", [&](bool v) { node->setRestless(v); });
    applyTexMaps(node, opts);
}

void applyMeshMaterialOpts(scene::MeshNode* node, Value optsIn) {
    const Rooted opts(optsIn);
    if (Value m = ev::getProperty(opts, "material"); ev::isObject(m)) {
        const Rooted mat(m);
        optNum(mat, "metallic", [&](float v) { node->setMetallic(v); });
        optNum(mat, "roughness", [&](float v) { node->setRoughness(v); });
    }
    applyCommonMeshOpts(node, opts);
    optFlag(opts, "flesh", [&](bool v) { node->setFlesh(v); });

    Value tsVal = ev::getProperty(opts, "twoSided");
    if (ev::isUndefined(tsVal)) tsVal = ev::getProperty(opts, "doubleSided");
    if (!ev::isUndefined(tsVal)) node->setTwoSided(ev::toBool(tsVal));
    optFlag(opts, "frontCull", [&](bool v) { node->setFrontCull(v); });
    if (Value cm = ev::getProperty(opts, "cullMode"); ev::isString(cm)) {
        const std::string s = ev::toUtf8(cm);
        if (s == "none") { node->setTwoSided(true); node->setFrontCull(false); }
        else if (s == "front") { node->setTwoSided(false); node->setFrontCull(true); }
        else { node->setTwoSided(false); node->setFrontCull(false); }
    }
    optNum(opts, "subsurface", [&](float v) { node->setSubsurface(v); });
    if (Value dm = ev::getProperty(opts, "drawMode"); ev::isString(dm)) {
        const std::string s = ev::toUtf8(dm);
        node->setDrawMode((s == "lines" || s == "line") ? scene::MeshNode::DrawMode::Lines
                                                        : scene::MeshNode::DrawMode::Triangles);
    }
    optNum(opts, "lineWidth", [&](float v) { node->setLineWidth(v); });
    Value wmVal = ev::getProperty(opts, "wind");
    if (ev::isBool(wmVal)) node->setWindMask(ev::toBool(wmVal) ? 1.0f : 0.0f);
    else if (ev::isNumber(wmVal)) node->setWindMask(static_cast<float>(ev::toDouble(wmVal)));

    Value dbVal = ev::getProperty(opts, "depthBias");
    if (ev::isNumber(dbVal)) node->setDepthBias(0.0f, static_cast<float>(ev::toDouble(dbVal)));
    else if (ev::isObject(dbVal)) {
        std::vector<float> db;
        if (readFloatVector(dbVal, db) && db.size() >= 2) node->setDepthBias(db[0], db[1]);
    }
}

void applyInstancedOpts(scene::InstancedMeshNode* node, Value optsIn) {
    const Rooted opts(optsIn);
    applyCommonMeshOpts(node, opts);
    optFlag(opts, "doubleSided", [&](bool v) { node->setDoubleSided(v); });
    Value acVal = ev::getProperty(opts, "atlasCols");
    Value arVal = ev::getProperty(opts, "atlasRows");
    if (ev::isNumber(acVal) || ev::isNumber(arVal)) {
        node->setAtlasGrid(ev::isNumber(acVal) ? satCast<int>(ev::toDouble(acVal)) : 1,
                           ev::isNumber(arVal) ? satCast<int>(ev::toDouble(arVal)) : 1);
    }
    optFlag(opts, "staticBatch", [&](bool v) { node->setStaticBatch(v); });
}

void readOrBuildMeshData(Value opts, bromesh::MeshData& meshData) {
    const Rooted posVal(ev::getProperty(opts, "positions"));
    const Rooted idxVal(ev::getProperty(opts, "indices"));
    bool hasRaw = false;
    if (!ev::isUndefined(posVal) && !ev::isUndefined(idxVal) &&
        readFloatVector(posVal, meshData.positions) && readU32Vector(idxVal, meshData.indices)) {
        readFloatVector(ev::getProperty(opts, "normals"), meshData.normals);
        readFloatVector(ev::getProperty(opts, "colors"), meshData.colors);
        readFloatVector(ev::getProperty(opts, "uvs"), meshData.uvs);
        readFloatVector(ev::getProperty(opts, "tangents"), meshData.tangents);
        readFloatVector(ev::getProperty(opts, "vegetation"), meshData.vegetation);
        hasRaw = true;
    }
    const Rooted meshProp(ev::getProperty(opts, "mesh"));
    if (!hasRaw && meshData.positions.empty()) {
        Value dataProp = ev::getProperty(opts, "data");
        for (Value cand : {meshProp.get(), dataProp}) {
            if (!ev::isObject(cand)) continue;
            if (const auto* md = bromesh::api::meshDataOf(cand)) {
                meshData = *md;
                hasRaw = true;
                break;
            }
        }
    }
    if (!hasRaw && meshData.positions.empty()) {
        std::string meshType = ev::isString(meshProp) ? ev::toUtf8(meshProp) : "box";
        auto countOpt = [&](const char* k, float def) -> int {
            return std::min(satCast<int>(optFloat(opts, k, def)), kMaxPrimitiveAxis);
        };
        auto halfHeight = [&]() -> float {
            Value hh = ev::getProperty(opts, "halfHeight");
            if (ev::isNumber(hh)) return static_cast<float>(ev::toDouble(hh));
            Value h = ev::getProperty(opts, "height");
            return ev::isNumber(h) ? static_cast<float>(ev::toDouble(h)) * 0.5f : 0.5f;
        };
        if (meshType == "sphere") {
            meshData = bromesh::sphere(optFloat(opts, "radius", 0.5f), countOpt("segments", 16), countOpt("rings", 12));
        } else if (meshType == "cylinder") {
            meshData = bromesh::cylinder(optFloat(opts, "radius", 0.5f), halfHeight(), countOpt("segments", 16));
        } else if (meshType == "capsule") {
            meshData = bromesh::capsule(optFloat(opts, "radius", 0.5f), halfHeight(), countOpt("segments", 16), countOpt("rings", 8));
        } else if (meshType == "plane") {
            meshData = bromesh::plane(optFloat(opts, "halfW", 5.0f), optFloat(opts, "halfD", 5.0f),
                                      countOpt("subdivX", 1), countOpt("subdivZ", 1));
        } else if (meshType == "torus") {
            // `segments` names the count around, as it does for the sphere and cylinder.
            meshData = bromesh::torus(optFloat(opts, "majorRadius", 1.0f), optFloat(opts, "minorRadius", 0.3f),
                                      countOpt("majorSegments", static_cast<float>(countOpt("segments", 24))),
                                      countOpt("minorSegments", 12));
        } else {
            meshData = bromesh::box(optFloat(opts, "halfW", 0.5f), optFloat(opts, "halfH", 0.5f), optFloat(opts, "halfD", 0.5f));
        }
    }
}

bromath::Color particleColorFromValue(Value vIn) {
    const Rooted v(vIn);
    std::vector<float> arr;
    if (readSceneFloats(v, arr) && arr.size() >= 3) {
        return {arr[0], arr[1], arr[2], arr.size() >= 4 ? arr[3] : 1.0f};
    }
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        if (s.size() == 7 && s[0] == '#') {
            int r = std::stoi(s.substr(1, 2), nullptr, 16);
            int g = std::stoi(s.substr(3, 2), nullptr, 16);
            int b = std::stoi(s.substr(5, 2), nullptr, 16);
            return {bromath::csrgbToLinear(r / 255.0f), bromath::csrgbToLinear(g / 255.0f),
                    bromath::csrgbToLinear(b / 255.0f), 1.0f};
        }
    }
    return {1.0f, 1.0f, 1.0f, 1.0f};
}

// ---- Factory implementations ----------------------------------------------

Value createGeometry(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    const auto* md = (!args.empty()) ? bromesh::api::meshDataOf(args[0]) : nullptr;
    if (!g || !md) return ev::throwTypeError("bro.scene.SceneGraph.prototype.createGeometry: takes a Mesh");
    bromesh::MeshData mesh = *md;
    if (mesh.normals.empty() && !mesh.positions.empty()) bromesh::computeNormals(mesh);
    // { skin }: skinned geometry, for skinned meshes and creatures (and their levels of detail).
    const bromesh::SkinData* skin = nullptr;
    if (args.size() > 1 && ev::isObject(args[1])) {
        Value skinVal = ev::getProperty(args[1], "skin");
        if (!ev::isUndefined(skinVal)) {
            skin = ev::isObject(skinVal) ? bromesh::api::skinDataOf(skinVal) : nullptr;
            if (!skin) return ev::throwTypeError("bro.scene.SceneGraph.prototype.createGeometry: 'skin' must be a SkinData");
        }
    }
    uint32_t id = g->createGeometry(std::move(mesh), skin);
    if (!id) return ev::throwTypeError(skin ? "bro.scene.SceneGraph.prototype.createGeometry: the skin does not fit the mesh (four weights and joints a vertex, at most 256 bones)"
                                            : "bro.scene.SceneGraph.prototype.createGeometry: takes a Mesh");

    std::weak_ptr<scene::SceneGraph::LivenessToken> tok = g->livenessToken();
    ev::ObjectBuilder ob;
    ob.set("id", id);
    ob.def("release", 0, [tok, id](Value, std::span<const Value>) -> Value {
        if (auto t = tok.lock(); t && t->graph) t->graph->releaseGeometry(id);
        return ev::undefined();
    });
    return ev::freeze(ob.get());
}

Value createMesh(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g || !g->root()) return ev::undefined();
    Rooted opts(args.empty() ? ev::undefined() : args[0]);
    if (ev::isString(opts)) {
        ev::ObjectBuilder ob;
        ob.set("mesh", opts.get());
        opts.set(ob.get());
    }
    auto* node = g->createMesh();
    if (!node) return ev::undefined();
    g->root()->addChild(node);

    bromesh::MeshData meshData;
    if (ev::isObject(opts)) {
        if (ev::toBool(ev::getProperty(opts, "volume"))) node->setVolume(true);
        if (const Rooted geoVal(ev::getProperty(opts, "geometry")); ev::isObject(geoVal)) {
            Value idVal = ev::getProperty(geoVal, "id");
            auto geometry = ev::isNumber(idVal) ? g->geometry(static_cast<uint32_t>(ev::toDouble(idVal))) : nullptr;
            if (geometry) {
                node->setGeometry(std::move(geometry));
                applyMeshMaterialOpts(node, opts);
                applyNodeOpts(node, opts, g);
                return applySceneNodeExtras(wrapSceneNodeValue(node, g), opts);
            }
            LOG_WARN("createMesh: its geometry was released (drawing a box)");
        }
        readOrBuildMeshData(opts, meshData);
        if (meshData.normals.empty() && !meshData.positions.empty()) bromesh::computeNormals(meshData);
        node->setMesh(std::move(meshData));
        applyMeshMaterialOpts(node, opts);
        applyNodeOpts(node, opts, g);
    } else {
        meshData = bromesh::box(0.5f, 0.5f, 0.5f);
        if (meshData.normals.empty()) bromesh::computeNormals(meshData);
        node->setMesh(std::move(meshData));
    }
    return applySceneNodeExtras(wrapSceneNodeValue(node, g), opts);
}

Value createVolume(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    if (!ev::isObject(opts) || !ev::isString(ev::getProperty(opts, "module")) ||
        ev::toUtf8(ev::getProperty(opts, "module")).empty()) {
        return ev::throwTypeError("createVolume: takes { module, file, modules, uniforms }, a brokernel module defining volume");
    }
    if (!g || !g->root()) return ev::undefined();
    auto* node = g->createMesh();
    if (!node) return ev::undefined();
    g->root()->addChild(node);
    node->setVolume(true);
    bromesh::MeshData meshData = bromesh::box(0.5f, 0.5f, 0.5f);
    if (meshData.normals.empty()) bromesh::computeNormals(meshData);
    node->setMesh(std::move(meshData));
    if (Value nv = ev::getProperty(opts, "name"); !ev::isUndefined(nv)) node->setName(hostDomString(nv));
    return applySceneNodeExtras(wrapSceneNodeValue(node, g), opts);
}

Value createSkinnedMesh(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g || !g->root()) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    if (!ev::isObject(opts)) return ev::throwTypeError("createSkinnedMesh: options object with 'skin' is required");
    // Skinned geometry (createGeometry(mesh, { skin })), shared with other nodes, and levels of it.
    auto geometryOf = [&](Value v) -> std::shared_ptr<const scene::SharedGeometry> {
        if (!ev::isObject(v)) return nullptr;
        Value idVal = ev::getProperty(v, "id");
        auto geo = ev::isNumber(idVal) ? g->geometry(static_cast<uint32_t>(ev::toDouble(idVal))) : nullptr;
        return geo && geo->skinned() ? geo : nullptr;
    };
    std::shared_ptr<const scene::SharedGeometry> geometry;
    if (const Rooted geoVal(ev::getProperty(opts, "geometry")); !ev::isUndefined(geoVal)) {
        geometry = geometryOf(geoVal);
        if (!geometry) return ev::throwTypeError("createSkinnedMesh: 'geometry' must be skinned geometry (createGeometry(mesh, { skin })) not yet released");
    }
    std::vector<scene::MeshNode::LodLevel> levels;
    if (const Rooted lodsVal(ev::getProperty(opts, "lods")); ev::isObject(lodsVal)) {
        Value lenV = ev::getProperty(lodsVal, "length");
        uint32_t n = 0;
        if (!ev::isNumber(lenV) || !lengthWithin(ev::toDouble(lenV), kMaxHostListLength, n))
            return ev::throwTypeError("createSkinnedMesh: 'lods' is an array of { geometry, maxDist }");
        for (uint32_t i = 0; i < n; ++i) {
            const Rooted item(ev::getElement(lodsVal, i));
            scene::MeshNode::LodLevel lv;
            lv.geometry = ev::isObject(item) ? geometryOf(ev::getProperty(item, "geometry")) : nullptr;
            if (!lv.geometry) return ev::throwTypeError("createSkinnedMesh: each of 'lods' is { geometry, maxDist }, its geometry skinned");
            Value md = ev::getProperty(item, "maxDist");
            lv.maxDist = ev::isNumber(md) ? static_cast<float>(ev::toDouble(md)) : std::numeric_limits<float>::infinity();
            if (lv.geometry->skin.bones != (geometry ? geometry : levels.empty() ? lv.geometry : levels[0].geometry)->skin.bones)
                return ev::throwTypeError("createSkinnedMesh: every level's skin must name the same bones");
            levels.push_back(std::move(lv));
        }
        if (!geometry && !levels.empty()) geometry = levels[0].geometry;
    }
    auto* node = g->createSkinnedMesh();
    if (geometry) {
        g->root()->addChild(node);
        node->setSkinnedGeometry(geometry);
        if (!levels.empty()) node->setLodMeshes(std::move(levels));
    } else {
        Value skinVal = ev::getProperty(opts, "skin");
        const auto* sd = ev::isObject(skinVal) ? bromesh::api::skinDataOf(skinVal) : nullptr;
        if (!sd) {
            g->destroyNode(node);
            return ev::throwTypeError("createSkinnedMesh: 'skin' option (SkinData) is required");
        }
        bromesh::MeshData meshData;
        readOrBuildMeshData(opts, meshData);
        if (sd->boneWeights.size() / 4 != meshData.positions.size() / 3) {
            g->destroyNode(node);
            return ev::throwTypeError("createSkinnedMesh: skin vertex count does not match mesh vertex count");
        }
        g->root()->addChild(node);
        if (meshData.normals.empty() && !meshData.positions.empty()) bromesh::computeNormals(meshData);
        node->setMesh(std::move(meshData));
        node->setSkin(*sd);
    }

    // { coat: { length, shells, density, maxDist } }: shells of hair (MeshNode::Coat).
    if (const Rooted coatVal(ev::getProperty(opts, "coat")); ev::isObject(coatVal)) {
        scene::MeshNode::Coat c;
        auto num = [&](const char* k, float def) {
            Value v = ev::getProperty(coatVal, k);
            const double d = ev::isNumber(v) ? ev::toDouble(v) : def;
            return std::isfinite(d) ? static_cast<float>(d) : def;
        };
        c.length = std::clamp(num("length", 0.01f), 0.0f, 0.999f);
        c.shells = static_cast<int>(std::clamp(num("shells", 12.0f), 1.0f, 63.0f));
        c.density = std::clamp(num("density", 300.0f), 10.0f, 2550.0f);
        c.maxDist = std::max(0.0f, num("maxDist", 12.0f));
        node->setCoat(c);
    }
    if (Value skelProp = ev::getProperty(opts, "skeleton"); ev::isObject(skelProp)) {
        if (const auto* skel = bromesh::api::skeletonOf(skelProp)) {
            node->ensurePlayer().setSkeleton(std::make_shared<bromesh::Skeleton>(*skel));
        }
    }
    applyMeshMaterialOpts(node, opts);
    applyNodeOpts(node, opts, g);
    if (Value nameVal = ev::getProperty(opts, "name"); ev::isString(nameVal)) node->setName(ev::toUtf8(nameVal));
    return applySceneNodeExtras(wrapSceneNodeValue(node, g), opts);
}

Value createInstancedMesh(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g || !g->root()) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    auto* node = g->createInstancedMesh();
    g->root()->addChild(node);
    if (ev::isObject(opts)) {
        if (Value meshProp = ev::getProperty(opts, "mesh"); ev::isObject(meshProp)) {
            if (const auto* srcMesh = bromesh::api::meshDataOf(meshProp)) node->setMesh(*srcMesh);
        }
        applyInstancedOpts(node, opts);
        optFlag(opts, "followInstances", [&](bool v) { node->setFollowInstances(v); });
        applyNodeOpts(node, opts, g);
        if (Value instV = ev::getProperty(opts, "instances"); ev::toBool(instV)) {
            std::vector<float> f32;
            readSceneFloats(instV, f32);
            if (!f32.empty() && f32.size() % 16 != 0 && f32.size() % 9 == 0) {
                node->setInstancesFromPosQuatScale(f32.data(), f32.size() / 9);
            } else {
                static float none = 0.0f;
                node->setInstances(f32.empty() ? &none : f32.data(), f32.size() / 16);
            }
        }
        if (Value itfV = ev::getProperty(opts, "instancesFromTransforms"); ev::toBool(itfV)) {
            std::vector<float> f32;
            if (readSceneFloats(itfV, f32) && f32.size() >= 9) {
                node->setInstancesFromPosQuatScale(f32.data(), f32.size() / 9);
            }
        }
    }
    const Rooted wrapped(applySceneNodeExtras(wrapSceneNodeValue(node, g), opts));
    if (ev::isObject(opts)) {
        Value lodsV = ev::getProperty(opts, "lods");
        if (!ev::isUndefined(lodsV)) {
            bool failed = false;
            Value res = applyInstancedLodMeshes(wrapped, lodsV, &failed);
            if (failed) {
                g->destroyNode(node);
                return res;
            }
        }
    }
    return wrapped.get();
}

Value createShape(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    auto* node = g->createShape();
    if (ev::isObject(opts)) {
        if (Value v = ev::getProperty(opts, "name"); ev::isString(v)) node->setName(ev::toUtf8(v));
        if (Value v = ev::getProperty(opts, "shape"); ev::isString(v)) {
            const std::string s = ev::toUtf8(v);
            using S = scene::ShapeNode::Shape;
            if (s == "rect") node->setShape(S::Rect);
            else if (s == "roundrect" || s == "roundRect") node->setShape(S::RoundRect);
            else if (s == "circle") node->setShape(S::Circle);
            else if (s == "ellipse") node->setShape(S::Ellipse);
            else if (s == "polygon") node->setShape(S::Polygon);
            else if (s == "line") node->setShape(S::Line);
        }
        if (hasProp(opts, "width") || hasProp(opts, "height")) node->setSize(optFloat(opts, "width", 0.0f), optFloat(opts, "height", 0.0f));
        if (Value v = ev::getProperty(opts, "radius"); ev::isNumber(v)) node->setRadius(static_cast<float>(ev::toDouble(v)));
        if (Value v = ev::getProperty(opts, "cornerRadius"); ev::isNumber(v)) node->setCornerRadius(static_cast<float>(ev::toDouble(v)));
        if (hasProp(opts, "radiusX") || hasProp(opts, "radiusY")) node->setRadii(optFloat(opts, "radiusX", 0.0f), optFloat(opts, "radiusY", 0.0f));
        if (Value v = ev::getProperty(opts, "fill"); ev::isString(v)) {
            float r = 1, gr = 1, b = 1, a = 1;
            if (parseHexOrCssColor(ev::toUtf8(v), r, gr, b, a)) node->setFillColor({r, gr, b, a});
        }
        if (Value v = ev::getProperty(opts, "stroke"); ev::isString(v)) {
            float r = 1, gr = 1, b = 1, a = 1;
            if (parseHexOrCssColor(ev::toUtf8(v), r, gr, b, a)) node->setStrokeColor({r, gr, b, a});
        }
        if (Value v = ev::getProperty(opts, "strokeWidth"); ev::isNumber(v)) {
            node->setStrokeWidth(static_cast<float>(ev::toDouble(v)));
            node->setHasStroke(true);
        }
        if (hasProp(opts, "anchorX") || hasProp(opts, "anchorY")) node->setAnchor(optFloat(opts, "anchorX", 0.5f), optFloat(opts, "anchorY", 0.5f));
        std::vector<float> pts;
        if (readSceneFloats(ev::getProperty(opts, "points"), pts)) node->setPoints(pts);
        std::vector<float> wa;
        if (readSceneFloats(ev::getProperty(opts, "worldAnchor"), wa) && wa.size() >= 3) node->setWorldAnchor({wa[0], wa[1], wa[2]});
        if (Value v = ev::getProperty(opts, "billboard"); ev::isString(v)) {
            std::string m = ev::toUtf8(v);
            node->setBillboardMode((m == "ylock" || m == "yLock") ? scene::SceneNode::BillboardMode::YLock
                                                                : scene::SceneNode::BillboardMode::Full);
        }
    }
    g->root()->addChild(node);
    applyNodeOpts(node, opts, g);
    return applySceneNodeExtras(wrapSceneNodeValue(node, g), opts);
}

Value createSprite(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    auto* node = g->createSprite();
    if (ev::isObject(opts)) {
        if (Value shV = ev::getProperty(opts, "sheet"); ev::isObject(shV)) {
            const Rooted s(shV);
            auto intOr = [&](const char* k, int def) {
                Value v = ev::getProperty(s, k);
                return ev::isNumber(v) ? satCast<int>(ev::toDouble(v)) : def;
            };
            node->setSheetGrid(intOr("frameWidth", 0), intOr("frameHeight", 0), intOr("columns", 1), intOr("rows", 1));
            if (Value frV = ev::getProperty(s, "frames"); ev::isObject(frV)) {
                const Rooted frArr(frV);
                Value lenV = ev::getProperty(frArr, "length");
                if (ev::isNumber(lenV)) {
                    int32_t n = std::max(0, satCast<int32_t>(ev::toDouble(lenV)));
                    std::vector<scene::SpriteNode::Frame> frames;
                    frames.reserve(static_cast<size_t>(n));
                    for (int32_t i = 0; i < n; ++i) {
                        const Rooted f(ev::getElement(frArr, static_cast<uint32_t>(i)));
                        if (ev::isObject(f)) {
                            frames.push_back({optFloat(f, "x", 0.0f), optFloat(f, "y", 0.0f),
                                              optFloat(f, "w", 0.0f), optFloat(f, "h", 0.0f)});
                        }
                    }
                    node->setSheetFrames(std::move(frames));
                }
            }
        }
        if (Value animsV = ev::getProperty(opts, "animations"); ev::isObject(animsV)) {
            const Rooted anims(animsV);
            for (const std::string& key : objectKeys(anims)) {
                const Rooted specObj(ev::getProperty(anims, key));
                if (!ev::isObject(specObj)) continue;
                scene::SpriteNode::AnimationSpec spec;
                spec.fps = optFloat(specObj, "fps", 12.0f);
                Value loopV = ev::getProperty(specObj, "loop");
                spec.loop = ev::isBool(loopV) ? ev::toBool(loopV) : true;
                if (Value nextV = ev::getProperty(specObj, "next"); ev::isString(nextV)) spec.next = ev::toUtf8(nextV);
                std::vector<double> fNums;
                if (readSceneDoubles(ev::getProperty(specObj, "frames"), fNums)) {
                    for (double d : fNums) spec.frames.push_back(satCast<int>(d));
                }
                node->addAnimation(key, std::move(spec));
            }
        }
        if (Value v = ev::getProperty(opts, "name"); ev::isString(v)) node->setName(ev::toUtf8(v));
        if (Value v = ev::getProperty(opts, "src"); ev::isString(v)) node->setImagePath(readableAssetPath(ev::toUtf8(v)));
        if (hasProp(opts, "width") || hasProp(opts, "height")) node->setSize(optFloat(opts, "width", 0.0f), optFloat(opts, "height", 0.0f));
        if (Value v = ev::getProperty(opts, "opacity"); ev::isNumber(v)) node->setOpacity(static_cast<float>(ev::toDouble(v)));
        if (hasProp(opts, "anchorX") || hasProp(opts, "anchorY")) node->setAnchor(optFloat(opts, "anchorX", 0.5f), optFloat(opts, "anchorY", 0.5f));
        if (Value v = ev::getProperty(opts, "play"); ev::isString(v)) node->play(ev::toUtf8(v));
    }
    g->root()->addChild(node);
    applyNodeOpts(node, opts, g);
    return applySceneNodeExtras(wrapSceneNodeValue(node, g), opts);
}

Value createParticles3D(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    auto* node = g->createParticles3D();
    if (ev::isObject(opts)) {
        if (Value v = ev::getProperty(opts, "name"); ev::isString(v)) node->setName(ev::toUtf8(v));
        if (Value v = ev::getProperty(opts, "seed"); ev::isNumber(v)) node->setSeed(static_cast<uint64_t>(ev::toDouble(v)));
        if (Value v = ev::getProperty(opts, "rate"); ev::isNumber(v)) node->setRate(static_cast<float>(ev::toDouble(v)));
        if (Value v = ev::getProperty(opts, "lifetime"); ev::isNumber(v)) {
            float lt = static_cast<float>(ev::toDouble(v));
            node->setLifetime(lt, lt);
        } else if (ev::isObject(v)) {
            const Rooted r(v);
            node->setLifetime(optFloat(r, "min", 0.5f), optFloat(r, "max", 1.0f));
        }
        if (Value v = ev::getProperty(opts, "size"); ev::isNumber(v)) {
            float s = static_cast<float>(ev::toDouble(v));
            node->setSize(s, s);
        } else if (ev::isObject(v)) {
            const Rooted r(v);
            node->setSize(optFloat(r, "start", 0.2f), optFloat(r, "end", 0.2f));
        }
        applyPosOpt(node, opts);
        if (Value v = ev::getProperty(opts, "maxParticles"); ev::isNumber(v)) node->setMaxParticles(satCast<int>(ev::toDouble(v)));
        Value texV = ev::getProperty(opts, "texture");
        if (ev::isString(texV)) {
            const std::string tex = ev::toUtf8(texV);
            requirePathAccess(tex, false);
            node->setTexturePath(tex);
        }
        if (Value v = ev::getProperty(opts, "softness"); ev::isNumber(v)) node->setSoftness(static_cast<float>(ev::toDouble(v)));
        if (Value v = ev::getProperty(opts, "duration"); ev::isNumber(v)) {
            Value lv = ev::getProperty(opts, "loop");
            node->setDuration(static_cast<float>(ev::toDouble(v)), ev::isBool(lv) && ev::toBool(lv));
        }
        if (Value v = ev::getProperty(opts, "blend"); ev::isString(v)) {
            node->setBlend(ev::toUtf8(v) == "additive" ? scene::Particles3DNode::Blend::Additive
                                                      : scene::Particles3DNode::Blend::Normal);
        }
        if (Value v = ev::getProperty(opts, "space"); ev::isString(v)) {
            node->setSpace(ev::toUtf8(v) == "local" ? scene::Particles3DNode::SimSpace::Local
                                                    : scene::Particles3DNode::SimSpace::World);
        }
        std::vector<float> vec;
        if (readSceneFloats(ev::getProperty(opts, "gravity"), vec) && vec.size() >= 3) node->setGravity({vec[0], vec[1], vec[2]});
        if (Value v = ev::getProperty(opts, "drag"); ev::isNumber(v)) node->setDrag(static_cast<float>(ev::toDouble(v)));
        if (Value v = ev::getProperty(opts, "velocity"); ev::isObject(v)) {
            const Rooted vel(v);
            node->setSpeed(optFloat(vel, "speed", 1.0f), optFloat(vel, "speedSpread", 0.0f));
            bromath::Vec3 dir{0, 1, 0};
            if (readSceneFloats(ev::getProperty(vel, "direction"), vec) && vec.size() >= 3) dir = {vec[0], vec[1], vec[2]};
            node->setDirection(dir, optFloat(vel, "spread", 0.0f));
        }
        if (Value v = ev::getProperty(opts, "rotation"); ev::isObject(v)) {
            const Rooted r(v);
            node->setRotation(optFloat(r, "start", 0.0f), optFloat(r, "spinSpeed", 0.0f), optFloat(r, "spinSpread", 0.0f));
        }
        if (Value v = ev::getProperty(opts, "shape"); ev::isObject(v)) {
            const Rooted sh(v);
            Value tv = ev::getProperty(sh, "type");
            std::string type = ev::isString(tv) ? ev::toUtf8(tv) : "point";
            if (type == "sphere") node->setShape(scene::Particles3DNode::EmitterShape::Sphere);
            else if (type == "hemisphere") node->setShape(scene::Particles3DNode::EmitterShape::Hemisphere);
            else if (type == "box") node->setShape(scene::Particles3DNode::EmitterShape::Box);
            else if (type == "cone") node->setShape(scene::Particles3DNode::EmitterShape::Cone);
            else node->setShape(scene::Particles3DNode::EmitterShape::Point);
            if (Value rv = ev::getProperty(sh, "radius"); ev::isNumber(rv)) {
                const float rad = static_cast<float>(ev::toDouble(rv));
                node->setShapeRadius(rad);
                // A box given a radius is a cube that far out on each axis.
                if (type == "box") node->setShapeExtents({rad, rad, rad});
            }
            // A box's own half-size on each axis (a flat slab of air over a floor, say).
            if (std::vector<float> he; readSceneFloats(ev::getProperty(sh, "halfExtents"), he) && he.size() >= 3)
                node->setShapeExtents({std::max(0.0f, he[0]), std::max(0.0f, he[1]), std::max(0.0f, he[2])});
        }
        if (Value v = ev::getProperty(opts, "color"); ev::isObject(v)) {
            const Rooted c(v);
            Value sv = ev::getProperty(c, "start");
            bromath::Color st = !ev::isUndefined(sv) ? particleColorFromValue(sv) : bromath::Color{1, 1, 1, 1};
            Value evV = ev::getProperty(c, "end");
            node->setColors(st, !ev::isUndefined(evV) ? particleColorFromValue(evV) : st);
        }
        if (Value v = ev::getProperty(opts, "burst"); ev::isNumber(v)) node->burst(satCast<int>(ev::toDouble(v)));
        Value ap = ev::getProperty(opts, "autoplay");
        if (!ev::isBool(ap) || ev::toBool(ap)) node->play();

        applyNodeOpts(node, opts, g);
        if (ev::isObject(texV)) withRgbaTexture(texV, [&](int w, int h, const uint8_t* p) { node->setTexturePixels(w, h, p); });
        if (Value fin = ev::getProperty(opts, "onFinished"); ev::isFunction(fin)) {
            auto fnRef = std::make_shared<ev::Persistent>(fin);
            node->setOnFinished([fnRef]() {
                if (fnRef && ev::isFunction(fnRef->get())) ev::call(fnRef->get(), ev::undefined(), {});
            });
        }
    }
    g->root()->addChild(node);
    return wrapSceneNodeValue(node, g);
}

Value createGaussianSplat(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g || !g->root()) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    auto* node = g->createGaussianSplat();
    g->root()->addChild(node);

    auto loadPly = [&](const std::string& path) {
        requirePathAccess(path, false);
        auto cloud = bromesh::loadSplatPLY(path);
        if (!cloud.empty()) node->setCloud(std::move(cloud));
    };
    if (ev::isString(opts)) {
        loadPly(ev::toUtf8(opts));
    } else if (ev::isObject(opts)) {
        if (Value p = ev::getProperty(opts, "path"); ev::isString(p)) {
            std::string path = ev::toUtf8(p);
            if (!path.empty()) loadPly(path);
        }
        if (Value cV = ev::getProperty(opts, "cloud"); ev::isObject(cV)) {
            const Rooted c(cV);
            bromesh::GaussianSplatCloud cloud;
            readSceneFloats(ev::getProperty(c, "positions"), cloud.positions);
            readSceneFloats(ev::getProperty(c, "scales"), cloud.scales);
            readSceneFloats(ev::getProperty(c, "rotations"), cloud.rotations);
            readSceneFloats(ev::getProperty(c, "opacities"), cloud.opacities);
            readSceneFloats(ev::getProperty(c, "sh"), cloud.sh);
            Value degV = ev::getProperty(c, "shDegree");
            cloud.shDegree = std::clamp(ev::isNumber(degV) ? satCast<int32_t>(ev::toDouble(degV)) : 0, 0, 3);
            const size_t count = cloud.count();
            if (!cloud.empty() &&
                (cloud.positions.size() % 3 != 0 || cloud.scales.size() != count * 3 ||
                 cloud.rotations.size() != count * 4 || cloud.opacities.size() != count ||
                 cloud.sh.size() != count * static_cast<size_t>(cloud.shStride()))) {
                return ev::throwTypeError(
                    "setCloud: positions (N*3), scales (N*3), rotations (N*4), "
                    "opacities (N) and sh (N*(shDegree+1)^2*3) must all describe the same N splats");
            }
            node->setCloud(std::move(cloud));
        }
        if (Value bV = ev::getProperty(opts, "buffer"); ev::isObject(bV)) {
            const Rooted bufRoot(bV);
            std::shared_ptr<render::ComputeBuffer> cb = computeBufferOf(bufRoot);
            size_t inferredCount = 0;
            if (!cb) {
                brotensor::Tensor* t = brotensor::api::getTensorFromHandle(bufRoot);
                if (!t) {
                    if (auto innerCb = computeBufferOf(ev::getProperty(bufRoot, "buffer"))) {
                        cb = std::move(innerCb);
                        if (auto* st = brotensor::api::getTensorFromHandle(ev::getProperty(bufRoot, "tensor"))) {
                            if (st->cols == 16 && st->rows > 0) inferredCount = static_cast<size_t>(st->rows);
                        }
                    } else {
                        t = brotensor::api::getTensorFromHandle(ev::getProperty(bufRoot, "tensor"));
                    }
                }
                if (!cb && t && t->cols == 16 && t->rows > 0 && t->dtype == brotensor::Dtype::FP32) {
                    inferredCount = static_cast<size_t>(t->rows);
                    cb = lookupSharedComputeBufferForTensor(*t);
                    if (!cb) {
                        auto* comp = engineCompute();
                        auto* vkCtx = engineVulkanContext();
                        std::string err;
                        const size_t nbytes = static_cast<size_t>(t->rows) * 16u * sizeof(float);
                        if (comp && vkCtx) {
                            cb = comp->createBuffer(nbytes, &err);
                            if (cb) {
                                comp->flush();
                                if (!copyTensorToComputeBuffer(vkCtx, *t, *cb, 0, nbytes, &err)) cb.reset();
                            }
                        }
                    }
                }
            }
            if (!cb) {
                return ev::throwTypeError(
                    "createGaussianSplat: buffer must be a KernelBuffer, SharedBuffer, or (N, 16) FP32 GpuTensor");
            }
            size_t count = inferredCount;
            if (Value cntV = ev::getProperty(opts, "count"); ev::isNumber(cntV)) {
                count = static_cast<size_t>(std::max(0.0, ev::toDouble(cntV)));
            } else if (count == 0) {
                count = static_cast<size_t>(cb->size() / (16u * sizeof(float)));
            }
            if (count > 0 && cb->size() < static_cast<VkDeviceSize>(count) * 16u * sizeof(float)) {
                return ev::throwRangeError("createGaussianSplat: buffer too small for count * 16 floats");
            }
            std::optional<bromath::AABB3> bounds;
            float maxSigma = 1.0f;
            if (Value bndV = ev::getProperty(opts, "bounds"); ev::isObject(bndV)) {
                const Rooted bndRoot(bndV);
                std::vector<float> lo, hi;
                if (readSceneFloats(ev::getProperty(bndRoot, "min"), lo) && lo.size() >= 3 &&
                    readSceneFloats(ev::getProperty(bndRoot, "max"), hi) && hi.size() >= 3) {
                    bounds = bromath::AABB3{{lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]}};
                }
                if (Value msV = ev::getProperty(bndRoot, "maxSigma"); ev::isNumber(msV) && ev::toDouble(msV) > 0.0) {
                    maxSigma = static_cast<float>(ev::toDouble(msV));
                }
            }
            node->setExternalSplatBuffer(std::move(cb), count, bounds, maxSigma);
        }
        applyNodeOpts(node, opts, g);
    }
    return wrapSceneNodeValue(node, g);
}

}  // namespace

Value createSkinnedMeshValue(Value self, std::span<const Value> args) { return createSkinnedMesh(self, args); }

void installSceneFactoryMethods(ev::ClassBinding<HostSceneGraphCell>& sg) {
    sg.rawMethod("createGeometry", 1, createGeometry)
      .rawMethod("createMesh", 1, createMesh)
      .rawMethod("createVolume", 1, createVolume)
      .rawMethod("createSkinnedMesh", 1, createSkinnedMesh)
      .rawMethod("createCreature", 1, createCreatureValue)
      .rawMethod("createInstancedMesh", 1, createInstancedMesh)
      .rawMethod("createShape", 1, createShape)
      .rawMethod("createSprite", 1, createSprite)
      .rawMethod("createParticles3D", 1, createParticles3D)
      .rawMethod("createGaussianSplat", 1, createGaussianSplat);
}

}  // namespace bro::bronze_host
