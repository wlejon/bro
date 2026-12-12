// Generation-tracked solid proxy rigid-body collision sync between
// `GaussianSplatNode` and `bro.dynamics.World`:
//   - world.syncGaussianSplat(splatNodeOrScene, options?)
//   - world.removeGaussianSplat(splatNodeOrScene?)

#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/native_dynamics_internal.h"
#include "bronze_host/native_scene_internal.h"
#include "embed/embed_object_builder.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/scene_graph.h"

#include <bromath/mat.h>
#include <bromesh/mesh_data.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

namespace {

struct SyncedSplatEntry {
    uint32_t bodyId = bro::dynamics::kWorld;
    uint64_t proxyGen = 0;
    std::array<float, 16> worldMat{};
    bool isHull = false;
    size_t triangles = 0;
};

using WorldSplatMap = std::unordered_map<uint32_t, SyncedSplatEntry>;

static thread_local std::unordered_map<int32_t, WorldSplatMap>* t_splatColliders = nullptr;

std::unordered_map<int32_t, WorldSplatMap>& splatColliderTable() {
    if (!t_splatColliders) t_splatColliders = new std::unordered_map<int32_t, WorldSplatMap>();
    return *t_splatColliders;
}

bool collectSplatNodes(ev::Value source, std::vector<scene::GaussianSplatNode*>& outNodes) {
    outNodes.clear();
    if (!ev::isObject(source)) return false;

    if (scene::SceneNode* n = unwrapSceneNode(source)) {
        if (n->type() == scene::SceneNode::Type::GaussianSplat) {
            outNodes.push_back(static_cast<scene::GaussianSplatNode*>(n));
            return true;
        }
        return false;
    }

    if (scene::SceneGraph* g = unwrapSceneGraph(source)) {
        auto walk = [&](auto&& self, scene::SceneNode* node) -> void {
            if (!node) return;
            if (node->type() == scene::SceneNode::Type::GaussianSplat) {
                outNodes.push_back(static_cast<scene::GaussianSplatNode*>(node));
            }
            for (scene::SceneNode* ch : node->children()) self(self, ch);
        };
        if (g->root()) walk(walk, g->root());
        return true;
    }

    return false;
}

bool sameMat(const std::array<float, 16>& a, const bromath::Mat4& b) {
    for (int i = 0; i < 16; ++i) {
        if (std::fabs(a[static_cast<size_t>(i)] - b.data[i]) > 1e-5f) return false;
    }
    return true;
}

} // namespace

ev::Value HostDynamicsWorld::syncGaussianSplat(ev::Value source, std::optional<ev::Value> options) {
    bro::dynamics::World* w = worldOf(worldId);
    if (!w) return ev::throwError("World.syncGaussianSplat: world was destroyed");

    const ev::Persistent srcP(source);
    const ev::Persistent optsP(options ? *options : ev::undefined());

    std::vector<scene::GaussianSplatNode*> nodes;
    if (!collectSplatNodes(srcP.get(), nodes)) {
        return ev::throwTypeError("World.syncGaussianSplat: expected a GaussianSplat SceneNode or SceneGraph");
    }

    scene::GaussianSplatNode::SplatProxyOptions proxyOpts;
    float friction = 0.65f;
    float restitution = 0.05f;
    float mass = 0.0f;
    bool useHull = false;
    bool force = false;
    uint32_t layers = 1u;
    uint32_t mask = 0xFFFFFFFFu;
    std::string material;

    if (ev::isObject(optsP.get())) {
        proxyOpts.resolution = std::clamp(static_cast<int>(readNumProp(optsP.get(), "resolution", 64)), 16, 192);
        proxyOpts.isoLevel = static_cast<float>(readNumProp(optsP.get(), "isoLevel", 0.20));
        proxyOpts.minOpacity = static_cast<float>(readNumProp(optsP.get(), "minOpacity", 0.02));
        ev::Value mv = ev::getProperty(optsP.get(), "method");
        if (ev::isString(mv)) proxyOpts.marchingCubes = (ev::toUtf8(mv) == "marchingCubes");
        friction = static_cast<float>(std::max(0.0, readNumProp(optsP.get(), "friction", friction)));
        restitution = static_cast<float>(std::clamp(readNumProp(optsP.get(), "restitution", restitution), 0.0, 1.0));
        mass = static_cast<float>(std::max(0.0, readNumProp(optsP.get(), "mass", 0.0)));
        ev::Value hv = ev::getProperty(optsP.get(), "hull");
        if (!ev::isUndefined(hv)) useHull = ev::toBool(hv);
        ev::Value dv = ev::getProperty(optsP.get(), "dynamic");
        if (!ev::isUndefined(dv) && ev::toBool(dv)) {
            useHull = true;
            if (mass <= 0.0f) mass = 1.0f;
        }
        if (mass > 0.0f) useHull = true;
        layers = parseLayers(optsP.get());
        mask = parseMask(optsP.get());
        ev::Value fv = ev::getProperty(optsP.get(), "force");
        if (!ev::isUndefined(fv)) force = ev::toBool(fv);
        ev::Value matV = ev::getProperty(optsP.get(), "material");
        if (ev::isString(matV)) material = ev::toUtf8(matV);
    }

    WorldSplatMap& smap = splatColliderTable()[worldId];
    uint32_t updated = 0;
    uint32_t unchanged = 0;
    size_t totalTris = 0;
    std::vector<int32_t> activeBodies;

    for (scene::GaussianSplatNode* sn : nodes) {
        const uint32_t nid = sn->id();
        if (sn->proxyMesh().empty()) {
            sn->setProxyMesh(sn->extractProxyMesh(engineCompute(), proxyOpts));
        }
        const bromesh::MeshData& pm = sn->proxyMesh();
        const size_t nVerts = pm.positions.size() / 3u;
        const size_t nTris = pm.indices.size() / 3u;
        if (nVerts < 4u || nTris == 0u) continue;

        const bromath::Mat4 wm = sn->worldMatrix();
        auto it = smap.find(nid);
        if (!force && it != smap.end() && it->second.proxyGen == sn->proxyMeshGeneration() &&
            it->second.isHull == useHull && sameMat(it->second.worldMat, wm) &&
            it->second.bodyId != bro::dynamics::kWorld && w->hasBody(it->second.bodyId)) {
            ++unchanged;
            totalTris += it->second.triangles;
            activeBodies.push_back(namedId(it->second.bodyId));
            continue;
        }

        if (it != smap.end()) {
            if (it->second.bodyId != bro::dynamics::kWorld && w->hasBody(it->second.bodyId)) {
                w->removeBody(it->second.bodyId);
            }
            smap.erase(it);
        }

        // Bake world transform into mesh vertices for static trimesh, or keep local
        // scaled vertices for a dynamic convex hull positioned at the node's pose.
        bro::dynamics::BodyDesc desc;
        desc.mass = useHull ? mass : 0.0f;
        desc.friction = friction;
        desc.restitution = restitution;
        desc.layers = layers;
        desc.mask = mask;
        desc.material = material;

        uint32_t bodyId = bro::dynamics::kWorld;
        if (useHull) {
            const bromath::Quat rot = sn->rotation();
            const bromath::Vec3 sc = sn->scale();
            desc.pose.p[0] = wm.at(0, 3);
            desc.pose.p[1] = wm.at(1, 3);
            desc.pose.p[2] = wm.at(2, 3);
            desc.pose.q[0] = rot.x;
            desc.pose.q[1] = rot.y;
            desc.pose.q[2] = rot.z;
            desc.pose.q[3] = rot.w;
            std::vector<float> scaledPts(pm.positions.size());
            for (size_t v = 0; v < nVerts; ++v) {
                scaledPts[v * 3 + 0] = pm.positions[v * 3 + 0] * sc.x;
                scaledPts[v * 3 + 1] = pm.positions[v * 3 + 1] * sc.y;
                scaledPts[v * 3 + 2] = pm.positions[v * 3 + 2] * sc.z;
            }
            bodyId = w->addHull(desc, scaledPts.data(), static_cast<int>(nVerts));
        } else {
            std::vector<float> worldPts(pm.positions.size());
            for (size_t v = 0; v < nVerts; ++v) {
                const bromath::Vec3 wp = bromath::mtransformPoint(
                    wm, {pm.positions[v * 3 + 0], pm.positions[v * 3 + 1], pm.positions[v * 3 + 2]});
                worldPts[v * 3 + 0] = wp.x;
                worldPts[v * 3 + 1] = wp.y;
                worldPts[v * 3 + 2] = wp.z;
            }
            std::vector<int32_t> i32Idx(pm.indices.size());
            for (size_t k = 0; k < pm.indices.size(); ++k) {
                i32Idx[k] = static_cast<int32_t>(pm.indices[k]);
            }
            bodyId = w->addMesh(desc, worldPts.data(), static_cast<int>(nVerts),
                                i32Idx.data(), static_cast<int>(nTris));
        }

        if (bodyId != bro::dynamics::kWorld) {
            SyncedSplatEntry ent;
            ent.bodyId = bodyId;
            ent.proxyGen = sn->proxyMeshGeneration();
            std::memcpy(ent.worldMat.data(), wm.data, 16 * sizeof(float));
            ent.isHull = useHull;
            ent.triangles = nTris;
            smap[nid] = ent;
            ++updated;
            totalTris += nTris;
            activeBodies.push_back(namedId(bodyId));
        }
    }

    ev::Persistent bodiesArr(makeI32Array(activeBodies));
    ev::ObjectBuilder out;
    out.set("updated", ev::fromDouble(static_cast<double>(updated)));
    out.set("unchanged", ev::fromDouble(static_cast<double>(unchanged)));
    out.set("activeBodies", ev::fromDouble(static_cast<double>(activeBodies.size())));
    out.set("triangles", ev::fromDouble(static_cast<double>(totalTris)));
    out.set("bodies", bodiesArr.get());
    return out.get();
}

int32_t HostDynamicsWorld::removeGaussianSplat(std::optional<ev::Value> sourceOpt) {
    bro::dynamics::World* w = worldOf(worldId);
    if (!w || !t_splatColliders) return 0;
    auto wit = t_splatColliders->find(worldId);
    if (wit == t_splatColliders->end()) return 0;
    WorldSplatMap& smap = wit->second;

    int32_t removed = 0;
    if (!sourceOpt || ev::isUndefined(*sourceOpt) || ev::isNull(*sourceOpt)) {
        for (const auto& [nid, ent] : smap) {
            if (ent.bodyId != bro::dynamics::kWorld && w->hasBody(ent.bodyId)) {
                w->removeBody(ent.bodyId);
            }
            ++removed;
        }
        smap.clear();
        return removed;
    }

    std::vector<scene::GaussianSplatNode*> nodes;
    if (!collectSplatNodes(*sourceOpt, nodes)) return 0;
    for (scene::GaussianSplatNode* sn : nodes) {
        auto it = smap.find(sn->id());
        if (it != smap.end()) {
            if (it->second.bodyId != bro::dynamics::kWorld && w->hasBody(it->second.bodyId)) {
                w->removeBody(it->second.bodyId);
            }
            smap.erase(it);
            ++removed;
        }
    }
    return removed;
}

} // namespace bro::bronze_host::dynamics_detail
