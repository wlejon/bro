#include "scene/vulkan/rt/scene_ray_world.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/skinned_mesh_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/scene_node.h"
#include "scene/vulkan/draw/pass_voxel_dag.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "util/log.h"
#include "util/parallel.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <string_view>
#include <unordered_map>

#include "rt_bake_vert.bk.src.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"

namespace bro::scene::vk {

namespace {

// An instance farther off than this (m), and smaller than this for how far it
// is, is left out of the picture's rays: what one meets of it is no more than a
// speck of one pixel's light.
constexpr float kSmallNear = 30.0f, kSmallShare = 0.02f;

// Convert column-major 4x4 float matrix `m` into row-major 3x4 VkTransformMatrixKHR.
VkTransformMatrixKHR mat4ToVkTransform(const float m[16]) {
    VkTransformMatrixKHR t{};
    t.matrix[0][0] = m[0];  t.matrix[0][1] = m[4];  t.matrix[0][2] = m[8];   t.matrix[0][3] = m[12];
    t.matrix[1][0] = m[1];  t.matrix[1][1] = m[5];  t.matrix[1][2] = m[9];   t.matrix[1][3] = m[13];
    t.matrix[2][0] = m[2];  t.matrix[2][1] = m[6];  t.matrix[2][2] = m[10];  t.matrix[2][3] = m[14];
    return t;
}

// Multiply column-major node model `M` (camera-relative) by row-major 3x4 instance affine `I`.
VkTransformMatrixKHR composeNodeAndInstance(const float m[16], const float inst[12]) {
    // Instance affine rows: r0 = inst[0..3], r1 = inst[4..7], r2 = inst[8..11]
    // M is column-major: M[row + col*4]
    VkTransformMatrixKHR t{};
    for (int r = 0; r < 3; ++r) {
        const float m0 = m[r + 0], m1 = m[r + 4], m2 = m[r + 8], m3 = m[r + 12];
        t.matrix[r][0] = m0 * inst[0] + m1 * inst[4] + m2 * inst[8];
        t.matrix[r][1] = m0 * inst[1] + m1 * inst[5] + m2 * inst[9];
        t.matrix[r][2] = m0 * inst[2] + m1 * inst[6] + m2 * inst[10];
        t.matrix[r][3] = m0 * inst[3] + m1 * inst[7] + m2 * inst[11] + m3;
    }
    return t;
}

uint32_t floatToBits(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

VkDeviceAddress alignUp(VkDeviceAddress addr, VkDeviceSize align) {
    if (align <= 1) return addr;
    return (addr + align - 1) & ~(align - 1);
}

// (Asked of each mesh, each frame: nothing is allocated for it.)
bool isGlassLikeName(const std::string& name) {
    static constexpr std::string_view kWords[] = {"glass", "window", "pane", "glazing", "skylight"};
    const auto same = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; };
    for (const std::string_view word : kWords)
        if (std::search(name.begin(), name.end(), word.begin(), word.end(), same) != name.end()) return true;
    return false;
}

uint32_t packRtMeta3(uint32_t vcolMode, float transmission, uint32_t nodeId) {
    const uint32_t tb = static_cast<uint32_t>(std::clamp(transmission, 0.0f, 1.0f) * 255.0f + 0.5f);
    return (vcolMode & 3u) | ((tb & 0xFFu) << 2u) | ((nodeId & 0x3FFFFFu) << 10u);
}

void writeBufOrDummy(SceneVkDescriptorWriter& w, uint32_t binding, const SceneVkBuffer& buf,
                     const SceneVkBuffer& dummy) {
    const SceneVkBuffer& chosen = buf.isValid() ? buf : dummy;
    w.writeBuffer(binding, chosen.buffer, chosen.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
}

}  // namespace

void SceneRayWorld::prefetch(bool rayQuery) {
    if (!rayQuery) return;
    // Prefetch only the static-triangle attribute baker used by every 3D scene;
    // skinned/instanced/query/tensor pipelines compile lazily on first use.
    prefetchKernelStage("rt/rt_bake_vert.bk", kBkRtBakeVertSrc, "rt_bake_static_tri");
}

bool SceneRayWorld::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    available_ = gpu.device.context().hasRayQuery();
    if (!available_) return true;

    VkDevice dev = gpu.device.device();
    SceneVkDescriptorLayoutBuilder b;
    constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    b.addBinding(0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, kStages);
    b.addBinding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kStages);  // rt_geoms
    b.addBinding(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kStages);  // rt_tris
    b.addBinding(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, kStages);  // rt_atlas
    b.addBinding(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kStages);  // rt_cache
    for (uint32_t i = 5; i <= 11; ++i) {
        b.addBinding(i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kStages);  // voxel_*
    }
    rtSetLayout_ = b.build(dev);
    if (!rtSetLayout_) {
        LOG_WARN("SceneRayWorld: failed to create RT descriptor set layout; disabling RT");
        available_ = false;
        return true;
    }
    // Persistent buffers, atlas, and compute pipelines allocate lazily on first
    // buildFrame() with geometry so 2D/empty scenes pay zero RT startup cost.
    return true;
}

bool SceneRayWorld::ensureWorldResources(SceneGpu& gpu) {
    if (worldReady_) return true;
    if (!available_ || worldFailed_) return false;

    const VkBufferUsageFlags ssboUsage =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!gpu.allocator.createBuffer(kCacheBytes, ssboUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cacheBuf_) ||
        !gpu.allocator.createBuffer(64, ssboUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, dummySsbo_) ||
        !ensureTriBuffer(gpu, VK_NULL_HANDLE, kInitialTriCapacity)) {
        LOG_WARN("SceneRayWorld: failed to allocate RT persistent buffers; disabling RT");
        worldFailed_ = true;
        available_ = false;
        return false;
    }

    // Zero-initialize rt_cache and dummySsbo on the upload stream, then flush
    // immediately so the upload submission runs strictly before this frame's cmd.
    VkCommandBuffer ucmd = gpu.device.uploadCommands();
    vkCmdFillBuffer(ucmd, cacheBuf_.buffer, 0, kCacheBytes, 0);
    vkCmdFillBuffer(ucmd, dummySsbo_.buffer, 0, dummySsbo_.size, 0);
    render::cmdBufferBarrier(ucmd, cacheBuf_.buffer, 0, kCacheBytes, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

    if (!gpu.allocator.createImage(kAtlasSize, kAtlasSize, VK_FORMAT_R8G8B8A8_UNORM,
                                   VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, atlasImg_)) {
        LOG_WARN("SceneRayWorld: failed to allocate Material Proxy Atlas; disabling RT");
        worldFailed_ = true;
        available_ = false;
        return false;
    }

    gpu.device.flushUploads();
    worldReady_ = true;
    LOG_INFO("SceneRayWorld: hardware ray query world initialized (48 MB radiance cache, 2048x2048 proxy atlas)");
    return true;
}

void SceneRayWorld::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    destroyAsDeferred(gpu, tlas_, tlasStorage_);
    destroyAsDeferred(gpu, voxelBlas_.as, voxelBlas_.storage);
    for (auto& [_, b] : staticBlas_) destroyAsDeferred(gpu, b.as, b.storage);
    staticBlas_.clear();
    for (auto& [_, b] : dynamicBlas_) {
        destroyAsDeferred(gpu, b.as, b.storage);
        gpu.allocator.destroyBuffer(b.bakedVerts);
    }
    dynamicBlas_.clear();
    gpu.allocator.destroyBuffer(scratchBuf_);
    gpu.allocator.destroyBuffer(triBuf_);
    gpu.allocator.destroyBuffer(cacheBuf_);
    gpu.allocator.destroyBuffer(dummySsbo_);
    gpu.allocator.destroyImage(atlasImg_);
    cleanupQueryPipelines(gpu);
    cleanupHookAndInstancePipelines(gpu);
    cleanupBlasPipelines(gpu);
    if (rtSetLayout_) {
        vkDestroyDescriptorSetLayout(dev, rtSetLayout_, nullptr);
        rtSetLayout_ = VK_NULL_HANDLE;
    }
    nodeToAtlasSlot_.clear();
    atlasSlots_.fill({});
    triCapacity_ = 0;
    triCursor_ = 0;
    triFree_ = std::make_shared<TriFreeList>();   // (releases still deferred land in the old one)
    tlasInstanceCount_ = 0;
    available_ = false;
    worldReady_ = false;
    worldFailed_ = false;
    bakeTriFailed_ = false;
    bakeSkinFailed_ = false;
    emitInstFailed_ = false;
    hookLayoutFailed_ = false;
    queryPipeFailed_ = false;
    tensorQueryPipeFailed_ = false;
}

void SceneRayWorld::releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids) {
    for (uint32_t id : ids) {
        if (id == primaryVoxelNodeId_) {
            persistentRtReady_ = false;
            primaryVoxelNodeId_ = 0;
        }
        if (auto it = dynamicBlas_.find(id); it != dynamicBlas_.end()) {
            destroyAsDeferred(gpu, it->second.as, it->second.storage);
            gpu.allocator.destroyBuffer(it->second.bakedVerts);
            releaseTriRange(gpu, it->second.triOffset, it->second.triCount);
            dynamicBlas_.erase(it);
        }
        if (auto it = nodeToAtlasSlot_.find(id); it != nodeToAtlasSlot_.end()) {
            atlasSlots_[it->second].occupied = false;
            nodeToAtlasSlot_.erase(it);
        }
    }
}

void SceneRayWorld::buildFrame(SceneFrame& frame, VkCommandBuffer cmd, PassVoxelDag& voxelDag) {
    frame.rtSet = VK_NULL_HANDLE;
    tlasInstanceCount_ = 0;
    persistentRtReady_ = false;
    lastRtBindings_ = {};
    if (!available_ || worldFailed_) return;

    // Index visible scene nodes by id (sorted, searched) for the MeshNode /
    // SkinnedMeshNode / InstancedMeshNode of each draw.
    auto& meshNodes = frameMeshNodes_;
    auto& instNodes = frameInstNodes_;
    meshNodes.clear();
    instNodes.clear();
    const VoxelWorldNode* primaryVoxelWorld = nullptr;
    for (const SceneNode* n : frame.lists.nodes) {
        if (n->type() == SceneNode::Type::Mesh) {
            meshNodes.emplace_back(n->id(), static_cast<const MeshNode*>(n));
        } else if (n->type() == SceneNode::Type::InstancedMesh) {
            instNodes.emplace_back(n->id(), static_cast<const InstancedMeshNode*>(n));
        } else if (n->type() == SceneNode::Type::VoxelWorld && !primaryVoxelWorld) {
            const auto* vw = static_cast<const VoxelWorldNode*>(n);
            if (vw->hasRenderableRegions()) primaryVoxelWorld = vw;
        }
    }
    const auto byId = [](const auto& a, const auto& b) { return a.first < b.first; };
    std::sort(meshNodes.begin(), meshNodes.end(), byId);
    std::sort(instNodes.begin(), instNodes.end(), byId);
    const auto lookup = [](const auto& list, uint32_t id) -> decltype(list.front().second) {
        auto it = std::lower_bound(list.begin(), list.end(), id,
                                   [](const auto& e, uint32_t v) { return e.first < v; });
        return it != list.end() && it->first == id ? it->second : nullptr;
    };

    // Do not allocate RT persistent buffers until the scene actually has geometry.
    if (frame.lists.meshes.empty() && !primaryVoxelWorld) return;
    if (!ensureWorldResources(frame.gpu)) return;

    ++frameSerial_;
    {
        uint32_t freed = 0;
        for (const auto& [_, n] : triFree_->ranges) freed += n;
        frame.stats.rtTriArena = static_cast<int>(triCursor_);
        frame.stats.rtTriLive = static_cast<int>(triCursor_ - freed);
    }

    auto& instances = frameInstances_;
    auto& geoms = frameGeoms_;
    auto& gpuBatches = frameGpuBatches_;
    instances.clear();
    geoms.clear();
    gpuBatches.clear();
    uint32_t reservedGpuSlots = 0;
    instances.reserve(std::min<size_t>(frame.lists.meshes.size() + 64, kMaxTlasInstances));
    geoms.reserve(instances.capacity());

    const auto drawMask = [](const MeshDraw& d) {
        return (d.shadowOnly && !d.raytraceOnly) ? kMaskShadowCaster
                                                 : (kMaskVisible | (d.castsShadow ? kMaskShadowCaster : 0u));
    };

    auto makeBaseGeom = [&](const MeshDraw& draw, const MeshNode* node, const InstancedMeshNode* instNode,
                            uint32_t triOffset, const HookBakeFlags& hookFlags) -> RtGeomGpu {
        RtGeomGpu g{};
        g.baseColorRough[0] = draw.push.baseColor[0];
        g.baseColorRough[1] = draw.push.baseColor[1];
        g.baseColorRough[2] = draw.push.baseColor[2];
        g.baseColorRough[3] = std::clamp(draw.push.pbrParams[1], 0.04f, 1.0f);
        const float emInt = draw.push.emissive[3];
        g.emissiveMetal[0] = draw.push.emissive[0] * emInt;
        g.emissiveMetal[1] = draw.push.emissive[1] * emInt;
        g.emissiveMetal[2] = draw.push.emissive[2] * emInt;
        g.emissiveMetal[3] = std::clamp(draw.push.pbrParams[0], 0.0f, 1.0f);

        uint32_t flags = 0;
        const uint32_t drawFlags = static_cast<uint32_t>(draw.push.pbrParams[3]);
        if (draw.push.pbrParams[2] > 0.0f) flags |= kFlagCutout;
        if (draw.twoSided || (drawFlags & mesh_flags::kTwoSided)) flags |= kFlagTwoSided;
        if (drawFlags & mesh_flags::kUnlit) flags |= kFlagUnlit;
        if (vegetationShading(draw.kind)) flags |= kFlagLeaf;
        if (hookFlags.hookCutout) flags |= kFlagHookCutout;
        if (hookFlags.voxelCarve && primaryVoxelWorld != nullptr) flags |= kFlagVoxelCarve;
        if (node && !node->baseColorTexture().empty()) {
            if (ensureAtlasTile(frame.gpu, node->id(), node->baseColorTexture(), frameSerial_, g.atlasUv)) {
                flags |= kFlagHasAtlas;
            }
        } else if (instNode && !instNode->baseColorTexture().empty()) {
            if (ensureAtlasTile(frame.gpu, instNode->id(), instNode->baseColorTexture(), frameSerial_, g.atlasUv)) {
                flags |= kFlagHasAtlas;
            }
        }
        g.meta[0] = triOffset;
        g.meta[1] = flags | (kGeomTriangle << 16u);
        g.meta[2] = floatToBits(draw.push.pbrParams[2]);
        const uint32_t vcm = hookFlags.bakedFragColor ? 1u : ((drawFlags >> 10u) & 3u);
        float trans = 0.0f;
        if (draw.push.baseColor[3] < 0.92f) trans = 0.45f;
        if (node && isGlassLikeName(node->name())) trans = std::max(trans, 0.45f);
        if (instNode && isGlassLikeName(instNode->name())) trans = std::max(trans, 0.45f);
        if ((flags & kFlagLeaf) != 0u) trans = std::max(trans, 0.35f);
        g.meta[3] = packRtMeta3(vcm, trans, draw.nodeId);
        return g;
    };

    // 1. Gather meshes into BLAS + TLAS instances. There is room for so many only. What stands there
    // once (walls, whoever walks by) goes in first; of what is there many times over, the nearest;
    // and grass and leaves as if they were farther off than they are.
    size_t leftOut = 0;
    bool unmet = false;   // some instances were too far off and small for the picture's rays
    const bool all = frame.renderer.raysAsked();
    auto& picks = framePicks_;
    auto& sets = frameSets_;
    picks.clear();
    sets.clear();
    const auto gather = [&](const MeshDraw& draw, std::span<const InstancePick> chosen) {
        if (draw.unseenByRays || draw.lines || draw.translucent || draw.shells || streamless(draw.kind)) return;
        if (draw.vertices == VK_NULL_HANDLE || draw.indices == VK_NULL_HANDLE) return;

        const MeshNode* node = lookup(meshNodes, draw.nodeId);
        const InstancedMeshNode* instNode = lookup(instNodes, draw.nodeId);
        if (chosen.empty() && instances.size() + reservedGpuSlots >= kMaxTlasInstances) {
            leftOut += instNode ? instNode->instanceCount() : 1;
            return;
        }

        // One of the many there from the CPU's rows: its instances wait until all are known.
        const bool rows = (draw.kind == MeshKind::Instanced || draw.kind == MeshKind::InstancedVegetation) && instNode &&
                          !instNode->instanceRowsBuffer() && !instNode->instanceData().empty();
        if (rows && chosen.empty()) {
            // (What its shader moves is not where its rows say, and is left out below: it takes no room.)
            if (!draw.shadowOnly && draw.custom && draw.custom->hasVertexPos) return;
            const uint32_t mask = drawMask(draw);
            const float worth = draw.kind == MeshKind::InstancedVegetation ? 16.0f : 1.0f;   // (of a distance squared)
            const float* data = instNode->instanceData().data();
            const size_t nInst = instNode->instanceCount();
            const size_t step = nInst > 2048 ? (nInst + 2047) / 2048 : 1;
            const auto set = static_cast<uint32_t>(sets.size());
            // How large one of them is, as its rows say (half its box across, squared).
            const bromath::AABB3& box = instNode->effectiveLocalBounds();
            const float half = bromath::vlen(box.max - box.min) * 0.5f;
            const float* dm = draw.push.model;
            const float nodeSize2 = std::max({dm[0] * dm[0] + dm[1] * dm[1] + dm[2] * dm[2],
                                              dm[4] * dm[4] + dm[5] * dm[5] + dm[6] * dm[6],
                                              dm[8] * dm[8] + dm[9] * dm[9] + dm[10] * dm[10]});
            const float half2 = half * half * nodeSize2;
            sets.push_back(&draw);
            for (size_t i = 0; i < nInst; i += step) {
                // (Where it stands: composeNodeAndInstance's last column alone.)
                const float* m = draw.push.model;
                const float* o = data + i * 16;
                const float x = m[0] * o[3] + m[4] * o[7] + m[8] * o[11] + m[12];
                const float y = m[1] * o[3] + m[5] * o[7] + m[9] * o[11] + m[13];
                const float z = m[2] * o[3] + m[6] * o[7] + m[10] * o[11] + m[14];
                const float far2 = x * x + y * y + z * z;
                // Rays see an instance in the level the eye does; in its others it is there only
                // to throw a shadow, if that level does. (A finer level stands inside a coarser.)
                const bool seen = far2 >= draw.rayMinDistance * draw.rayMinDistance &&
                                  (draw.rayMaxDistance <= 0.0f || far2 < draw.rayMaxDistance * draw.rayMaxDistance);
                const uint32_t instMask = seen ? mask : (mask & kMaskShadowCaster);
                if (instMask == 0u) continue;
                if (!all && far2 > kSmallNear * kSmallNear) {
                    const float size2 = half2 * std::max({o[0] * o[0] + o[4] * o[4] + o[8] * o[8],
                                                          o[1] * o[1] + o[5] * o[5] + o[9] * o[9],
                                                          o[2] * o[2] + o[6] * o[6] + o[10] * o[10]});
                    if (size2 < kSmallShare * kSmallShare * far2) {
                        unmet = true;
                        continue;
                    }
                }
                picks.push_back({far2 * worth, set, static_cast<uint32_t>(i), instMask});
            }
            return;
        }

        VkDeviceAddress blasAddr = 0;
        uint32_t triOffset = 0;
        HookBakeFlags hookFlags{};
        if (draw.kind == MeshKind::Skinned && node) {
            const auto* skinned = static_cast<const SkinnedMeshNode*>(node);
            if (skinned->skinReady() && !skinned->skinPalette().empty()) {
                DynamicBlas* db = prepareSkinnedBlas(frame.gpu, cmd, draw, skinned->skinPalette().data(),
                                                    skinned->skinPalette().size(), frameSerial_, hookFlags);
                if (db) {
                    blasAddr = db->deviceAddress;
                    triOffset = db->triOffset;
                }
            }
        } else if (draw.dynamicVertices) {
            DynamicBlas* db = updateDynamicVertexBlas(frame.gpu, cmd, draw, frameSerial_);
            if (db) {
                blasAddr = db->deviceAddress;
                triOffset = db->triOffset;
            }
        } else if (node && !draw.shadowOnly && draw.custom && draw.customSet &&
                   (draw.custom->hasVertexPos ||
                    (draw.custom->isModule() &&
                     (node->baseColorTexture().empty() || draw.custom->mentions("discard_fragment"))))) {
            DynamicBlas* db = updateCustomHookBlas(frame, cmd, draw, *node, frameSerial_, hookFlags);
            if (db) {
                blasAddr = db->deviceAddress;
                triOffset = db->triOffset;
            } else if (draw.custom->hasVertexPos) {
                // Displaced vertex hook could not be baked — skip raw un-displaced proxy mesh.
                return;
            }
        }
        if (draw.custom && draw.custom->isModule() &&
            (draw.custom->mentions("is_carved_at") || draw.custom->mentions("is_carved_static_at"))) {
            hookFlags.voxelCarve = true;
        }
        if (!blasAddr) {
            if (!draw.shadowOnly && draw.custom && draw.custom->hasVertexPos) return;
            StaticBlas* sb = ensureStaticBlas(frame.gpu, cmd, draw, frameSerial_);
            if (!sb) return;
            blasAddr = sb->deviceAddress;
            triOffset = sb->triOffset;
        }

        const uint32_t mask = drawMask(draw);
        const bool isCutout = draw.push.pbrParams[2] > 0.0f || hookFlags.hookCutout ||
                              (hookFlags.voxelCarve && primaryVoxelWorld != nullptr);
        const VkGeometryInstanceFlagsKHR instFlags =
            (draw.twoSided ? VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR : 0u) |
            (isCutout ? VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR
                      : VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR);

        const RtGeomGpu baseGeom = makeBaseGeom(draw, node, instNode, triOffset, hookFlags);

        if ((draw.kind == MeshKind::Instanced || draw.kind == MeshKind::InstancedVegetation) && instNode) {
            if (const auto& gpuRows = instNode->instanceRowsBuffer()) {
                const uint32_t maxInst = static_cast<uint32_t>(instNode->instanceCount());
                const uint32_t avail = kMaxTlasInstances - static_cast<uint32_t>(instances.size() + reservedGpuSlots);
                if (maxInst > 0 && avail > 0 && gpuRows->buffer()) {
                    const uint32_t slotCap = std::min<uint32_t>(avail, std::min<uint32_t>(maxInst, 2048u));
                    const uint32_t step = maxInst > slotCap ? (maxInst + slotCap - 1u) / slotCap : 1u;
                    const uint32_t slotCount = (maxInst + step - 1u) / step;
                    GpuInstanceBatch batch{};
                    batch.rowsBuffer = gpuRows->buffer();
                    batch.rowsSize = gpuRows->size();
                    if (draw.countBuffer && draw.countBuffer->buffer()) {
                        batch.countBuffer = draw.countBuffer->buffer();
                        batch.countSize = draw.countBuffer->size();
                        batch.countWord = draw.countWord;
                        batch.hasCountBuf = true;
                    }
                    std::memcpy(batch.model, draw.push.model, sizeof(batch.model));
                    batch.baseGeom = baseGeom;
                    batch.slotCount = slotCount;
                    batch.maxInstances = maxInst;
                    batch.step = step;
                    batch.dstBase = reservedGpuSlots;  // shifted by cpuCount after gather
                    batch.blasAddr = blasAddr;
                    batch.mask = mask;
                    batch.instFlags = instFlags;
                    batch.minDistance = draw.rayMinDistance;
                    batch.maxDistance = draw.rayMaxDistance;
                    gpuBatches.push_back(batch);
                    reservedGpuSlots += slotCount;
                }
                return;
            }
            if (rows) {
                const float* data = instNode->instanceData().data();
                const size_t firstGeom = geoms.size(), firstInst = instances.size();
                geoms.resize(firstGeom + chosen.size());
                instances.resize(firstInst + chosen.size());
                constexpr size_t kAtOnce = 1024;
                const auto put = [&](size_t k) {
                    const InstancePick& pick = chosen[k];
                    const float* rec = data + static_cast<size_t>(pick.row) * 16;
                    RtGeomGpu ig = baseGeom;
                    ig.baseColorRough[0] *= rec[12];
                    ig.baseColorRough[1] *= rec[13];
                    ig.baseColorRough[2] *= rec[14];
                    const uint32_t gi = static_cast<uint32_t>(firstGeom + k);
                    geoms[gi] = ig;

                    VkAccelerationStructureInstanceKHR inst{};
                    inst.transform = composeNodeAndInstance(draw.push.model, rec);
                    inst.instanceCustomIndex = gi & 0x00FFFFFFu;
                    inst.mask = pick.mask;
                    inst.instanceShaderBindingTableRecordOffset = 0;
                    inst.flags = instFlags;
                    inst.accelerationStructureReference = blasAddr;
                    instances[firstInst + k] = inst;
                };
                if (chosen.size() < 2 * kAtOnce) {
                    for (size_t k = 0; k < chosen.size(); ++k) put(k);
                } else {
                    util::parallelFor((chosen.size() + kAtOnce - 1) / kAtOnce, 1, [&](size_t part) {
                        for (size_t k = part * kAtOnce, to = std::min(chosen.size(), k + kAtOnce); k < to; ++k) put(k);
                    });
                }
                return;
            }
        }

        const uint32_t gi = static_cast<uint32_t>(geoms.size());
        geoms.push_back(baseGeom);

        VkAccelerationStructureInstanceKHR inst{};
        inst.transform = mat4ToVkTransform(draw.push.model);
        inst.instanceCustomIndex = gi & 0x00FFFFFFu;
        inst.mask = mask;
        inst.instanceShaderBindingTableRecordOffset = 0;
        inst.flags = instFlags;
        inst.accelerationStructureReference = blasAddr;
        instances.push_back(inst);
    };
    const auto many = [](const MeshDraw& d) { return d.kind == MeshKind::Instanced || d.kind == MeshKind::InstancedVegetation; };
    for (const MeshDraw& draw : frame.lists.meshes)
        if (!many(draw)) gather(draw, {});
    for (const MeshDraw& draw : frame.lists.meshes)
        if (many(draw)) gather(draw, {});
    if (unmet) frame.renderer.noteRayWorldShort(true);
    const size_t room = kMaxTlasInstances - std::min<size_t>(kMaxTlasInstances, instances.size() + reservedGpuSlots);
    if (picks.size() > room) {
        // The nearest are kept in the order they were gathered in (by set, then row), which is the
        // order they go in below: how far the last of them is is found beside them.
        leftOut += picks.size() - room;
        auto& fars = framePickFars_;
        fars.clear();
        for (const InstancePick& p : picks) fars.push_back(p.far);
        float last = -1.0f;
        if (room > 0) {
            std::nth_element(fars.begin(), fars.begin() + static_cast<std::ptrdiff_t>(room - 1), fars.end());
            last = fars[room - 1];
        }
        size_t nearer = 0;
        for (const InstancePick& p : picks) nearer += p.far < last ? 1 : 0;
        size_t asFar = room - std::min(room, nearer);   // of those just as far as the last, as many as fit
        size_t kept = 0;
        for (const InstancePick& p : picks) {
            if (p.far > last || room == 0) continue;
            if (p.far == last) {
                if (asFar == 0) continue;
                --asFar;
            }
            picks[kept++] = p;
        }
        picks.resize(kept);
    }
    for (size_t from = 0; from < picks.size();) {
        size_t to = from;
        while (to < picks.size() && picks[to].set == picks[from].set) ++to;
        gather(*sets[picks[from].set], std::span<const InstancePick>(picks).subspan(from, to - from));
        from = to;
    }
    frame.stats.rtInstances = static_cast<int>(instances.size() + reservedGpuSlots);
    frame.stats.rtLeftOut = static_cast<int>(leftOut);

    // 2. Gather VoxelWorldNode regions into procedural AABB BLAS + TLAS instances.
    VkDescriptorBufferInfo voxelRegsInfo{dummySsbo_.buffer, 0, dummySsbo_.size};
    const PassVoxelDag::GpuPool* voxelPool = nullptr;
    const double eyeWorld[3] = {
        frame.view.origin[0] + static_cast<double>(frame.view.eye.x),
        frame.view.origin[1] + static_cast<double>(frame.view.eye.y),
        frame.view.origin[2] + static_cast<double>(frame.view.eye.z),
    };
    if (primaryVoxelWorld && instances.size() + reservedGpuSlots < kMaxTlasInstances) {
        const double (&eye)[3] = eyeWorld;
        std::vector<GpuVoxelRegion> gpuRegs;
        std::vector<VkAabbPositionsKHR> aabbs;
        gpuRegs.reserve(primaryVoxelWorld->regions().size());
        aabbs.reserve(primaryVoxelWorld->regions().size());
        for (const VoxelRegion& reg : primaryVoxelWorld->regions()) {
            if ((reg.flags & kVoxelRegionEnabled) == 0u || reg.rootNode == bromesh::kDagNullNode) continue;
            double origin[3];
            reg.originWorld(origin);
            const double ext = static_cast<double>(reg.extent());
            const float* axes[3] = {reg.right, reg.up, reg.forward};
            float bmin[3] = {1e30f, 1e30f, 1e30f};
            float bmax[3] = {-1e30f, -1e30f, -1e30f};
            for (int c = 0; c < 8; ++c) {
                for (int j = 0; j < 3; ++j) {
                    double w = origin[j] - eye[j];
                    for (int k = 0; k < 3; ++k) {
                        const float u = ((c >> k) & 1) ? reg.contentMax[k] : reg.contentMin[k];
                        w += static_cast<double>(u) * ext * static_cast<double>(axes[k][j]);
                    }
                    bmin[j] = std::min(bmin[j], static_cast<float>(w));
                    bmax[j] = std::max(bmax[j], static_cast<float>(w));
                }
            }
            gpuRegs.push_back(reg.packGpu(eye));
            aabbs.push_back({bmin[0], bmin[1], bmin[2], bmax[0], bmax[1], bmax[2]});
        }
        if (!aabbs.empty() && buildVoxelAabbBlas(frame.gpu, cmd, aabbs)) {
            const VkDeviceSize regBytes = static_cast<VkDeviceSize>(gpuRegs.size() * sizeof(GpuVoxelRegion));
            if (ensurePersistentVoxelRegs(frame.gpu, regBytes)) {
                render::UploadSlice rSlice = frame.gpu.device.frameUpload(regBytes, 16);
                if (rSlice) {
                    std::memcpy(rSlice.mapped, gpuRegs.data(), static_cast<size_t>(regBytes));
                    VkBufferCopy rc{rSlice.offset, 0, regBytes};
                    vkCmdCopyBuffer(cmd, rSlice.buffer, voxelRegsBuf_.buffer, 1, &rc);
                    render::cmdBufferBarrier(cmd, voxelRegsBuf_.buffer, 0, regBytes,
                                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                             VK_ACCESS_SHADER_READ_BIT);
                    voxelRegsInfo = {voxelRegsBuf_.buffer, 0, regBytes};
                }
            }
            voxelPool = &voxelDag.syncNodePool(frame.gpu, primaryVoxelWorld->id(), *primaryVoxelWorld);
            // Each region gets a TLAS instance pointing to voxelBlas_ (or 1 instance per AABB).
            // Since voxelBlas_ holds N AABBs in one geometry, a single identity TLAS instance
            // yields candidate_primitive_index == regionIdx! Wait: rt_common reads g.meta.x as ri,
            // so when there are multiple regions we emit 1 BLAS AABB or set region index per instance.
            // To keep exact per-region ri without N BLASes, let's emit 1 instance for region 0..N
            // if 1 region, or if N regions use candidate_primitive_index inside rt_common:
            // Actually g.meta.x = 0 + candidate_primitive_index in rt_common works for ANY N!
            const uint32_t gi = static_cast<uint32_t>(geoms.size());
            RtGeomGpu vg{};
            vg.meta[0] = 0u;
            vg.meta[1] = (kGeomVoxelAabb << 16u);
            vg.meta[3] = packRtMeta3(0u, 0.0f, primaryVoxelWorld->id());
            geoms.push_back(vg);

            VkAccelerationStructureInstanceKHR inst{};
            inst.transform.matrix[0][0] = 1.0f;
            inst.transform.matrix[1][1] = 1.0f;
            inst.transform.matrix[2][2] = 1.0f;
            inst.instanceCustomIndex = gi & 0x00FFFFFFu;
            inst.mask = kMaskAll;
            inst.flags = VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
            inst.accelerationStructureReference = voxelBlas_.deviceAddress;
            instances.push_back(inst);
        }
    }

    // The skinned meshes' BLASes, all in one build; then the triangles'
    // attributes, now every BLAS this frame builds is recorded.
    flushSkinnedBlas(frame, cmd);
    flushTriBakes(frame.gpu, cmd);

    const uint32_t cpuCount = static_cast<uint32_t>(instances.size());
    const uint32_t instCount = cpuCount + reservedGpuSlots;
    if (instCount == 0) {
        destroyAsDeferred(frame.gpu, tlas_, tlasStorage_);
        return;
    }

    // 3. Prepare persistent TLAS instance buffer + RtGeom SSBO.
    VkDeviceAddress tlasInstAddr = 0;
    VkDescriptorBufferInfo geomInfo{};
    if (!ensureGpuTlasBuffers(frame.gpu, instCount)) return;
    // Persistent rtGeomBuf_ and tlasInstBuf_ are reused across frames: serialize
    // against prior frame's transfer/compute writes and shader/AS reads before overwriting.
    {
        VkMemoryBarrier preWrite{};
        preWrite.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        preWrite.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                                 VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        preWrite.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                 VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &preWrite, 0, nullptr, 0, nullptr);
    }
    if (gpuBatches.empty()) {
        const VkDeviceSize instBytes =
            static_cast<VkDeviceSize>(cpuCount * sizeof(VkAccelerationStructureInstanceKHR));
        render::UploadSlice instSlice = frame.gpu.device.frameUpload(instBytes, 16);
        const VkDeviceSize geomBytes = static_cast<VkDeviceSize>(geoms.size() * sizeof(RtGeomGpu));
        render::UploadSlice geomSlice = frame.gpu.device.frameUpload(geomBytes, 16);
        if (!instSlice || !geomSlice) return;
        std::memcpy(instSlice.mapped, instances.data(), static_cast<size_t>(instBytes));
        std::memcpy(geomSlice.mapped, geoms.data(), static_cast<size_t>(geomBytes));
        tlasInstAddr = bufferAddress(instSlice.buffer) + instSlice.offset;
        VkBufferCopy gc{geomSlice.offset, 0, geomBytes};
        vkCmdCopyBuffer(cmd, geomSlice.buffer, rtGeomBuf_.buffer, 1, &gc);
        render::cmdBufferBarrier(cmd, rtGeomBuf_.buffer, 0, geomBytes,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                 VK_ACCESS_SHADER_READ_BIT);
        geomInfo = {rtGeomBuf_.buffer, 0, geomBytes};
    } else {
        if (!ensureGpuTlasBuffers(frame.gpu, instCount)) return;
        if (cpuCount > 0) {
            const VkDeviceSize cpuInstBytes =
                static_cast<VkDeviceSize>(cpuCount * sizeof(VkAccelerationStructureInstanceKHR));
            render::UploadSlice iSlice = frame.gpu.device.frameUpload(cpuInstBytes, 16);
            const VkDeviceSize cpuGeomBytes = static_cast<VkDeviceSize>(cpuCount * sizeof(RtGeomGpu));
            render::UploadSlice gSlice = frame.gpu.device.frameUpload(cpuGeomBytes, 16);
            if (!iSlice || !gSlice) return;
            std::memcpy(iSlice.mapped, instances.data(), static_cast<size_t>(cpuInstBytes));
            std::memcpy(gSlice.mapped, geoms.data(), static_cast<size_t>(cpuGeomBytes));
            VkBufferCopy ic{iSlice.offset, 0, cpuInstBytes};
            vkCmdCopyBuffer(cmd, iSlice.buffer, tlasInstBuf_.buffer, 1, &ic);
            VkBufferCopy gc{gSlice.offset, 0, cpuGeomBytes};
            vkCmdCopyBuffer(cmd, gSlice.buffer, rtGeomBuf_.buffer, 1, &gc);
        }
        for (GpuInstanceBatch& batch : gpuBatches) {
            batch.dstBase += cpuCount;
            dispatchEmitGpuInstances(frame.gpu, cmd, batch);
        }
        VkMemoryBarrier mb{};
        mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        tlasInstAddr = bufferAddress(tlasInstBuf_.buffer);
        geomInfo = {rtGeomBuf_.buffer, 0, static_cast<VkDeviceSize>(instCount) * sizeof(RtGeomGpu)};
    }

    // 4. Build camera-relative TLAS (retiring the previous TLAS via defer()).
    const auto& rt = frame.gpu.device.context().rt();
    VkDevice dev = frame.gpu.device.device();

    VkAccelerationStructureGeometryInstancesDataKHR instData{};
    instData.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    instData.arrayOfPointers = VK_FALSE;
    instData.data.deviceAddress = tlasInstAddr;

    VkAccelerationStructureGeometryKHR tlasGeom{};
    tlasGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    tlasGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tlasGeom.geometry.instances = instData;

    VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
    buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    buildInfo.geometryCount = 1;
    buildInfo.pGeometries = &tlasGeom;

    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    rt.getAccelerationStructureBuildSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                          &buildInfo, &instCount, &sizes);
    if (!ensureScratch(frame.gpu, sizes.buildScratchSize)) return;

    destroyAsDeferred(frame.gpu, tlas_, tlasStorage_);
    const VkBufferUsageFlags asUsage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (!frame.gpu.allocator.createBuffer(sizes.accelerationStructureSize, asUsage,
                                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, tlasStorage_)) {
        return;
    }

    VkAccelerationStructureCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    ci.buffer = tlasStorage_.buffer;
    ci.size = sizes.accelerationStructureSize;
    ci.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    if (rt.createAccelerationStructure(dev, &ci, nullptr, &tlas_) != VK_SUCCESS) {
        frame.gpu.allocator.destroyBuffer(tlasStorage_);
        return;
    }

    const VkDeviceSize align =
        std::max<VkDeviceSize>(256, rt.props.minAccelerationStructureScratchOffsetAlignment);
    buildInfo.dstAccelerationStructure = tlas_;
    buildInfo.scratchData.deviceAddress = alignUp(bufferAddress(scratchBuf_.buffer), align);

    // Persistent scratchBuf_ is shared across BLAS/TLAS builds and consecutive frames.
    {
        VkMemoryBarrier scratchBar{};
        scratchBar.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        scratchBar.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        scratchBar.dstAccessMask =
            VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &scratchBar, 0, nullptr,
                             0, nullptr);
    }

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = instCount;
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;
    rt.cmdBuildAccelerationStructures(cmd, 1, &buildInfo, &pRange);

    // Barrier: TLAS build + baked RtTri writes -> compute & fragment ray queries.
    VkMemoryBarrier mem{};
    mem.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mem.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_SHADER_WRITE_BIT;
    mem.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1,
                         &mem, 0, nullptr, 0, nullptr);

    tlasInstanceCount_ = instCount;

    // 5. Bind shared Set 3 descriptor set.
    VkDescriptorSet set = frame.gpu.device.frameSet(rtSetLayout_);
    if (!set) return;

    SceneVkDescriptorWriter w;
    w.writeAccelerationStructure(0, tlas_);
    w.writeBuffer(1, geomInfo.buffer, geomInfo.range, geomInfo.offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(2, triBuf_.buffer, triBuf_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeImage(3, atlasImg_.view, frame.gpu.defaults.sampler);
    w.writeBuffer(4, cacheBuf_.buffer, cacheBuf_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(5, voxelRegsInfo.buffer, voxelRegsInfo.range, voxelRegsInfo.offset,
                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    if (voxelPool) {
        writeBufOrDummy(w, 6, voxelPool->nodes, dummySsbo_);
        writeBufOrDummy(w, 7, voxelPool->children, dummySsbo_);
        writeBufOrDummy(w, 8, voxelPool->bricks, dummySsbo_);
        writeBufOrDummy(w, 9, voxelPool->attrs, dummySsbo_);
        writeBufOrDummy(w, 10, voxelPool->animClips, dummySsbo_);
        writeBufOrDummy(w, 11, voxelPool->animFrames, dummySsbo_);
    } else {
        for (uint32_t b = 6; b <= 11; ++b) {
            w.writeBuffer(b, dummySsbo_.buffer, dummySsbo_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        }
    }
    w.updateSet(dev, set);
    frame.rtSet = set;

    // Update persistent RT set for between-frame `scene.raycastBatch` queries and
    // run any queued zero-stall async acoustic ray batch inside this frame's command buffer.
    updatePersistentRtSet(frame.gpu, geomInfo.buffer, geomInfo.range,
                          voxelRegsInfo.buffer, voxelRegsInfo.range,
                          voxelPool, eyeWorld, primaryVoxelWorld ? primaryVoxelWorld->id() : 0u);
    recordAsyncRays(frame, cmd, set, eyeWorld);

    dropFreedBlas(frame.gpu, frame.gpu.resources.takeFreedVertices(), frameSerial_);
    if ((frameSerial_ & 63u) == 0u) pruneUnusedBlas(frame.gpu, frameSerial_);
}

bool PassRtBuild::active(const SceneFrame& frame) const {
    return frame.rtActive;
}

void PassRtBuild::declare(const SceneFrame&, PassIO&) const {}

void PassRtBuild::record(SceneFrame& frame) {
    recordApart(frame, frame.cmd);
}

bool PassRtBuild::apart(const SceneFrame& frame) const {
    // (A voxel world's nodes go to the GPU here, which its own passes do too.)
    return std::none_of(frame.lists.nodes.begin(), frame.lists.nodes.end(),
                        [](const SceneNode* n) { return n->type() == SceneNode::Type::VoxelWorld; });
}

void PassRtBuild::recordApart(SceneFrame& frame, VkCommandBuffer cmd) {
    frame.gpu.rt.buildFrame(frame, cmd, voxelDag_);
}

void PassRtBuild::releaseNodes(SceneGpu& gpu, std::span<const uint32_t> ids) {
    gpu.rt.releaseNodes(gpu, ids);
}

}  // namespace bro::scene::vk
