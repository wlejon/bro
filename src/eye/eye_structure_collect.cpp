#include "eye/eye_structure_collect.h"

#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/scene_gpu_mesh_readback.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"

#include <bromesh/analysis/bbox.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>

namespace bro::eye {
namespace {

bool isGroundName(const std::string& name) {
    return name.find("Floor") != std::string::npos ||
           name.find("Ground") != std::string::npos ||
           name.find("Terrain") != std::string::npos ||
           name.find("Bedplate") != std::string::npos;
}

bool passesSpatialFilter(const bromath::AABB3& box, const EyeStructureOptions& opts) {
    if (opts.hasBounds) {
        const bromath::AABB3 bounds{
            {static_cast<float>(std::min(opts.boundsMin[0], opts.boundsMax[0])),
             static_cast<float>(std::min(opts.boundsMin[1], opts.boundsMax[1])),
             static_cast<float>(std::min(opts.boundsMin[2], opts.boundsMax[2]))},
            {static_cast<float>(std::max(opts.boundsMin[0], opts.boundsMax[0])),
             static_cast<float>(std::max(opts.boundsMin[1], opts.boundsMax[1])),
             static_cast<float>(std::max(opts.boundsMin[2], opts.boundsMax[2]))},
        };
        if (!bromath::aintersects(box, bounds)) return false;
    }
    if (opts.hasNear && opts.nearRadius > 0.0) {
        const double cx = opts.nearCenter[0];
        const double cy = opts.nearCenter[1];
        const double cz = opts.nearCenter[2];
        const double dx = std::max({0.0, static_cast<double>(box.min.x) - cx, cx - static_cast<double>(box.max.x)});
        const double dy = std::max({0.0, static_cast<double>(box.min.y) - cy, cy - static_cast<double>(box.max.y)});
        const double dz = std::max({0.0, static_cast<double>(box.min.z) - cz, cz - static_cast<double>(box.max.z)});
        if (dx * dx + dy * dy + dz * dz > opts.nearRadius * opts.nearRadius) return false;
    }
    return true;
}

bool computeSpatialFilterAabb(const EyeStructureOptions& opts, bromath::AABB3& outBox) {
    bool hasAny = false;
    if (opts.hasBounds) {
        outBox = bromath::AABB3{
            {static_cast<float>(std::min(opts.boundsMin[0], opts.boundsMax[0])),
             static_cast<float>(std::min(opts.boundsMin[1], opts.boundsMax[1])),
             static_cast<float>(std::min(opts.boundsMin[2], opts.boundsMax[2]))},
            {static_cast<float>(std::max(opts.boundsMin[0], opts.boundsMax[0])),
             static_cast<float>(std::max(opts.boundsMin[1], opts.boundsMax[1])),
             static_cast<float>(std::max(opts.boundsMin[2], opts.boundsMax[2]))},
        };
        hasAny = true;
    }
    if (opts.hasNear && opts.nearRadius > 0.0) {
        const float r = static_cast<float>(opts.nearRadius);
        const bromath::AABB3 nearBox{
            {static_cast<float>(opts.nearCenter[0]) - r,
             static_cast<float>(opts.nearCenter[1]) - r,
             static_cast<float>(opts.nearCenter[2]) - r},
            {static_cast<float>(opts.nearCenter[0]) + r,
             static_cast<float>(opts.nearCenter[1]) + r,
             static_cast<float>(opts.nearCenter[2]) + r},
        };
        if (!hasAny) {
            outBox = nearBox;
            hasAny = true;
        } else {
            outBox.min.x = std::max(outBox.min.x, nearBox.min.x);
            outBox.min.y = std::max(outBox.min.y, nearBox.min.y);
            outBox.min.z = std::max(outBox.min.z, nearBox.min.z);
            outBox.max.x = std::min(outBox.max.x, nearBox.max.x);
            outBox.max.y = std::min(outBox.max.y, nearBox.max.y);
            outBox.max.z = std::min(outBox.max.z, nearBox.max.z);
        }
    }
    return hasAny;
}

void walkVisible(scene::SceneNode* node,
                 render::VulkanCompute* compute,
                 const EyeStructureOptions& opts,
                 int maxInst,
                 int& instCount,
                 std::vector<StructureMeshEntry>& out) {
    if (!node || !node->visible()) return;

    if (node->type() == scene::SceneNode::Type::Mesh) {
        auto* mn = static_cast<scene::MeshNode*>(node);
        const bromath::Mat4 world = node->worldMatrix();
        const float* d = world.data;
        const bromath::Vec3 c0{d[0], d[1], d[2]}, c1{d[4], d[5], d[6]}, c2{d[8], d[9], d[10]};
        const float det = bromath::vdot(c0, bromath::vcross(c1, c2));

        if (std::isfinite(det) && std::fabs(det) >= 1e-12f) {
            std::shared_ptr<bromesh::MeshData> gpuMesh;
            std::shared_ptr<bromesh::MeshBVH> gpuBvh;
            const bromesh::MeshData* mdPtr = nullptr;
            const bromesh::MeshBVH* bvhPtr = nullptr;
            bromath::AABB3 localBox = mn->posedBounds();

            if (mn->externalVertexBuffer()) {
                auto tmp = std::make_shared<bromesh::MeshData>();
                if (scene::readGpuMeshNodeGeometry(*mn, compute, *tmp) && !tmp->positions.empty() && !tmp->indices.empty()) {
                    gpuMesh = std::move(tmp);
                    gpuBvh = std::make_shared<bromesh::MeshBVH>(bromesh::MeshBVH::build(*gpuMesh));
                    mdPtr = gpuMesh.get();
                    bvhPtr = gpuBvh.get();
                    localBox = gpuBvh->empty() ? bromesh::computeBBox(*gpuMesh) : gpuBvh->bounds();
                }
            }
            if (!mdPtr) {
                const auto& md = mn->asSkinnedMesh() ? mn->posedMesh() : mn->currentMesh();
                if (!md.positions.empty() && !md.indices.empty()) {
                    mdPtr = &md;
                    bvhPtr = &mn->posedBvh();
                }
            }

            if (mdPtr && bvhPtr) {
                const bromath::AABB3 box = worldAabb(localBox, world);
                if (passesSpatialFilter(box, opts)) {
                    StructureMeshEntry me;
                    me.sceneNode = mn;
                    me.mesh = mdPtr;
                    me.bvh = bvhPtr;
                    me.ownedMesh = std::move(gpuMesh);
                    me.ownedBvh = std::move(gpuBvh);
                    me.instanced = false;
                    me.twoSided = mn->twoSided();
                    me.alpha = mn->color()[3];
                    me.baseName = node->name().empty() ? ("mesh#" + std::to_string(node->id())) : node->name();
                    me.name = me.baseName;
                    me.world = world;
                    me.invWorld = bromath::minverse(world);
                    me.worldBox = box;
                    me.detSign = det < 0.0f ? -1.0f : 1.0f;
                    me.ignored = containsAny(me.name, opts.ignoreFloating);
                    me.walkIgnored = containsAny(me.name, opts.interiorWalk.ignoreNodes);
                    me.groundNamed = isGroundName(me.name);
                    const bromath::Vec3 ctr = bromath::acenter(me.worldBox);
                    me.grounded = me.groundNamed || (me.worldBox.min.y <= opts.sampleGroundY(ctr.x, ctr.z) + 0.05);
                    out.push_back(std::move(me));
                }
            }
        }
    } else if (node->type() == scene::SceneNode::Type::InstancedMesh) {
        auto* im = static_cast<scene::InstancedMeshNode*>(node);
        const bromesh::MeshData& md = im->mesh().empty() && im->hasLods() ? im->lods()[0].mesh : im->mesh();
        if (!im->isScatter() && !im->isTube() && !md.positions.empty() && !md.indices.empty() && im->instanceCount() > 0) {
            const bromath::Mat4 nodeWorld = node->worldMatrix();
            const bromath::AABB3 localBox = im->effectiveLocalBounds();
            const bromesh::MeshBVH* sharedBvh = im->mesh().empty() && im->hasLods() ? &im->lod0Bvh() : &im->bvh();
            const std::string baseName = node->name().empty() ? ("inst#" + std::to_string(node->id())) : node->name();
            const bool baseIgnored = containsAny(baseName, opts.ignoreFloating);
            const bool baseWalkIgnored = containsAny(baseName, opts.interiorWalk.ignoreNodes);
            const bool groundNamed = isGroundName(baseName);
            const float alpha = im->color()[3];
            const bool twoSided = im->doubleSided();

            auto emitInstance = [&](size_t i, const float rows[12]) {
                if (instCount >= maxInst) return;
                for (int k = 0; k < 12; ++k) {
                    if (!std::isfinite(rows[k])) return;
                }
                const bromath::Vec3 rc0{rows[0], rows[4], rows[8]};
                const bromath::Vec3 rc1{rows[1], rows[5], rows[9]};
                const bromath::Vec3 rc2{rows[2], rows[6], rows[10]};
                if (bromath::vlen2(rc0) < 1e-12f || bromath::vlen2(rc1) < 1e-12f || bromath::vlen2(rc2) < 1e-12f) {
                    return;
                }
                const float localDet = bromath::vdot(rc0, bromath::vcross(rc1, rc2));
                if (!std::isfinite(localDet) || std::fabs(localDet) < 1e-12f) return;

                bromath::Mat4 instLocal = bromath::midentity();
                instLocal.at(0, 0) = rows[0]; instLocal.at(0, 1) = rows[1]; instLocal.at(0, 2) = rows[2]; instLocal.at(0, 3) = rows[3];
                instLocal.at(1, 0) = rows[4]; instLocal.at(1, 1) = rows[5]; instLocal.at(1, 2) = rows[6]; instLocal.at(1, 3) = rows[7];
                instLocal.at(2, 0) = rows[8]; instLocal.at(2, 1) = rows[9]; instLocal.at(2, 2) = rows[10]; instLocal.at(2, 3) = rows[11];

                const bromath::Mat4 world = bromath::mmul(nodeWorld, instLocal);
                const float* d = world.data;
                const bromath::Vec3 c0{d[0], d[1], d[2]}, c1{d[4], d[5], d[6]}, c2{d[8], d[9], d[10]};
                const float det = bromath::vdot(c0, bromath::vcross(c1, c2));
                if (!std::isfinite(det) || std::fabs(det) < 1e-12f) return;

                const bromath::AABB3 box = worldAabb(localBox, world);
                if (!passesSpatialFilter(box, opts)) return;

                StructureMeshEntry me;
                me.sceneNode = im;
                me.instSource = im;
                me.mesh = &md;
                me.bvh = sharedBvh;
                me.instanced = true;
                me.instanceIndex = i;
                me.twoSided = twoSided;
                me.alpha = alpha;
                me.baseName = baseName;
                me.name = baseName + "#" + std::to_string(i);
                me.world = world;
                me.invWorld = bromath::minverse(world);
                me.worldBox = box;
                me.detSign = det < 0.0f ? -1.0f : 1.0f;
                me.ignored = baseIgnored || containsAny(me.name, opts.ignoreFloating);
                me.walkIgnored = baseWalkIgnored || containsAny(me.name, opts.interiorWalk.ignoreNodes);
                me.groundNamed = groundNamed;
                const bromath::Vec3 ctr = bromath::acenter(me.worldBox);
                me.grounded = me.groundNamed || (me.worldBox.min.y <= opts.sampleGroundY(ctr.x, ctr.z) + 0.05);
                out.push_back(std::move(me));
                ++instCount;
            };

            if (im->instanceRowsBuffer() != nullptr) {
                std::vector<std::array<float, 12>> gpuRows;
                const size_t budget = static_cast<size_t>(std::max(0, maxInst - instCount));
                if (scene::readGpuInstancedRows(*im, compute, budget, gpuRows)) {
                    for (size_t i = 0; i < gpuRows.size() && instCount < maxInst; ++i) {
                        emitInstance(i, gpuRows[i].data());
                    }
                }
            } else {
                for (size_t i = 0; i < im->instanceCount() && instCount < maxInst; ++i) {
                    float rows[12];
                    if (im->instanceRows(i, rows)) emitInstance(i, rows);
                }
            }
        }
    } else if (node->type() == scene::SceneNode::Type::VoxelWorld) {
        auto* vw = static_cast<scene::VoxelWorldNode*>(node);
        if (vw->hasRenderableRegions()) {
            bromath::AABB3 filterBox{};
            const bool hasFilter = computeSpatialFilterAabb(opts, filterBox);
            auto voxMesh = std::make_shared<bromesh::MeshData>();
            vw->extractBoundaryMesh(hasFilter ? &filterBox : nullptr, 120000u, *voxMesh);
            if (!voxMesh->positions.empty() && !voxMesh->indices.empty()) {
                auto voxBvh = std::make_shared<bromesh::MeshBVH>(bromesh::MeshBVH::build(*voxMesh));
                const bromath::AABB3 box = voxBvh->empty() ? bromesh::computeBBox(*voxMesh) : voxBvh->bounds();
                if (passesSpatialFilter(box, opts)) {
                    StructureMeshEntry me;
                    me.sceneNode = vw;
                    me.mesh = voxMesh.get();
                    me.bvh = voxBvh.get();
                    me.ownedMesh = std::move(voxMesh);
                    me.ownedBvh = std::move(voxBvh);
                    me.instanced = false;
                    me.twoSided = false;
                    me.alpha = 1.0f;
                    me.baseName = node->name().empty() ? ("voxel#" + std::to_string(node->id())) : node->name();
                    me.name = me.baseName;
                    me.world = bromath::midentity();
                    me.invWorld = bromath::midentity();
                    me.worldBox = box;
                    me.detSign = 1.0f;
                    me.ignored = containsAny(me.name, opts.ignoreFloating);
                    me.walkIgnored = containsAny(me.name, opts.interiorWalk.ignoreNodes);
                    me.groundNamed = isGroundName(me.name);
                    me.grounded = true;
                    out.push_back(std::move(me));
                }
            }
        }
    }

    for (scene::SceneNode* ch : node->children()) {
        walkVisible(ch, compute, opts, maxInst, instCount, out);
    }
}

}  // namespace

std::vector<StructureMeshEntry> collectStructureEntries(scene::SceneGraph& graph,
                                                        const EyeStructureOptions& opts,
                                                        int& outInstancedCount) {
    outInstancedCount = 0;
    std::vector<StructureMeshEntry> entries;
    const int maxInst = std::clamp(opts.maxInstances, 1, 65536);
    render::VulkanCompute* compute = graph.renderer().vulkanCompute();
    walkVisible(graph.root(), compute, opts, maxInst, outInstancedCount, entries);
    return entries;
}

}  // namespace bro::eye
