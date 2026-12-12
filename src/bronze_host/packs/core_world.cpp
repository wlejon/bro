// Core 3D world, mesh, rigging, and game-AI navmesh installers (always in bro_bronze_host).

#include "bronze_host/host_extensions.h"

#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/native_scene_internal.h"
#include "dynamics/world.h"
#include "engine/engine.h"
#include "engine/navmesh_subsystem.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/scene_gpu_mesh_readback.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"

#include "api/api.h"  // brokit::api::resolveAssetPath
#include <brogameagent/api.h>
#include <brogameagent/types.h>
#include <bromath/aabb.h>
#include <bromath/mat.h>
#include <bromath/vec.h>
#include <bromesh/api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

dynamics::World* bakeWorld(bronze::Value rootVal, uint32_t& mask) {
    bronze::embed::Persistent root(rootVal);
    dynamics::World* world = dynamicsWorld(dynamicsWorldId(bronze::embed::getProperty(root.get(), "fromDynamics")));
    mask = 0xffffffffu;
    bronze::Value mv = bronze::embed::getProperty(root.get(), "dynamicsMask");
    if (bronze::embed::isNumber(mv)) mask = static_cast<uint32_t>(static_cast<int64_t>(bronze::embed::toDouble(mv)));
    return world;
}

bool collectNavGeometry(bronze::Value rootValIn, std::vector<float>& xyz,
                        std::vector<uint32_t>& indices, std::string& err) {
    bronze::embed::Persistent rootVal(rootValIn);
    {
        uint32_t mask = 0;
        if (dynamics::World* world = bakeWorld(rootVal.get(), mask)) world->fixedTriangles(mask, xyz, indices);
    }

    // Optional `fromScene` (SceneGraph: VoxelWorldNode, MeshNode incl. GPU VB, InstancedMeshNode incl. GPU rows).
    {
        bronze::Value fromSceneV = bronze::embed::getProperty(rootVal.get(), "fromScene");
        if (!bronze::embed::isUndefined(fromSceneV) && !bronze::embed::isNull(fromSceneV)) {
            scene::SceneGraph* sg = bronze::embed::isObject(fromSceneV) ? unwrapSceneGraph(fromSceneV) : nullptr;
            if (!sg) {
                err = "bakeNavMesh: fromScene must be a SceneGraph";
                return false;
            }
            bool hasBounds = false;
            bromath::AABB3 bounds{{-1e6f, -1e6f, -1e6f}, {1e6f, 1e6f, 1e6f}};
            bronze::Value sbV = bronze::embed::getProperty(rootVal.get(), "sceneBounds");
            if (bronze::embed::isObject(sbV)) {
                bronze::embed::Persistent sb(sbV);
                auto readF = [&](const char* k, float& out) -> bool {
                    bronze::Value v = bronze::embed::getProperty(sb.get(), k);
                    if (!bronze::embed::isNumber(v)) return false;
                    const double d = bronze::embed::toDouble(v);
                    if (!std::isfinite(d)) return false;
                    out = static_cast<float>(d);
                    return true;
                };
                float minX = 0.0f, minZ = 0.0f, maxX = 0.0f, maxZ = 0.0f;
                if (!readF("minX", minX) || !readF("minZ", minZ) || !readF("maxX", maxX) || !readF("maxZ", maxZ)) {
                    err = "bakeNavMesh: sceneBounds requires finite minX, minZ, maxX, maxZ";
                    return false;
                }
                float minY = -1e6f, maxY = 1e6f;
                readF("minY", minY);
                readF("maxY", maxY);
                bounds.min = {std::min(minX, maxX), std::min(minY, maxY), std::min(minZ, maxZ)};
                bounds.max = {std::max(minX, maxX), std::max(minY, maxY), std::max(minZ, maxZ)};
                hasBounds = true;
            }

            std::vector<std::string> ignoreNodes;
            bronze::Value igV = bronze::embed::getProperty(rootVal.get(), "ignoreNodes");
            if (bronze::embed::isObject(igV)) {
                bronze::embed::Persistent ig(igV);
                bronze::Value lv = bronze::embed::getProperty(ig.get(), "length");
                if (bronze::embed::isNumber(lv)) {
                    const uint32_t n = static_cast<uint32_t>(std::clamp(bronze::embed::toDouble(lv), 0.0, 4096.0));
                    for (uint32_t i = 0; i < n; ++i) {
                        bronze::Value s = bronze::embed::getElement(ig.get(), i);
                        if (bronze::embed::isString(s)) ignoreNodes.push_back(bronze::embed::toUtf8(s));
                    }
                }
            }
            auto isIgnored = [&](const std::string& name) -> bool {
                for (const auto& needle : ignoreNodes) {
                    if (!needle.empty() && name.find(needle) != std::string::npos) return true;
                }
                return false;
            };

            size_t maxSceneTris = 200000u;
            bronze::Value mtV = bronze::embed::getProperty(rootVal.get(), "maxSceneTriangles");
            if (bronze::embed::isNumber(mtV) && std::isfinite(bronze::embed::toDouble(mtV))) {
                maxSceneTris = static_cast<size_t>(std::clamp(bronze::embed::toDouble(mtV), 1000.0, 2000000.0));
            }
            size_t sceneTrisAdded = 0;

            auto appendMeshWorld = [&](const bromesh::MeshData& md, const bromath::Mat4& wm, bool isIdentity) {
                if (sceneTrisAdded >= maxSceneTris) return;
                const size_t vc = md.vertexCount();
                const size_t tc = md.triangleCount();
                if (vc == 0 || tc == 0) return;
                bool flip = false;
                if (!isIdentity) {
                    const float* d = wm.data;
                    const bromath::Vec3 c0{d[0], d[1], d[2]}, c1{d[4], d[5], d[6]}, c2{d[8], d[9], d[10]};
                    const float det = bromath::vdot(c0, bromath::vcross(c1, c2));
                    if (!std::isfinite(det) || std::fabs(det) < 1e-12f) return;
                    flip = (det < 0.0f);
                }
                const uint32_t baseV = static_cast<uint32_t>(xyz.size() / 3);
                xyz.reserve(xyz.size() + vc * 3);
                for (size_t i = 0; i < vc; ++i) {
                    bromath::Vec3 p{md.positions[i * 3], md.positions[i * 3 + 1], md.positions[i * 3 + 2]};
                    if (!isIdentity) p = bromath::mtransformPoint(wm, p);
                    xyz.push_back(p.x);
                    xyz.push_back(p.y);
                    xyz.push_back(p.z);
                }
                for (size_t t = 0; t < tc && sceneTrisAdded < maxSceneTris; ++t) {
                    const uint32_t i0 = md.indices[t * 3 + 0];
                    const uint32_t i1 = md.indices[t * 3 + 1];
                    const uint32_t i2 = md.indices[t * 3 + 2];
                    if (i0 >= vc || i1 >= vc || i2 >= vc) continue;
                    if (hasBounds) {
                        const float* p0 = &xyz[(baseV + i0) * 3];
                        const float* p1 = &xyz[(baseV + i1) * 3];
                        const float* p2 = &xyz[(baseV + i2) * 3];
                        const bromath::AABB3 tb{
                            {std::min({p0[0], p1[0], p2[0]}), std::min({p0[1], p1[1], p2[1]}), std::min({p0[2], p1[2], p2[2]})},
                            {std::max({p0[0], p1[0], p2[0]}), std::max({p0[1], p1[1], p2[1]}), std::max({p0[2], p1[2], p2[2]})},
                        };
                        if (!bromath::aintersects(tb, bounds)) continue;
                    }
                    if (!flip) {
                        indices.push_back(baseV + i0);
                        indices.push_back(baseV + i1);
                        indices.push_back(baseV + i2);
                    } else {
                        indices.push_back(baseV + i0);
                        indices.push_back(baseV + i2);
                        indices.push_back(baseV + i1);
                    }
                    ++sceneTrisAdded;
                }
            };

            render::VulkanCompute* compute = sg->renderer().vulkanCompute();
            auto walkScene = [&](auto&& self, scene::SceneNode* node) -> void {
                if (!node || !node->visible() || sceneTrisAdded >= maxSceneTris) return;
                if (!node->name().empty() && isIgnored(node->name())) return;

                if (node->type() == scene::SceneNode::Type::VoxelWorld) {
                    auto* vw = static_cast<scene::VoxelWorldNode*>(node);
                    if (vw->hasRenderableRegions()) {
                        bromesh::MeshData voxMesh;
                        vw->extractBoundaryMesh(hasBounds ? &bounds : nullptr, maxSceneTris - sceneTrisAdded, voxMesh);
                        appendMeshWorld(voxMesh, bromath::midentity(), true);
                    }
                } else if (node->type() == scene::SceneNode::Type::GaussianSplat) {
                    auto* sn = static_cast<scene::GaussianSplatNode*>(node);
                    if (!sn->proxyMesh().empty()) {
                        const bromath::Mat4 wm = sn->worldMatrix();
                        if (!hasBounds || bromath::aintersects(bromath::atransform(sn->proxyBounds(), wm), bounds)) {
                            appendMeshWorld(sn->proxyMesh(), wm, false);
                        }
                    }
                } else if (node->type() == scene::SceneNode::Type::Mesh) {
                    auto* mn = static_cast<scene::MeshNode*>(node);
                    bromesh::MeshData gpuMesh;
                    const bromesh::MeshData* mdPtr = nullptr;
                    if (mn->externalVertexBuffer() && scene::readGpuMeshNodeGeometry(*mn, compute, gpuMesh)) {
                        mdPtr = &gpuMesh;
                    } else {
                        mdPtr = &mn->currentMesh();
                    }
                    if (mdPtr && !mdPtr->positions.empty() && !mdPtr->indices.empty()) {
                        const bromath::Mat4 wm = mn->worldMatrix();
                        if (!hasBounds || bromath::aintersects(bromath::atransform(mn->localBounds(), wm), bounds)) {
                            appendMeshWorld(*mdPtr, wm, false);
                        }
                    }
                } else if (node->type() == scene::SceneNode::Type::InstancedMesh) {
                    auto* im = static_cast<scene::InstancedMeshNode*>(node);
                    const bromesh::MeshData& md = im->mesh().empty() && im->hasLods() ? im->lods()[0].mesh : im->mesh();
                    if (!im->isScatter() && !im->isTube() && !md.positions.empty() && !md.indices.empty() && im->instanceCount() > 0) {
                        const bromath::Mat4 nodeWorld = im->worldMatrix();
                        const bromath::AABB3 localBox = im->effectiveLocalBounds();
                        auto emitRow = [&](const float rows[12]) {
                            if (sceneTrisAdded >= maxSceneTris) return;
                            for (int k = 0; k < 12; ++k) if (!std::isfinite(rows[k])) return;
                            bromath::Mat4 il = bromath::midentity();
                            il.at(0, 0) = rows[0]; il.at(0, 1) = rows[1]; il.at(0, 2) = rows[2]; il.at(0, 3) = rows[3];
                            il.at(1, 0) = rows[4]; il.at(1, 1) = rows[5]; il.at(1, 2) = rows[6]; il.at(1, 3) = rows[7];
                            il.at(2, 0) = rows[8]; il.at(2, 1) = rows[9]; il.at(2, 2) = rows[10]; il.at(2, 3) = rows[11];
                            const bromath::Mat4 wm = bromath::mmul(nodeWorld, il);
                            if (hasBounds && !bromath::aintersects(bromath::atransform(localBox, wm), bounds)) return;
                            appendMeshWorld(md, wm, false);
                        };
                        if (im->instanceRowsBuffer() != nullptr) {
                            std::vector<std::array<float, 12>> gpuRows;
                            if (scene::readGpuInstancedRows(*im, compute, 65536u, gpuRows)) {
                                for (const auto& r : gpuRows) emitRow(r.data());
                            }
                        } else {
                            for (size_t i = 0; i < im->instanceCount() && sceneTrisAdded < maxSceneTris; ++i) {
                                float rows[12];
                                if (im->instanceRows(i, rows)) emitRow(rows);
                            }
                        }
                    }
                }
                for (scene::SceneNode* ch : node->children()) self(self, ch);
            };
            if (sg->root()) walkScene(walkScene, sg->root());
        }
    }

    bronze::Value fromTerrainV = bronze::embed::getProperty(rootVal.get(), "fromTerrain");
    if (bronze::embed::isUndefined(fromTerrainV) || bronze::embed::isNull(fromTerrainV)) return true;
    HostTerrainCell* tc = bronze::embed::isObject(fromTerrainV) ? terrainCellOf(fromTerrainV) : nullptr;
    if (!tc) {
        err = "bakeNavMesh: fromTerrain must be a scene.createTerrain() object";
        return false;
    }
    bronze::Value boundsV = bronze::embed::getProperty(rootVal.get(), "terrainBounds");
    if (!bronze::embed::isObject(boundsV)) {
        err = "bakeNavMesh: fromTerrain requires terrainBounds: {minX, minZ, maxX, maxZ}";
        return false;
    }
    bronze::embed::Persistent boundsRoot(boundsV);
    auto readBound = [&](const char* key, float& out) -> bool {
        bronze::Value v = bronze::embed::getProperty(boundsRoot.get(), key);
        if (!bronze::embed::isNumber(v)) return false;
        const double d = bronze::embed::toDouble(v);
        if (!std::isfinite(d)) return false;
        out = static_cast<float>(d);
        return true;
    };
    float minX = 0.0f, minZ = 0.0f, maxX = 0.0f, maxZ = 0.0f;
    if (!readBound("minX", minX) || !readBound("minZ", minZ) ||
        !readBound("maxX", maxX) || !readBound("maxZ", maxZ)) {
        err = "bakeNavMesh: terrainBounds requires finite minX, minZ, maxX, maxZ";
        return false;
    }
    auto readRootFloat = [&](const char* key, float def) -> float {
        bronze::Value v = bronze::embed::getProperty(rootVal.get(), key);
        if (!bronze::embed::isNumber(v)) return def;
        const double d = bronze::embed::toDouble(v);
        return std::isfinite(d) ? static_cast<float>(d) : def;
    };
    float step = readRootFloat("terrainStep", 1.0f);
    if (step <= 0.0f) step = 1.0f;
    float rayStart = readRootFloat("terrainRayStart", 100.0f);
    float rayLength = readRootFloat("terrainRayLength", 200.0f);

    if (maxX < minX || maxZ < minZ) return true;
    const double rawNx = std::floor(static_cast<double>(maxX - minX) / step) + 1.0;
    const double rawNz = std::floor(static_cast<double>(maxZ - minZ) / step) + 1.0;
    if (!(rawNx >= 2.0 && rawNz >= 2.0 && rawNx <= 4096.0 && rawNz <= 4096.0 && rawNx * rawNz <= 4194304.0)) {
        err = "bakeNavMesh: terrain grid dimensions out of range";
        return false;
    }
    const int nx = static_cast<int>(rawNx);
    const int nz = static_cast<int>(rawNz);
    if (nx >= 2 && nz >= 2) {
        uint32_t baseIdx = static_cast<uint32_t>(xyz.size() / 3);
        for (int ix = 0; ix < nx; ++ix) {
            float x = minX + ix * step;
            for (int iz = 0; iz < nz; ++iz) {
                float z = minZ + iz * step;
                float y = 0.0f;
                terrainSampleHeight(tc, x, z, rayStart, rayLength, y);
                xyz.push_back(x);
                xyz.push_back(y);
                xyz.push_back(z);
            }
        }
        for (int ix = 0; ix < nx - 1; ++ix) {
            for (int iz = 0; iz < nz - 1; ++iz) {
                uint32_t v00 = baseIdx + ix * nz + iz;
                uint32_t v01 = baseIdx + ix * nz + (iz + 1);
                uint32_t v10 = baseIdx + (ix + 1) * nz + iz;
                uint32_t v11 = baseIdx + (ix + 1) * nz + (iz + 1);
                indices.push_back(v00);
                indices.push_back(v01);
                indices.push_back(v10);
                indices.push_back(v10);
                indices.push_back(v01);
                indices.push_back(v11);
            }
        }
    }
    return true;
}

bool collectNavObstacles(bronze::Value rootValIn, float minX, float maxX, float minZ, float maxZ,
                         std::vector<brogameagent::AABB>& outBoxes, std::string&) {
    bronze::embed::Persistent rootVal(rootValIn);
    {
        uint32_t mask = 0;
        if (dynamics::World* dyn = bakeWorld(rootVal.get(), mask)) {
            float lo = -1e9f, hi = 1e9f;
            bronze::Value v = bronze::embed::getProperty(rootVal.get(), "dynamicsMinY");
            if (bronze::embed::isNumber(v)) lo = static_cast<float>(bronze::embed::toDouble(v));
            v = bronze::embed::getProperty(rootVal.get(), "dynamicsMaxY");
            if (bronze::embed::isNumber(v)) hi = static_cast<float>(bronze::embed::toDouble(v));
            for (const dynamics::Bounds& b : dyn->fixedBounds(mask)) {
                if (b.max[1] < lo || b.min[1] > hi) continue;
                if (b.min[0] <= minX && b.max[0] >= maxX && b.min[2] <= minZ && b.max[2] >= maxZ) continue;
                outBoxes.push_back(brogameagent::AABB{0.5f * (b.min[0] + b.max[0]), 0.5f * (b.min[2] + b.max[2]),
                                                      0.5f * (b.max[0] - b.min[0]), 0.5f * (b.max[2] - b.min[2])});
            }
        }
    }
    return true;
}

void installGameAiHooks() {
    brogameagent::api::NavMeshHooks hooks;
    hooks.registerNavMeshForPump = [](const std::shared_ptr<brogameagent::NavMesh>& m) {
        bro::engine::registerNavMeshForPump(m);
    };
    hooks.collectGeometry = &collectNavGeometry;
    hooks.collectObstacles = &collectNavObstacles;
    brogameagent::api::setNavMeshHooks(hooks);
}

}  // namespace

void installGameAiJsApi() {
    ensureTensorApi();
    brogameagent::api::installGameAi();
}

void installMeshJsApi() {
    bromesh::api::installMesh();
    bromesh::api::installRigging();
    installSdfGraphGpuExtensions();
}

void installCoreWorldApis(engine::Engine& /*engine*/, bool /*installHooks*/) {
    installGameAiHooks();
    setPathResolverOnce<&bromesh::api::setPathResolver, &brokit::api::resolveAssetPath>();
}

void installWorkerCoreWorldApis() {
    brogameagent::api::installGameAi();
    setPathResolverOnce<&bromesh::api::setPathResolver, &brokit::api::resolveAssetPath>();
    bromesh::api::installMesh();
    bromesh::api::installRigging();
}

void shutdownCoreWorldForReload() {}

}  // namespace bro::bronze_host
