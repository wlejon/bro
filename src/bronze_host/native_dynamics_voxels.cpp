// Generation-tracked per-region static trimesh rigid-body collision sync
// between `VoxelWorldNode` (`bro.voxeldag`) and `bro.dynamics.World`:
//   - world.syncVoxelWorld(voxelWorldOrNodeOrScene, options?)
//   - world.removeVoxelWorld(voxelWorldOrNodeOrScene?)

#include "bronze_host/host_voxeldag_internal.h"
#include "bronze_host/native_dynamics_internal.h"
#include "bronze_host/native_scene_internal.h"
#include "embed/embed_object_builder.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/scene_graph.h"

#include <bromesh/mesh_data.h>

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

namespace {

struct SyncedVoxelKey {
    uint32_t nodeId = 0;
    uint32_t regionId = 0;
    bool operator==(const SyncedVoxelKey& o) const noexcept {
        return nodeId == o.nodeId && regionId == o.regionId;
    }
};

struct SyncedVoxelKeyHash {
    size_t operator()(const SyncedVoxelKey& k) const noexcept {
        return (static_cast<size_t>(k.nodeId) << 32) ^ static_cast<size_t>(k.regionId);
    }
};

struct SyncedVoxelEntry {
    uint32_t bodyId = bro::dynamics::kWorld;
    uint64_t generation = 0;
    size_t triangles = 0;
};

using WorldVoxelMap = std::unordered_map<SyncedVoxelKey, SyncedVoxelEntry, SyncedVoxelKeyHash>;

// Trivially-destructible thread_local pointer (matches t_worlds lifecycle).
static thread_local std::unordered_map<int32_t, WorldVoxelMap>* t_voxelColliders = nullptr;

std::unordered_map<int32_t, WorldVoxelMap>& voxelColliderTable() {
    if (!t_voxelColliders) t_voxelColliders = new std::unordered_map<int32_t, WorldVoxelMap>();
    return *t_voxelColliders;
}

bool collectVoxelNodes(ev::Value source, std::vector<scene::VoxelWorldNode*>& outNodes) {
    outNodes.clear();
    if (!ev::isObject(source)) return false;

    // 1. VoxelDagWorld handle from `bro.voxeldag.createWorld(scene)`
    if (auto* wh = static_cast<voxeldag_detail::WorldHandle*>(voxeldag_detail::g_worldClass.unwrap(source))) {
        auto tok = wh->token.lock();
        if (tok && tok->graph) {
            scene::SceneNode* n = tok->graph->findById(wh->nodeId);
            if (n && n->type() == scene::SceneNode::Type::VoxelWorld) {
                outNodes.push_back(static_cast<scene::VoxelWorldNode*>(n));
                return true;
            }
        }
        return false;
    }

    // 2. SceneNode handle of type VoxelWorld
    if (scene::SceneNode* n = unwrapSceneNode(source)) {
        if (n->type() == scene::SceneNode::Type::VoxelWorld) {
            outNodes.push_back(static_cast<scene::VoxelWorldNode*>(n));
            return true;
        }
        return false;
    }

    // 3. SceneGraph handle (collect all VoxelWorldNodes under root)
    if (scene::SceneGraph* g = unwrapSceneGraph(source)) {
        auto walk = [&](auto&& self, scene::SceneNode* node) -> void {
            if (!node) return;
            if (node->type() == scene::SceneNode::Type::VoxelWorld) {
                outNodes.push_back(static_cast<scene::VoxelWorldNode*>(node));
            }
            for (scene::SceneNode* ch : node->children()) self(self, ch);
        };
        if (g->root()) walk(walk, g->root());
        return true;
    }

    return false;
}

}  // namespace

void forgetVoxelColliders(int32_t worldId) noexcept {
    if (!t_voxelColliders) return;
    t_voxelColliders->erase(worldId);
}

void releaseVoxelColliders() noexcept {
    if (!t_voxelColliders) return;
    auto* tbl = t_voxelColliders;
    t_voxelColliders = nullptr;
    delete tbl;
}

ev::Value HostDynamicsWorld::syncVoxelWorld(ev::Value sourceVal, std::optional<ev::Value> optionsOpt) {
    bro::dynamics::World* w = worldOf(worldId);
    if (!w) {
        ev::throwError("bro.dynamics: syncVoxelWorld: world has been destroyed");
        return ev::undefined();
    }

    ev::Persistent srcP(sourceVal);
    ev::Persistent optsP(optionsOpt ? *optionsOpt : ev::undefined());

    std::vector<scene::VoxelWorldNode*> nodes;
    if (!collectVoxelNodes(srcP.get(), nodes)) {
        ev::throwTypeError("bro.dynamics: syncVoxelWorld expects a VoxelWorld (bro.voxeldag), VoxelWorldNode, or SceneGraph");
        return ev::undefined();
    }

    size_t maxTrisPerRegion = 131072u;
    float friction = 0.7f;
    float restitution = 0.05f;
    uint32_t layers = 1u;
    uint32_t mask = 0xFFFFFFFFu;
    bool force = false;
    bool includeFoliage = false;
    if (ev::isObject(optsP.get())) {
        const double mt = readNumProp(optsP.get(), "maxTrianglesPerRegion", static_cast<double>(maxTrisPerRegion));
        if (mt > 0.0) maxTrisPerRegion = static_cast<size_t>(std::clamp(mt, 64.0, 2000000.0));
        friction = static_cast<float>(std::clamp(readNumProp(optsP.get(), "friction", friction), 0.0, 10.0));
        restitution = static_cast<float>(std::clamp(readNumProp(optsP.get(), "restitution", restitution), 0.0, 1.0));
        layers = parseLayers(optsP.get());
        mask = parseMask(optsP.get());
        ev::Value fv = ev::getProperty(optsP.get(), "force");
        if (!ev::isUndefined(fv)) force = ev::toBool(fv);
        ev::Value folV = ev::getProperty(optsP.get(), "includeFoliage");
        if (!ev::isUndefined(folV)) includeFoliage = ev::toBool(folV);
    }

    WorldVoxelMap& wmap = voxelColliderTable()[worldId];
    uint32_t updatedRegions = 0;
    uint32_t removedRegions = 0;
    uint32_t unchangedRegions = 0;
    size_t totalTriangles = 0;
    std::vector<int32_t> activeBodyIds;

    for (scene::VoxelWorldNode* vw : nodes) {
        const uint32_t nid = vw->id();
        std::unordered_set<uint32_t> activeRegionIds;
        activeRegionIds.reserve(vw->regions().size());

        for (const scene::VoxelRegion& reg : vw->regions()) {
            const bool enabled = (reg.flags & scene::kVoxelRegionEnabled) != 0u;
            const bool foliage = (reg.flags & scene::kVoxelRegionFoliage) != 0u;
            if (!enabled || (foliage && !includeFoliage) || reg.rootNode == bromesh::kDagNullNode) {
                continue;
            }
            activeRegionIds.insert(reg.id);
            const SyncedVoxelKey key{nid, reg.id};
            auto it = wmap.find(key);
            if (!force && it != wmap.end() && it->second.generation == reg.generation &&
                it->second.bodyId != bro::dynamics::kWorld && w->hasBody(it->second.bodyId)) {
                ++unchangedRegions;
                totalTriangles += it->second.triangles;
                activeBodyIds.push_back(namedId(it->second.bodyId));
                continue;
            }

            // Region is new or mutated: remove stale body and re-extract only this region.
            if (it != wmap.end()) {
                if (it->second.bodyId != bro::dynamics::kWorld && w->hasBody(it->second.bodyId)) {
                    w->removeBody(it->second.bodyId);
                }
                wmap.erase(it);
            }

            bromesh::MeshData mesh;
            vw->extractRegionBoundaryMesh(reg.id, nullptr, maxTrisPerRegion, mesh);
            const size_t nVerts = mesh.positions.size() / 3u;
            const size_t nTris = mesh.indices.size() / 3u;
            if (nVerts < 3u || nTris == 0u) {
                ++updatedRegions;
                continue;
            }

            std::vector<int32_t> i32Idx(mesh.indices.size());
            for (size_t k = 0; k < mesh.indices.size(); ++k) {
                i32Idx[k] = static_cast<int32_t>(mesh.indices[k]);
            }

            bro::dynamics::BodyDesc desc;
            desc.mass = 0.0f;
            desc.friction = friction;
            desc.restitution = restitution;
            desc.layers = layers;
            desc.mask = mask;

            const uint32_t bodyId = w->addMesh(desc, mesh.positions.data(), static_cast<int>(nVerts),
                                               i32Idx.data(), static_cast<int>(nTris));
            if (bodyId != bro::dynamics::kWorld) {
                wmap[key] = SyncedVoxelEntry{bodyId, reg.generation, nTris};
                ++updatedRegions;
                totalTriangles += nTris;
                activeBodyIds.push_back(namedId(bodyId));
            }
        }

        // Remove colliders for regions of this VoxelWorldNode that were removed, disabled, or emptied.
        for (auto it = wmap.begin(); it != wmap.end();) {
            if (it->first.nodeId == nid && activeRegionIds.find(it->first.regionId) == activeRegionIds.end()) {
                if (it->second.bodyId != bro::dynamics::kWorld && w->hasBody(it->second.bodyId)) {
                    w->removeBody(it->second.bodyId);
                }
                it = wmap.erase(it);
                ++removedRegions;
            } else {
                ++it;
            }
        }
    }

    ev::Persistent bodiesArr(makeI32Array(activeBodyIds));
    ev::ObjectBuilder out;
    out.set("updatedRegions", ev::fromDouble(static_cast<double>(updatedRegions)));
    out.set("removedRegions", ev::fromDouble(static_cast<double>(removedRegions)));
    out.set("unchangedRegions", ev::fromDouble(static_cast<double>(unchangedRegions)));
    out.set("activeBodies", ev::fromDouble(static_cast<double>(activeBodyIds.size())));
    out.set("triangles", ev::fromDouble(static_cast<double>(totalTriangles)));
    out.set("bodies", bodiesArr.get());
    return out.get();
}

int32_t HostDynamicsWorld::removeVoxelWorld(std::optional<ev::Value> sourceOpt) {
    bro::dynamics::World* w = worldOf(worldId);
    if (!w || !t_voxelColliders) return 0;
    auto wit = t_voxelColliders->find(worldId);
    if (wit == t_voxelColliders->end()) return 0;
    WorldVoxelMap& wmap = wit->second;

    int32_t removed = 0;
    if (!sourceOpt || ev::isUndefined(*sourceOpt) || ev::isNull(*sourceOpt)) {
        for (const auto& [k, e] : wmap) {
            if (e.bodyId != bro::dynamics::kWorld && w->hasBody(e.bodyId)) {
                w->removeBody(e.bodyId);
                ++removed;
            }
        }
        wmap.clear();
        return removed;
    }

    std::vector<scene::VoxelWorldNode*> nodes;
    if (!collectVoxelNodes(*sourceOpt, nodes)) {
        ev::throwTypeError("bro.dynamics: removeVoxelWorld expects a VoxelWorld, VoxelWorldNode, SceneGraph, or undefined");
        return 0;
    }
    std::unordered_set<uint32_t> targetIds;
    for (scene::VoxelWorldNode* vw : nodes) targetIds.insert(vw->id());

    for (auto it = wmap.begin(); it != wmap.end();) {
        if (targetIds.count(it->first.nodeId)) {
            if (it->second.bodyId != bro::dynamics::kWorld && w->hasBody(it->second.bodyId)) {
                w->removeBody(it->second.bodyId);
                ++removed;
            }
            it = wmap.erase(it);
        } else {
            ++it;
        }
    }
    return removed;
}

}  // namespace bro::bronze_host::dynamics_detail
