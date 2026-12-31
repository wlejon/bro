// native_scene_factories.cpp — SceneGraph node creation factories.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/native_scene_factory_opts.h"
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

namespace bro::bronze_host::scene_factory {

void applyNodeOpts(scene::SceneNode* node, Value optsIn, scene::SceneGraph* g) {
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

} // namespace bro::bronze_host::scene_factory

namespace bro::bronze_host {
namespace {

using namespace scene_factory;
inline constexpr int kMaxPrimitiveAxis = 4096;

/** A light of its own written as elsewhere ({ emissive: colour, emissiveIntensity }) would be passed over, and it drawn dark. */
bool misspeltEmissive(Value opts) {
    if (!ev::isObject(opts)) return false;
    const Value e = ev::getProperty(opts, "emissive");
    return (!ev::isUndefined(e) && !ev::isNumber(e)) || !ev::isUndefined(ev::getProperty(opts, "emissiveIntensity"));
}
constexpr const char* kMisspeltEmissive = ": 'emissive' is a number, how bright; its colour is 'emissiveColor' (there is no 'emissiveIntensity')";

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
    if constexpr (std::is_base_of_v<scene::MeshNode, NodeT>)
        if (Value v = ev::getProperty(opts, "rays"); ev::isString(v)) node->setRays(raysOf(ev::toUtf8(v)));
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
    optFlag(opts, "brushed", [&](bool v) { node->setBrushed(v); });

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
    optFlag(opts, "twoSided", [&](bool v) { node->setDoubleSided(v); });  // As a mesh's: either spelling.
    optNum(opts, "subsurface", [&](float v) { node->setSubsurface(v); });
    Value acVal = ev::getProperty(opts, "atlasCols");
    Value arVal = ev::getProperty(opts, "atlasRows");
    if (ev::isNumber(acVal) || ev::isNumber(arVal)) {
        node->setAtlasGrid(ev::isNumber(acVal) ? satCast<int>(ev::toDouble(acVal)) : 1,
                           ev::isNumber(arVal) ? satCast<int>(ev::toDouble(arVal)) : 1);
    }
    optFlag(opts, "staticBatch", [&](bool v) { node->setStaticBatch(v); });
}

// Raw streams, of a node's options or of the `{ positions, indices, ... }` given as its mesh.
bool readStreams(Value from, bromesh::MeshData& meshData) {
    const Rooted obj(from);
    const Rooted posVal(ev::getProperty(obj, "positions"));
    const Rooted idxVal(ev::getProperty(obj, "indices"));
    if (ev::isUndefined(posVal) || ev::isUndefined(idxVal) ||
        !readFloatVector(posVal, meshData.positions) || !readU32Vector(idxVal, meshData.indices)) return false;
    readFloatVector(ev::getProperty(obj, "normals"), meshData.normals);
    readFloatVector(ev::getProperty(obj, "colors"), meshData.colors);
    readFloatVector(ev::getProperty(obj, "uvs"), meshData.uvs);
    readFloatVector(ev::getProperty(obj, "tangents"), meshData.tangents);
    readFloatVector(ev::getProperty(obj, "vegetation"), meshData.vegetation);
    return true;
}

// What is wrong with the mesh the options give, before a node is made for it; empty: nothing. Only
// options that name no geometry at all mean the default box.
std::string wrongMesh(Value optsIn) {
    const Rooted opts(optsIn);
    if (!ev::isObject(opts)) return {};
    const bool pos = !ev::isUndefined(ev::getProperty(opts, "positions")), idx = !ev::isUndefined(ev::getProperty(opts, "indices"));
    if (pos != idx) return pos ? "'positions' needs 'indices' with it" : "'indices' needs 'positions' with it";
    if (pos) {
        bromesh::MeshData streams;
        if (readStreams(opts, streams)) return wrongStreams(streams);
    }
    for (const char* key : {"mesh", "data"}) {
        const Rooted v(ev::getProperty(opts, key));
        if (ev::isUndefined(v) || ev::isNull(v)) continue;
        const std::string name = std::string("'") + key + "'";
        if (ev::isString(v)) {
            const std::string s = ev::toUtf8(v);
            for (const char* known : {"box", "sphere", "cylinder", "capsule", "plane", "torus"}) if (s == known) return {};
            return name + ": no primitive '" + s + "' (box, sphere, cylinder, capsule, plane, torus)";
        }
        if (ev::isObject(v)) {
            if (bromesh::api::meshDataOf(v)) continue;
            bromesh::MeshData streams;
            if (readStreams(v, streams)) {
                const std::string wrong = wrongStreams(streams);
                if (wrong.empty()) continue;
                return name + ": " + wrong;
            }
        }
        return name + " is a Mesh, { positions, indices, ... } or a primitive's name";
    }
    return {};
}

void readOrBuildMeshData(Value opts, bromesh::MeshData& meshData) {
    bool hasRaw = readStreams(opts, meshData);
    const Rooted meshProp(ev::getProperty(opts, "mesh"));
    if (!hasRaw && meshData.positions.empty()) {
        const Rooted dataProp(ev::getProperty(opts, "data"));
        for (const Rooted* cand : {&meshProp, &dataProp}) {
            if (!ev::isObject(*cand)) continue;
            if (const auto* md = bromesh::api::meshDataOf(*cand)) {
                meshData = *md;
                hasRaw = true;
            } else {
                hasRaw = readStreams(*cand, meshData);
            }
            if (hasRaw) break;
        }
    }
    if (!hasRaw && meshData.positions.empty()) {
        std::string meshType = ev::isString(meshProp) ? ev::toUtf8(meshProp) : "box";
        auto countOpt = [&](const char* k, float def) -> int {
            return std::min(satCast<int>(optFloat(opts, k, def)), kMaxPrimitiveAxis);
        };
        // A measure given by half (`halfW`) or whole (`width`).
        auto half = [&](const char* halfKey, const char* wholeKey, float def) -> float {
            Value hv = ev::getProperty(opts, halfKey);
            if (ev::isNumber(hv)) return static_cast<float>(ev::toDouble(hv));
            Value wv = ev::getProperty(opts, wholeKey);
            return ev::isNumber(wv) ? static_cast<float>(ev::toDouble(wv)) * 0.5f : def;
        };
        auto halfHeight = [&] { return half("halfHeight", "height", 0.5f); };
        if (meshType == "sphere") {
            meshData = bromesh::sphere(optFloat(opts, "radius", 0.5f), countOpt("segments", 16), countOpt("rings", 12));
        } else if (meshType == "cylinder") {
            meshData = bromesh::cylinder(optFloat(opts, "radius", 0.5f), halfHeight(), countOpt("segments", 16));
        } else if (meshType == "capsule") {
            meshData = bromesh::capsule(optFloat(opts, "radius", 0.5f), halfHeight(), countOpt("segments", 16), countOpt("rings", 8));
        } else if (meshType == "plane") {
            meshData = bromesh::plane(half("halfW", "width", 5.0f), half("halfD", "depth", 5.0f),
                                      countOpt("subdivX", 1), countOpt("subdivZ", 1));
        } else if (meshType == "torus") {
            // `segments` names the count around, as it does for the sphere and cylinder.
            meshData = bromesh::torus(optFloat(opts, "majorRadius", 1.0f), optFloat(opts, "minorRadius", 0.3f),
                                      countOpt("majorSegments", static_cast<float>(countOpt("segments", 24))),
                                      countOpt("minorSegments", 12));
        } else {
            meshData = bromesh::box(half("halfW", "width", 0.5f), half("halfH", "height", 0.5f), half("halfD", "depth", 0.5f));
        }
    }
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
    if (misspeltEmissive(opts)) return ev::throwTypeError(std::string("createMesh") + kMisspeltEmissive);
    requireSceneOptions(opts, "createMesh");
    if (const std::string wrong = wrongMesh(opts); !wrong.empty()) return ev::throwTypeError("createMesh: " + wrong);
    auto* node = g->createMesh();
    if (!node) return ev::undefined();
    g->root()->addChild(node);

    bromesh::MeshData meshData;
    if (ev::isObject(opts)) {
        if (ev::toBool(ev::getProperty(opts, "volume"))) node->setVolume(true);
        if (const Rooted geoVal(ev::getProperty(opts, "geometry")); ev::isObject(geoVal)) {
            Value idVal = ev::getProperty(geoVal, "id");
            if (!ev::isNumber(idVal)) {
                g->destroyNode(node);
                return ev::throwTypeError("createMesh: 'geometry' is what scene.createGeometry returned; a Mesh is given as 'mesh'");
            }
            auto geometry = g->geometry(static_cast<uint32_t>(ev::toDouble(idVal)));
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
    requireSceneOptions(opts, "createVolume");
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

// Its options' names are the caller's to check: createCreature's hold a rig's too.
Value makeSkinnedMesh(Value self, std::span<const Value> args) {
    auto* g = unwrapSceneGraph(self);
    if (!g || !g->root()) return ev::undefined();
    const Rooted opts(args.empty() ? ev::undefined() : args[0]);
    if (!ev::isObject(opts)) return ev::throwTypeError("createSkinnedMesh: options object with 'skin' is required");
    if (const std::string wrong = wrongMesh(opts); !wrong.empty()) return ev::throwTypeError("createSkinnedMesh: " + wrong);
    if (misspeltEmissive(opts)) return ev::throwTypeError(std::string("createSkinnedMesh") + kMisspeltEmissive);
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

    // { coat: { length, shells, density, maxDist, clump } }: shells of hair (MeshNode::Coat).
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
        c.clump = std::clamp(num("clump", 0.0f), 0.0f, 0.255f);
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
    if (misspeltEmissive(opts)) return ev::throwTypeError(std::string("createInstancedMesh") + kMisspeltEmissive);
    requireSceneOptions(opts, "createInstancedMesh");
    auto* node = g->createInstancedMesh();
    g->root()->addChild(node);
    if (ev::isObject(opts)) {
        if (Value meshProp = ev::getProperty(opts, "mesh"); ev::isObject(meshProp)) {
            if (const auto* srcMesh = bromesh::api::meshDataOf(meshProp)) node->setMesh(*srcMesh);
        }
        applyInstancedOpts(node, opts);
        optNum(opts, "capacity", [&](float v) { node->reserveInstances(static_cast<size_t>(std::clamp(satCast<int32_t>(v), 0, 1 << 22))); });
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

Value createSkinnedMesh(Value self, std::span<const Value> args) {
    if (!args.empty()) requireSceneOptions(args[0], "createSkinnedMesh");
    return makeSkinnedMesh(self, args);
}

}  // namespace

Value createSkinnedMeshValue(Value self, std::span<const Value> args) { return makeSkinnedMesh(self, args); }

void installSceneFactoryMethods(ev::ClassBinding<HostSceneGraphCell>& sg) {
    sg.rawMethod("createGeometry", 1, createGeometry)
      .rawMethod("createMesh", 1, createMesh)
      .rawMethod("createVolume", 1, createVolume)
      .rawMethod("createSkinnedMesh", 1, createSkinnedMesh)
      .rawMethod("createCreature", 1, createCreatureValue)
      .rawMethod("createInstancedMesh", 1, createInstancedMesh);
    scene_factory::installSceneFxFactoryMethods(sg);
}

}  // namespace bro::bronze_host
