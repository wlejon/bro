#pragma once

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_access.h"  // paths the app names ask the host's gate
#include "bronze_host/host_builder.h"
#include "embed/embed_bind.h"
#include "bromath/color.h"
#include "scene/scene_graph.h"
#include "scene/scene_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/skinned_mesh_node.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/light_node.h"
#include "scene/nodes/camera_node.h"
#include "scene/nodes/shape_node.h"
#include "scene/nodes/sprite_node.h"
#include "scene/nodes/html_node.h"
#include "scene/nodes/particle_node.h"
#include "scene/nodes/particles3d_node.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/decal_node.h"
#include "scene/nodes/reflection_probe_node.h"
#include "scene/nodes/interior_volume_node.h"
#include "scene/nodes/terrain_manager.h"
#include "scene/nodes/tile_world.h"
#include "scene/tween.h"
#include "scene/clip_player.h"
#include "dom/element.h"
#include "canvas/canvas2d.h"
#include "abi/bronze_native_type.h"

#include "util/asset_path.h"

#include <memory>
#include <string>
#include <vector>
#include <span>
#include <unordered_map>
#include <cmath>
#include <algorithm>

namespace bro::bronze_host {
namespace scene = bro::scene;
namespace engine = bro::engine;
namespace tile = bro::tile;

inline constexpr uint32_t kHostSceneGraphTag   = 0x53434E47u;  // 'SCNG'
inline constexpr uint32_t kHostSceneNodeTag    = 0x534E4F44u;  // 'SNOD'
inline constexpr uint32_t kHostTerrainTag      = 0x54455252u;  // 'TERR'
inline constexpr uint32_t kHostTweenTag        = 0x5457454Eu;  // 'TWEN'
inline constexpr uint32_t kHostClipPlayerTag   = 0x434C4950u;  // 'CLIP'
inline constexpr uint32_t kHostTileWorldTag    = 0x54494C45u;  // 'TILE'

struct HostSceneGraphCell {
    uint32_t tag = kHostSceneGraphTag;
    std::weak_ptr<scene::SceneGraph::LivenessToken> token;
    dom::Element* canvas = nullptr;

    scene::SceneGraph* graph() const {
        auto t = scene::reach(token);
        return t ? t->graph : nullptr;
    }
};

struct HostSceneNodeCell {
    uint32_t tag = kHostSceneNodeTag;
    std::weak_ptr<scene::SceneGraph::LivenessToken> token;
    uint32_t id = 0;
    mutable scene::SceneNode* cachedNode = nullptr;
    mutable uint64_t cachedDestroyGen = 0;
    uint64_t wrapperGen = 0;

    HostSceneNodeCell() = default;
    HostSceneNodeCell(uint32_t t, std::weak_ptr<scene::SceneGraph::LivenessToken> tok,
                      uint32_t nodeId, scene::SceneNode* cached, uint64_t destroyGen)
        : tag(t), token(std::move(tok)), id(nodeId), cachedNode(cached), cachedDestroyGen(destroyGen) {}
    ~HostSceneNodeCell();

    scene::SceneGraph* graph() const {
        auto t = scene::reach(token);
        return t ? t->graph : nullptr;
    }

    scene::SceneNode* node() const {
        auto t = scene::reach(token);
        if (!t || !t->graph) return nullptr;
        if (cachedDestroyGen == t->destroyGeneration) return cachedNode;
        cachedNode = t->graph->resolveNode(id);
        cachedDestroyGen = t->destroyGeneration;
        return cachedNode;
    }

    // Typed C-ABI fast-call scalar accessors for hot transform/visibility loops.
    double getIdNum() const noexcept { auto* n = node(); return n ? static_cast<double>(n->id()) : 0.0; }
    bool getVisible() const noexcept { auto* n = node(); return n && n->visible(); }
    void setVisibleProp(bool v) noexcept { if (auto* n = node()) n->setVisible(v); }
    double getChildCountNum() const noexcept { auto* n = node(); return n ? static_cast<double>(n->children().size()) : 0.0; }

    double getX() const noexcept { auto* n = node(); return n ? n->position().x : 0.0; }
    double getY() const noexcept { auto* n = node(); return n ? n->position().y : 0.0; }
    double getZ() const noexcept { auto* n = node(); return n ? n->position().z : 0.0; }
    void setX(double v) noexcept { if (auto* n = node(); n && std::isfinite(v)) { auto p = n->position(); p.x = static_cast<float>(v); n->setPosition(p); } }
    void setY(double v) noexcept { if (auto* n = node(); n && std::isfinite(v)) { auto p = n->position(); p.y = static_cast<float>(v); n->setPosition(p); } }
    void setZ(double v) noexcept { if (auto* n = node(); n && std::isfinite(v)) { auto p = n->position(); p.z = static_cast<float>(v); n->setPosition(p); } }

    double getRotX() const noexcept { auto* n = node(); return n ? n->rotationEuler().x : 0.0; }
    double getRotY() const noexcept { auto* n = node(); return n ? n->rotationEuler().y : 0.0; }
    double getRotZ() const noexcept { auto* n = node(); return n ? n->rotationEuler().z : 0.0; }
    void setRotX(double v) noexcept { if (auto* n = node(); n && std::isfinite(v)) { auto e = n->rotationEuler(); n->setRotationEuler(static_cast<float>(v), e.y, e.z); } }
    void setRotY(double v) noexcept { if (auto* n = node(); n && std::isfinite(v)) { auto e = n->rotationEuler(); n->setRotationEuler(e.x, static_cast<float>(v), e.z); } }
    void setRotZ(double v) noexcept { if (auto* n = node(); n && std::isfinite(v)) { auto e = n->rotationEuler(); n->setRotationEuler(e.x, e.y, static_cast<float>(v)); } }

    double getScaleX() const noexcept { auto* n = node(); return n ? n->scale().x : 1.0; }
    double getScaleY() const noexcept { auto* n = node(); return n ? n->scale().y : 1.0; }
    double getScaleZ() const noexcept { auto* n = node(); return n ? n->scale().z : 1.0; }
    void setScaleX(double v) noexcept { if (auto* n = node(); n && std::isfinite(v)) { auto s = n->scale(); s.x = static_cast<float>(v); n->setScale(s); } }
    void setScaleY(double v) noexcept { if (auto* n = node(); n && std::isfinite(v)) { auto s = n->scale(); s.y = static_cast<float>(v); n->setScale(s); } }
    void setScaleZ(double v) noexcept { if (auto* n = node(); n && std::isfinite(v)) { auto s = n->scale(); s.z = static_cast<float>(v); n->setScale(s); } }

    double getDrawOrderNum() const noexcept { auto* n = node(); return n ? static_cast<double>(n->drawOrder()) : 0.0; }
    void setDrawOrderNum(double v) noexcept {
        if (auto* n = node()) {
            int32_t iv = satCast<int32_t>(v);
            n->setDrawOrder(static_cast<uint8_t>(std::clamp(iv, 0, 255)));
        }
    }
    double getLodCountNum() const noexcept {
        auto* n = node();
        if (!n) return 0.0;
        if (n->type() == scene::SceneNode::Type::Mesh) return static_cast<double>(static_cast<scene::MeshNode*>(n)->lodCount());
        if (n->type() == scene::SceneNode::Type::InstancedMesh) return static_cast<double>(static_cast<scene::InstancedMeshNode*>(n)->lodCount());
        return 0.0;
    }
    double getLodLevelNum() const noexcept {
        auto* n = node();
        return (n && n->type() == scene::SceneNode::Type::Mesh) ? static_cast<double>(static_cast<scene::MeshNode*>(n)->selectedLod()) : 0.0;
    }
    double getInstanceCountNum() const noexcept {
        auto* n = node();
        return (n && n->type() == scene::SceneNode::Type::InstancedMesh)
                   ? static_cast<double>(static_cast<scene::InstancedMeshNode*>(n)->instanceCount())
                   : 0.0;
    }
    bool getFollowInstances() const noexcept {
        auto* n = node();
        return n && n->type() == scene::SceneNode::Type::InstancedMesh &&
               static_cast<scene::InstancedMeshNode*>(n)->followInstances();
    }
    void setFollowInstances(bool v) noexcept {
        if (auto* n = node(); n && n->type() == scene::SceneNode::Type::InstancedMesh)
            static_cast<scene::InstancedMeshNode*>(n)->setFollowInstances(v);
    }
    bool getCastsShadow() const noexcept {
        auto* n = node();
        if (!n) return false;
        if (n->type() == scene::SceneNode::Type::Light) return static_cast<scene::LightNode*>(n)->castsShadow();
        if (n->type() == scene::SceneNode::Type::Mesh) return static_cast<scene::MeshNode*>(n)->castsShadow();
        if (n->type() == scene::SceneNode::Type::InstancedMesh) return static_cast<scene::InstancedMeshNode*>(n)->castsShadow();
        return false;
    }
    void setCastsShadow(bool v) noexcept {
        auto* n = node();
        if (!n) return;
        if (n->type() == scene::SceneNode::Type::Light) static_cast<scene::LightNode*>(n)->setCastsShadow(v);
        else if (n->type() == scene::SceneNode::Type::Mesh) static_cast<scene::MeshNode*>(n)->setCastsShadow(v);
        else if (n->type() == scene::SceneNode::Type::InstancedMesh) static_cast<scene::InstancedMeshNode*>(n)->setCastsShadow(v);
    }

    template <auto GetMesh, auto GetInst>
    bool getMeshBoolProp() const noexcept {
        auto* n = node();
        if (!n) return false;
        if (n->type() == scene::SceneNode::Type::Mesh) return (static_cast<scene::MeshNode*>(n)->*GetMesh)();
        if (n->type() == scene::SceneNode::Type::InstancedMesh) return (static_cast<scene::InstancedMeshNode*>(n)->*GetInst)();
        return false;
    }
    template <auto SetMesh, auto SetInst>
    void setMeshBoolProp(bool v) noexcept {
        auto* n = node();
        if (!n) return;
        if (n->type() == scene::SceneNode::Type::Mesh) (static_cast<scene::MeshNode*>(n)->*SetMesh)(v);
        else if (n->type() == scene::SceneNode::Type::InstancedMesh) (static_cast<scene::InstancedMeshNode*>(n)->*SetInst)(v);
    }
};

struct HostTerrainCell {
    uint32_t tag = kHostTerrainTag;
    std::weak_ptr<scene::SceneGraph::LivenessToken> token;
    std::unique_ptr<scene::TerrainManager> manager;
    ev::Persistent heightSource;
    bool hasHeightSource = false;

    scene::SceneGraph* graph() const {
        auto t = scene::reach(token);
        return t ? t->graph : nullptr;
    }

    scene::TerrainManager* mgr() const { return manager.get(); }
};

struct HostTileWorldCell {
    uint32_t tag = kHostTileWorldTag;
    std::weak_ptr<scene::SceneGraph::LivenessToken> token;
    std::unique_ptr<scene::TileWorld> world;

    scene::SceneGraph* graph() const {
        auto t = scene::reach(token);
        return t ? t->graph : nullptr;
    }

    scene::TileWorld* tileWorld() const { return world.get(); }
};

struct HostTweenCell {
    uint32_t tag = kHostTweenTag;
    std::weak_ptr<scene::SceneGraph::LivenessToken> token;
    uint32_t id = 0;

    scene::SceneGraph* graph() const {
        auto t = scene::reach(token);
        return t ? t->graph : nullptr;
    }

    scene::Tween* tween() const {
        auto t = scene::reach(token);
        return (t && t->graph) ? t->graph->findTween(id) : nullptr;
    }
};

struct HostClipPlayerCell {
    uint32_t tag = kHostClipPlayerTag;
    std::weak_ptr<scene::SceneGraph::LivenessToken> token;
    uint32_t id = 0;

    scene::SceneGraph* graph() const {
        auto t = scene::reach(token);
        return t ? t->graph : nullptr;
    }

    scene::ClipPlayer* player() const {
        auto t = scene::reach(token);
        return (t && t->graph) ? t->graph->findClipPlayer(id) : nullptr;
    }
};

inline scene::SceneGraph* graphOf(void* self) {
    auto* c = static_cast<HostSceneGraphCell*>(self);
    return (c && c->tag == kHostSceneGraphTag) ? c->graph() : nullptr;
}

inline HostSceneGraphCell* graphCellOf(void* self) {
    auto* c = static_cast<HostSceneGraphCell*>(self);
    return (c && c->tag == kHostSceneGraphTag) ? c : nullptr;
}

inline scene::SceneNode* nodeOf(void* self) {
    auto* c = static_cast<HostSceneNodeCell*>(self);
    return (c && c->tag == kHostSceneNodeTag) ? c->node() : nullptr;
}

/// A rays option's value: 'none', 'only', anything else 'all'.
inline scene::MeshNode::Rays raysOf(const std::string& s) {
    return s == "none" ? scene::MeshNode::Rays::None : s == "only" ? scene::MeshNode::Rays::Only : scene::MeshNode::Rays::All;
}
/// A shadowRange option's value: 'near', 'far', anything else 'all'.
inline scene::ShadowRange shadowRangeOf(const std::string& s) {
    return s == "near" ? scene::ShadowRange::Near : s == "far" ? scene::ShadowRange::Far : scene::ShadowRange::All;
}

inline HostSceneNodeCell* nodeCellOf(void* self) {
    auto* c = static_cast<HostSceneNodeCell*>(self);
    return (c && c->tag == kHostSceneNodeTag) ? c : nullptr;
}

inline scene::TerrainManager* terrainOf(void* self) {
    auto* c = static_cast<HostTerrainCell*>(self);
    if (!c || c->tag != kHostTerrainTag) return nullptr;
    scene::reach(c->token);
    return c->manager.get();
}

inline HostTerrainCell* terrainCellOf(void* self) {
    auto* c = static_cast<HostTerrainCell*>(self);
    return (c && c->tag == kHostTerrainTag) ? c : nullptr;
}

inline scene::TileWorld* tileWorldOf(void* self) {
    auto* c = static_cast<HostTileWorldCell*>(self);
    if (!c || c->tag != kHostTileWorldTag) return nullptr;
    scene::reach(c->token);
    return c->world.get();
}

inline HostTileWorldCell* tileWorldCellOf(void* self) {
    auto* c = static_cast<HostTileWorldCell*>(self);
    return (c && c->tag == kHostTileWorldTag) ? c : nullptr;
}

inline scene::Tween* tweenOf(void* self) {
    auto* c = static_cast<HostTweenCell*>(self);
    return (c && c->tag == kHostTweenTag) ? c->tween() : nullptr;
}

inline HostTweenCell* tweenCellOf(void* self) {
    auto* c = static_cast<HostTweenCell*>(self);
    return (c && c->tag == kHostTweenTag) ? c : nullptr;
}

inline scene::ClipPlayer* clipPlayerOf(void* self) {
    auto* c = static_cast<HostClipPlayerCell*>(self);
    return (c && c->tag == kHostClipPlayerTag) ? c->player() : nullptr;
}

inline HostClipPlayerCell* clipPlayerCellOf(void* self) {
    auto* c = static_cast<HostClipPlayerCell*>(self);
    return (c && c->tag == kHostClipPlayerTag) ? c : nullptr;
}

inline void* wrapNode(scene::SceneNode* node, scene::SceneGraph* graph) {
    if (!node || !graph) return nullptr;
    auto tok = graph->livenessToken();
    if (!tok) return nullptr;
    return new HostSceneNodeCell{kHostSceneNodeTag, tok, node->id(), node, tok->destroyGeneration};
}

inline HostSceneGraphCell* sceneGraphCellOf(Value v) {
    if (!ev::isObject(v)) return nullptr;
    auto* h = static_cast<HostSceneGraphCell*>(ev::handleData(v));
    return (h && h->tag == kHostSceneGraphTag) ? h : nullptr;
}

inline scene::SceneGraph* sceneGraphOf(Value v) {
    auto* c = sceneGraphCellOf(v);
    return c ? c->graph() : nullptr;
}

Value createSceneGraphValue(scene::SceneGraph* sg, dom::Element* canvas);

template <typename T>
inline void copyBuffer(const T* data, uint32_t len, bronze_native_buffer* out) {
    out->data = const_cast<T*>(data);
    out->length = len;
    out->release = nullptr;
    out->ctx = nullptr;
}

template <typename T>
inline void transferBuffer(std::vector<T>&& v, bronze_native_buffer* out) {
    if (v.empty()) {
        out->data = nullptr;
        out->length = 0;
        out->release = nullptr;
        out->ctx = nullptr;
        return;
    }
    auto* owned = new std::vector<T>(std::move(v));
    out->data = owned->data();
    out->length = static_cast<uint32_t>(owned->size());
    out->release = [](void* ctx) { delete static_cast<std::vector<T>*>(ctx); };
    out->ctx = owned;
}

inline const char* strResult(std::string s) {
    thread_local std::string scratch;
    scratch = std::move(s);
    return scratch.c_str();
}

// A CSS colour ('#rrggbb', 'rgb(...)', a name) is sRGB, as it is on a page; the scene shades in
// linear light, so its channels are decoded (alpha is not). An array is taken as linear.
inline bool parseHexOrCssColor(const std::string& s, float& r, float& g, float& b, float& a) {
    uint8_t u8r, u8g, u8b, u8a;
    if (canvas::parseCSSColor(s, u8r, u8g, u8b, u8a)) {
        r = bromath::csrgbToLinear(u8r / 255.0f);
        g = bromath::csrgbToLinear(u8g / 255.0f);
        b = bromath::csrgbToLinear(u8b / 255.0f);
        a = u8a / 255.0f;
        return true;
    }
    return false;
}

inline bool parseColorValue(Value v, float& r, float& g, float& b, float& a) {
    if (ev::isString(v)) {
        return parseHexOrCssColor(ev::toUtf8(v), r, g, b, a);
    }
    if (ev::isObject(v)) {
        const Rooted arr(v);
        Value lenV = ev::getProperty(arr, "length");
        if (ev::isNumber(lenV)) {
            int len = satCast<int>(ev::toDouble(lenV));
            if (len >= 3) {
                r = static_cast<float>(ev::toDouble(ev::getElement(arr, 0)));
                g = static_cast<float>(ev::toDouble(ev::getElement(arr, 1)));
                b = static_cast<float>(ev::toDouble(ev::getElement(arr, 2)));
                if (len >= 4) {
                    Value va = ev::getElement(arr, 3);
                    if (!ev::isUndefined(va)) a = static_cast<float>(ev::toDouble(va));
                }
                return true;
            }
        }
    }
    return false;
}



inline HostSceneNodeCell* sceneNodeCellOf(Value v) {
    if (!ev::isObject(v)) return nullptr;
    auto* h = static_cast<HostSceneNodeCell*>(ev::handleData(v));
    return (h && h->tag == kHostSceneNodeTag) ? h : nullptr;
}

inline scene::SceneNode* sceneNodeOf(Value v) {
    auto* c = sceneNodeCellOf(v);
    return c ? c->node() : nullptr;
}

inline HostTerrainCell* terrainCellOf(Value v) {
    if (!ev::isObject(v)) return nullptr;
    auto* h = static_cast<HostTerrainCell*>(ev::handleData(v));
    return (h && h->tag == kHostTerrainTag) ? h : nullptr;
}

inline bool terrainSampleHeight(HostTerrainCell* cell, float x, float z,
                                float rayStartY, float rayLength, float& outY) {
    if (!cell || !cell->mgr()) return false;
    const bromath::Vec3 origin{x, rayStartY, z};
    const bromath::Vec3 dir{0.0f, -1.0f, 0.0f};
    auto hit = cell->mgr()->raycast(origin, dir, rayLength);
    if (!hit.hit) return false;
    outY = hit.worldPos[1];
    return true;
}

void installSceneGraphAgent(ObjectBuilder& b);
void installSceneNodeAgent(ObjectBuilder& b);

// native_scene_shader_args.cpp: what setShaderModule / setShaderAsync are
// given, read once for both. False with `err` set when it does not parse.
struct ShaderModuleArgs {
    bro::scene::SceneRenderer::CustomShaderTarget target = bro::scene::SceneRenderer::CustomShaderTarget::Static;
    bool isSkinned = false;
    std::string source;
    std::string file;
    std::vector<std::pair<std::string, std::string>> modules;
    std::vector<std::pair<std::string, double>> knobs;
};
bool readShaderModuleArgs(bro::scene::SceneNode* n, const char* module, const char* file, const char* modulesJson,
                          ShaderModuleArgs& out, std::string& err);
bool resolveShaderModuleTarget(bro::scene::SceneNode* n, ShaderModuleArgs& out, std::string& err);
bool prepareShaderModuleDirect(HostSceneNodeCell* cell, const ShaderModuleArgs& args, Value callback,
                               std::string& err);

// native_scene_raycast.cpp: hardware SceneRayWorld & CPU fallback batch raycast + tensor raycast.
Value sgRaycastBatch(Value self, std::span<const Value> a);
Value sgRaycastTensor(Value self, std::span<const Value> a);
void raycastSceneSingleCpu(scene::SceneGraph& g, const bromath::Vec3& o, const bromath::Vec3& d,
                           float maxDist, float out9[9]);

// native_scene_sdf.cpp: GPU SDF sphere-tracing, cone-traced soft shadows,
// ambient occlusion, and SPIR-V compilation + formal verification.
void installSdfGraphGpuExtensions();
void installSceneSdfExtensions();

inline ev::HostClass g_sceneGraphClass;
inline ev::HostClass g_sceneNodeClass;
inline ev::HostClass g_tweenClass;
inline ev::HostClass g_clipPlayerClass;
inline ev::HostClass g_terrainClass;
inline ev::HostClass g_tileWorldClass;

inline HostSceneGraphCell* unwrapSceneGraphCell(Value self) {
    auto* c = static_cast<HostSceneGraphCell*>(g_sceneGraphClass.unwrap(self));
    return (c && c->tag == kHostSceneGraphTag) ? c : nullptr;
}

inline scene::SceneGraph* unwrapSceneGraph(Value self) {
    auto* c = unwrapSceneGraphCell(self);
    return c ? c->graph() : nullptr;
}

inline HostSceneNodeCell* unwrapSceneNodeCell(Value self) {
    auto* c = static_cast<HostSceneNodeCell*>(g_sceneNodeClass.unwrap(self));
    return (c && c->tag == kHostSceneNodeTag) ? c : nullptr;
}

// Which stream does not have its numbers for every vertex (drawn, it would be left out unsaid); empty: none.
inline std::string wrongStreams(const bromesh::MeshData& m) {
    const std::size_t n = m.positions.size() / 3;
    const struct { const char* name; std::size_t has, each; const char* what; } all[] = {
        {"positions", m.positions.size(), 3, "x y z"}, {"normals", m.normals.size(), 3, "x y z"}, {"uvs", m.uvs.size(), 2, "u v"},
        {"colors", m.colors.size(), 4, "r g b a"}, {"tangents", m.tangents.size(), 4, "x y z and a sign"}};
    for (const auto& s : all) {
        if (s.has == 0 || s.has == n * s.each) continue;
        return std::string("'") + s.name + "' is " + s.what + " for every vertex: " + std::to_string(n * s.each) + " numbers for " +
               std::to_string(n) + " vertices, not " + std::to_string(s.has);
    }
    return {};
}

inline scene::SceneNode* unwrapSceneNode(Value self) {
    auto* c = unwrapSceneNodeCell(self);
    return c ? c->node() : nullptr;
}

inline bool readSceneDoubles(Value v, std::vector<double>& out) {
    out.clear();
    if (auto ta = ev::typedArrayInfo(v); ta.data) {
        out.resize(ta.elementCount);
        for (size_t i = 0; i < ta.elementCount; ++i) {
            if (ta.elementKind == ev::elements::Float64) out[i] = reinterpret_cast<const double*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Float32) out[i] = reinterpret_cast<const float*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Int32) out[i] = reinterpret_cast<const int32_t*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Uint32) out[i] = reinterpret_cast<const uint32_t*>(ta.data)[i];
            else if (ta.elementKind == ev::elements::Uint8 || ta.elementKind == ev::elements::Uint8Clamped)
                out[i] = ta.data[i];
        }
        return true;
    }
    if (!ev::isObject(v)) return false;
    const ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return false;
    const int32_t len = std::max(0, satCast<int32_t>(ev::toDouble(lenV)));
    out.resize(static_cast<size_t>(len));
    for (int32_t i = 0; i < len; ++i) {
        Value el = ev::getElement(arr.get(), static_cast<uint32_t>(i));
        out[static_cast<size_t>(i)] = ev::isNumber(el) ? ev::toDouble(el) : 0.0;
    }
    return true;
}

inline bool readSceneFloats(Value v, std::vector<float>& out) {
    out.clear();
    if (auto ta = ev::typedArrayInfo(v); ta.data) {
        out.resize(ta.elementCount);
        if (ta.elementKind == ev::elements::Float32) {
            const auto* p = reinterpret_cast<const float*>(ta.data);
            out.assign(p, p + ta.elementCount);
            return true;
        }
        for (size_t i = 0; i < ta.elementCount; ++i) {
            if (ta.elementKind == ev::elements::Float64) out[i] = static_cast<float>(reinterpret_cast<const double*>(ta.data)[i]);
            else if (ta.elementKind == ev::elements::Int32) out[i] = static_cast<float>(reinterpret_cast<const int32_t*>(ta.data)[i]);
            else if (ta.elementKind == ev::elements::Uint32) out[i] = static_cast<float>(reinterpret_cast<const uint32_t*>(ta.data)[i]);
            else if (ta.elementKind == ev::elements::Uint8 || ta.elementKind == ev::elements::Uint8Clamped)
                out[i] = static_cast<float>(ta.data[i]);
        }
        return true;
    }
    if (!ev::isObject(v)) return false;
    const ev::Persistent arr(v);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return false;
    const int32_t len = std::max(0, satCast<int32_t>(ev::toDouble(lenV)));
    out.resize(static_cast<size_t>(len));
    for (int32_t i = 0; i < len; ++i) {
        Value el = ev::getElement(arr.get(), static_cast<uint32_t>(i));
        out[static_cast<size_t>(i)] = ev::isNumber(el) ? static_cast<float>(ev::toDouble(el)) : 0.0f;
    }
    return true;
}

inline Value makeSceneNumArray(std::initializer_list<double> vals) {
    ev::ArrayBuilder ab;
    for (double x : vals) ab.push(ev::fromDouble(x));
    return ab.get();
}

Value wrapSceneNodeValue(scene::SceneNode* node, scene::SceneGraph* graph);
Value makeTweenValue(scene::SceneGraph* g);
Value makeClipPlayerValue(scene::SceneGraph* g);
Value createTerrainValue(scene::SceneGraph* g, Value opts);
Value createTileWorldValue(scene::SceneGraph* g, Value opts);
void installClipPlayerClass(Value animNs);
void installTileWorldObjectMethods(ev::ClassBinding<HostTileWorldCell>& cls);
void installTileWorldOpsMethods(ev::ClassBinding<HostTileWorldCell>& cls);

void installSceneAttachMethods(ev::ClassBinding<HostSceneGraphCell>& sg);
void installSceneCameraMethods(ev::ClassBinding<HostSceneGraphCell>& sg, ev::ClassBinding<HostSceneNodeCell>& sn);
void installSceneEnvMethods(ev::ClassBinding<HostSceneGraphCell>& sg);
void installSceneCaptureMethods(ev::ClassBinding<HostSceneGraphCell>& sg);
void installSceneLightingMethods(ev::ClassBinding<HostSceneGraphCell>& sg);
void installSceneFactoryMethods(ev::ClassBinding<HostSceneGraphCell>& sg);
void installSceneParticleMethods(ev::ClassBinding<HostSceneGraphCell>& sg, ev::ClassBinding<HostSceneNodeCell>& sn);
void installSceneNodeCoreMethods(ev::ClassBinding<HostSceneNodeCell>& sn);
void installSceneNodeAnimMethods(ev::ClassBinding<HostSceneNodeCell>& sn);
void installSceneNodeLightMethods(ev::ClassBinding<HostSceneNodeCell>& sn);
void installSceneExtraMethods(ev::ClassBinding<HostSceneNodeCell>& sn);
Value applySceneNodeExtras(Value nodeVal, Value opts);
// What every node takes: name, place, turn, scale, visibility, origin, shadows.
void applyCommonNodeOpts(scene::SceneNode* node, Value opts, scene::SceneGraph* g);
// `fn` works on nodes of these kinds: throws a TypeError naming them when `n` is
// of another. A destroyed node (null) is let by: an app takes itself down in any
// order, and what it calls on what is gone does nothing.
void requireNodeType(const scene::SceneNode* n, const char* fn, std::initializer_list<scene::SceneNode::Type> kinds);
void requireSkinnedMesh(scene::SceneNode* n, const char* fn);
// The options of a setter that null, false or nothing turns off: whether there
// are any. Throws a TypeError saying what it `takes` when given anything else.
bool givenOptions(std::span<const Value> args, const char* fn, const char* takes);
// Three finite numbers, or a TypeError: `what` is the argument's name.
bromath::Vec3 requireVec3(Value v, const char* fn, const char* what);
// setInstances and its kin: `matrices` when 16 numbers an instance are taken too.
Value takeInstances(Value self, std::span<const Value> args, const char* fn, bool matrices);
// Throws a TypeError when `opts` has a key the create* method `fn` does not take.
void requireSceneOptions(Value opts, std::string_view fn);
/// A splat node's `opaque`: false or nothing, true, or { roughness, metallic }.
void setSplatOpaque(scene::GaussianSplatNode& node, Value v);
Value applyInstancedLodMeshes(Value self, Value lodsVal, bool* outFailed = nullptr);
void installSceneShaderMethods(ev::ClassBinding<HostSceneNodeCell>& sn);

inline Value ensureBroSubNamespace(Value broRoot, const char* name) {
    ev::Persistent root(broRoot);
    Value ns = ev::getProperty(root.get(), name);
    if (!ev::isObject(ns)) {
        ev::Persistent fresh(ev::createObject());
        root.set(ev::setProperty(root.get(), name, fresh.get()));
        return fresh.get();
    }
    return ns;
}
}

namespace scene = bro::scene;
namespace engine = bro::engine;
namespace tile = bro::tile;

BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostSceneGraphCell, bro::bronze_host::g_sceneGraphClass, "SceneGraph");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostSceneNodeCell, bro::bronze_host::g_sceneNodeClass, "SceneNode");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostTweenCell, bro::bronze_host::g_tweenClass, "Tween");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostClipPlayerCell, bro::bronze_host::g_clipPlayerClass, "AnimationPlayer");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostTerrainCell, bro::bronze_host::g_terrainClass, "Terrain");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostTileWorldCell, bro::bronze_host::g_tileWorldClass, "TileWorld");
