// Zero-copy GPU InstancedMeshNode TLAS emission (`rt_emit_gpu_instances`) and
// compute-stage `.bk` custom mesh hook BLAS baking (`rt_bake_hook_main`) for SceneRayWorld.
#include "scene/vulkan/rt/scene_ray_world.h"

#include "render/vulkan_context.h"
#include "scene/custom_shader.h"
#include "scene/nodes/mesh_node.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "util/log.h"

#include "rt_bake_vert.bk.src.h"

#include <algorithm>
#include <cstring>

namespace bro::scene::vk {

namespace {

struct alignas(16) EmitInstParamsGpu {
    float model[16];
    RtGeomGpu baseGeom;
    uint32_t counts[4];  // slot_count, max_instances, step, dst_base
    uint32_t asInfo[4];  // blas_lo, blas_hi, mask_shifted, flags_shifted
    uint32_t ctrl[4];    // has_count_buf, count_word, and as floats the distances rays see it from and to
};
static_assert(sizeof(EmitInstParamsGpu) == 176);

VkDeviceAddress alignAddr(VkDeviceAddress addr, VkDeviceSize align) {
    if (align <= 1) return addr;
    return (addr + align - 1) & ~(align - 1);
}

void barrierComputeToComputeAndAs(VkCommandBuffer cmd) {
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b, 0, nullptr, 0, nullptr);
}

void barrierAsScratch(VkCommandBuffer cmd) {
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    b.dstAccessMask =
        VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &b, 0, nullptr, 0,
                         nullptr);
}

// The hook's own key (a hash of its module, the modules it imports, its knobs
// and reload, as its raster pipelines are keyed) and its file: built for
// every hooked node every frame, so not from the sources themselves.
std::string hookBakeKey(const CustomShaderState& cs) {
    return cs.key + "\x1f" + cs.moduleFile;
}

}  // namespace

bool SceneRayWorld::ensureEmitInstPipeline(SceneGpu& gpu) {
    if (emitInstPipe_) return true;
    if (emitInstFailed_) return false;
    VkDevice dev = gpu.device.device();

    SceneVkDescriptorLayoutBuilder b;
    b.addBinding(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    emitInstLayout_ = b.build(dev);
    if (!emitInstLayout_) { emitInstFailed_ = true; return false; }

    VkPipelineLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = 1;
    li.pSetLayouts = &emitInstLayout_;
    if (vkCreatePipelineLayout(dev, &li, nullptr, &emitInstPipeLayout_) != VK_SUCCESS) {
        emitInstFailed_ = true;
        return false;
    }

    VkShaderModule mod =
        createKernelStageModule(dev, "rt/rt_bake_vert.bk", kBkRtBakeVertSrc, "rt_emit_gpu_instances");
    if (!mod) { emitInstFailed_ = true; return false; }
    emitInstPipe_ = createComputePipeline(dev, mod, emitInstPipeLayout_, "rt_emit_gpu_instances",
                                          "rt_emit_gpu_instances");
    SceneVkShaderModule::destroy(dev, mod);
    if (!emitInstPipe_) { emitInstFailed_ = true; return false; }
    return true;
}

bool SceneRayWorld::ensureHookBakeLayout(SceneGpu& gpu) {
    if (bakeHookPipeLayout_) return true;
    if (hookLayoutFailed_) return false;
    VkDevice dev = gpu.device.device();

    const uint32_t maxSets = gpu.device.context().deviceProperties().limits.maxBoundDescriptorSets;
    if (maxSets < 5) {
        hookLayoutFailed_ = true;
        return false;
    }
    SceneVkDescriptorLayoutBuilder b;
    b.addBinding(6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    bakeHookSet3Layout_ = b.build(dev);
    if (!bakeHookSet3Layout_) { hookLayoutFailed_ = true; return false; }

    const VkDescriptorSetLayout sets[5] = {
        gpu.defaults.cameraLayout,
        gpu.defaults.lightingLayout,
        gpu.defaults.materialLayout,
        bakeHookSet3Layout_,
        gpu.defaults.customLayout,
    };
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(MeshPushConstants)};
    VkPipelineLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = 5;
    li.pSetLayouts = sets;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev, &li, nullptr, &bakeHookPipeLayout_) != VK_SUCCESS) {
        hookLayoutFailed_ = true;
        return false;
    }
    return true;
}

void SceneRayWorld::cleanupHookAndInstancePipelines(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    for (auto& [_, hp] : hookBakePipes_) {
        hp.pipeline.destroy(dev);
        SceneVkShaderModule::destroy(dev, hp.module);
    }
    hookBakePipes_.clear();
    if (bakeHookPipeLayout_) {
        vkDestroyPipelineLayout(dev, bakeHookPipeLayout_, nullptr);
        bakeHookPipeLayout_ = VK_NULL_HANDLE;
    }
    if (bakeHookSet3Layout_) {
        vkDestroyDescriptorSetLayout(dev, bakeHookSet3Layout_, nullptr);
        bakeHookSet3Layout_ = VK_NULL_HANDLE;
    }
    if (emitInstPipe_) {
        vkDestroyPipeline(dev, emitInstPipe_, nullptr);
        emitInstPipe_ = VK_NULL_HANDLE;
    }
    if (emitInstPipeLayout_) {
        vkDestroyPipelineLayout(dev, emitInstPipeLayout_, nullptr);
        emitInstPipeLayout_ = VK_NULL_HANDLE;
    }
    if (emitInstLayout_) {
        vkDestroyDescriptorSetLayout(dev, emitInstLayout_, nullptr);
        emitInstLayout_ = VK_NULL_HANDLE;
    }
    gpu.allocator.destroyBuffer(tlasInstBuf_);
    tlasInstCapacity_ = 0;
    gpu.allocator.destroyBuffer(rtGeomBuf_);
    rtGeomCapacity_ = 0;
}

bool SceneRayWorld::ensureGpuTlasBuffers(SceneGpu& gpu, uint32_t totalInstances) {
    if (totalInstances == 0 || totalInstances > kMaxTlasInstances) return false;
    if (totalInstances > tlasInstCapacity_ || !tlasInstBuf_.isValid()) {
        const uint32_t cap = std::min<uint32_t>(kMaxTlasInstances, std::max<uint32_t>(256u, totalInstances * 2u));
        gpu.allocator.destroyBuffer(tlasInstBuf_);
        const VkBufferUsageFlags instUsage =
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        if (!gpu.allocator.createBuffer(static_cast<VkDeviceSize>(cap) * sizeof(VkAccelerationStructureInstanceKHR),
                                        instUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, tlasInstBuf_)) {
            tlasInstCapacity_ = 0;
            return false;
        }
        tlasInstCapacity_ = cap;
    }
    if (totalInstances > rtGeomCapacity_ || !rtGeomBuf_.isValid()) {
        const uint32_t cap = std::min<uint32_t>(kMaxTlasInstances, std::max<uint32_t>(256u, totalInstances * 2u));
        gpu.allocator.destroyBuffer(rtGeomBuf_);
        const VkBufferUsageFlags geomUsage =
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (!gpu.allocator.createBuffer(static_cast<VkDeviceSize>(cap) * sizeof(RtGeomGpu),
                                        geomUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, rtGeomBuf_)) {
            rtGeomCapacity_ = 0;
            return false;
        }
        rtGeomCapacity_ = cap;
    }
    return true;
}

void SceneRayWorld::dispatchEmitGpuInstances(SceneGpu& gpu, VkCommandBuffer cmd,
                                             const GpuInstanceBatch& batch) {
    if (batch.slotCount == 0 || !batch.rowsBuffer || !ensureEmitInstPipeline(gpu)) return;

    EmitInstParamsGpu params{};
    std::memcpy(params.model, batch.model, sizeof(params.model));
    params.baseGeom = batch.baseGeom;
    params.counts[0] = batch.slotCount;
    params.counts[1] = batch.maxInstances;
    params.counts[2] = batch.step;
    params.counts[3] = batch.dstBase;
    params.asInfo[0] = static_cast<uint32_t>(batch.blasAddr & 0xFFFFFFFFull);
    params.asInfo[1] = static_cast<uint32_t>(batch.blasAddr >> 32ull);
    params.asInfo[2] = (batch.mask & 0xFFu) << 24u;
    params.asInfo[3] = (batch.instFlags & 0xFFu) << 24u;
    params.ctrl[0] = batch.hasCountBuf ? 1u : 0u;
    params.ctrl[1] = batch.countWord;
    std::memcpy(&params.ctrl[2], &batch.minDistance, sizeof(float));
    std::memcpy(&params.ctrl[3], &batch.maxDistance, sizeof(float));

    const VkDescriptorBufferInfo ubo = gpu.device.frameUniform(&params, sizeof(params));
    if (!ubo.buffer) return;

    VkDescriptorSet set = gpu.device.frameSet(emitInstLayout_);
    if (!set) return;

    SceneVkDescriptorWriter w;
    w.writeBuffer(0, batch.rowsBuffer, batch.rowsSize, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(1, batch.hasCountBuf ? batch.countBuffer : dummySsbo_.buffer,
                  batch.hasCountBuf ? batch.countSize : dummySsbo_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(2, tlasInstBuf_.buffer, tlasInstBuf_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(3, rtGeomBuf_.buffer, rtGeomBuf_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(4, ubo.buffer, ubo.range, ubo.offset, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    w.updateSet(gpu.device.device(), set);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, emitInstPipe_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, emitInstPipeLayout_, 0, 1, &set, 0, nullptr);
    vkCmdDispatch(cmd, (batch.slotCount + 63u) / 64u, 1, 1);
}

SceneRayWorld::HookBakePipeline* SceneRayWorld::hookBakePipeline(SceneGpu& gpu, const MeshDraw& draw) {
    if (!draw.custom || !draw.customSet || !ensureHookBakeLayout(gpu)) return nullptr;
    const CustomShaderState& cs = *draw.custom;
    auto& hp = hookBakePipes_[hookBakeKey(cs)];
    if (hp.failed) return nullptr;
    if (!hp.pipeline.started()) {
        KernelRtBakeHook baked;
        std::string err;
        if (!compileKernelRtBakeHook(cs.module, cs.moduleFile, cs.modules, cs.knobs, baked, err)) {
            LOG_INFO("SceneRayWorld: skipping RT hook bake for '%s': %s", cs.moduleFile.c_str(), err.c_str());
            hp.failed = true;
            return nullptr;
        }
        VkDevice dev = gpu.device.device();
        hp.module = SceneVkShaderModule::create(dev, baked.stage.spirv);
        if (!hp.module) {
            hp.failed = true;
            return nullptr;
        }
        hp.pipeline.start(dev, hp.module, bakeHookPipeLayout_, "rt hook bake", "rt_bake_hook_main");
        hp.bakesFragmentColor = baked.bakesFragmentColor;
        hp.hasFragmentDiscard = baked.hasFragmentDiscard;
        hp.usesVoxelCarve = baked.usesVoxelCarve;
    }
    if (!hp.pipeline.get()) {
        if (!hp.pipeline.usable()) hp.failed = true;
        return nullptr;
    }
    return &hp;
}

bool SceneRayWorld::dispatchHookBake(SceneFrame& frame, VkCommandBuffer cmd, HookBakePipeline& hp,
                                     const MeshDraw& draw, VkBuffer src, VkBuffer dst) {
    SceneGpu& gpu = frame.gpu;
    VkDescriptorSet set3 = gpu.device.frameSet(bakeHookSet3Layout_);
    if (!set3) return false;
    const VkDeviceSize vbBytes = static_cast<VkDeviceSize>(draw.vertexCount) * SceneGpuResources::kVertexStride;
    SceneVkDescriptorWriter w;
    w.writeBuffer(6, src, vbBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(7, dst, vbBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(8, draw.vertices, vbBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.updateSet(gpu.device.device(), set3);

    const VkDescriptorSet sets[5] = {
        frame.cameraSet,
        draw.lightingSet ? draw.lightingSet : frame.lightingSet,
        draw.materialSet ? draw.materialSet : gpu.defaults.defaultMaterialSet,
        set3,
        draw.customSet,
    };
    if (!sets[0] || !sets[1] || !sets[2] || !sets[4]) return false;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, hp.pipeline.get());
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bakeHookPipeLayout_, 0, 5, sets, 0, nullptr);
    vkCmdPushConstants(cmd, bakeHookPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(MeshPushConstants),
                       &draw.push);
    vkCmdDispatch(cmd, (draw.vertexCount + 63u) / 64u, 1, 1);
    return true;
}

SceneRayWorld::DynamicBlas* SceneRayWorld::updateCustomHookBlas(SceneFrame& frame, VkCommandBuffer cmd,
                                                                const MeshDraw& draw, const MeshNode& node,
                                                                uint64_t frameIndex, HookBakeFlags& outFlags) {
    outFlags = {};
    if (!draw.vertices || !draw.indices || draw.vertexCount == 0 || draw.indexCount < 3) return nullptr;
    // (No cap a game's gathered meshes meet: one left unbaked is traced with
    // its raw vertex colour as its base colour, and a hook's vertex colour is
    // often codes, not a colour: a room's brass came back magenta in its
    // reflections.)
    if (draw.vertexCount > (1u << 22)) return nullptr;

    SceneGpu& gpu = frame.gpu;
    HookBakePipeline* pipe = hookBakePipeline(gpu, draw);
    if (!pipe) return nullptr;
    HookBakePipeline& hp = *pipe;
    const CustomShaderState& cs = *draw.custom;

    const uint32_t triCount = draw.indexCount / 3u;
    DynamicBlas& entry = dynamicBlas_[draw.nodeId];
    const bool geomChanged = entry.as == VK_NULL_HANDLE || entry.vertexCount != draw.vertexCount ||
                             entry.indexCount != draw.indexCount || !entry.bakedVerts.isValid();
    // Other vertices or triangles in the same numbers (updateMesh with a mesh
    // reshaped): its buffers do, its BLAS is built anew.
    const bool reshaped = !geomChanged && entry.bakedGeometryGen != node.geometryGeneration();

    // A still hook that does not read the camera or world_pos keeps its bake
    // while what the node is holds: the bake is in the node's own frame and
    // the TLAS instance moves it, so a node that only moved is not baked
    // again (its baked colour keeps the facing it was baked at).
    const bool stillHolds = !geomChanged && !reshaped && node.hookStill() && entry.bakedChangeGen == node.contentGeneration() &&
                            entry.bakedEditGen == node.editGeneration();
    const bool stillReuse = stillHolds && !cs.mentions("camera") && !cs.mentions("world_pos");
    // A hook that leaves its vertices where they are (it writes no position,
    // or the node says it holds still and nothing of it changed), baked again
    // only for its colour, shares a budget of vertices a frame with the others: a
    // room's gathered meshes, hundreds of thousands of vertices, take turns,
    // their rays seeing a colour a few frames old (never more than 16), not
    // all of them baked every frame.
    if (rebakeFrame_ != frameIndex) {
        rebakeFrame_ = frameIndex;
        rebakeCredit_ = std::min<int64_t>(rebakeCredit_ + kRebakeVertsPerFrame, 4 * kRebakeVertsPerFrame);
    }
    const bool colourOnly = stillHolds || (!geomChanged && !reshaped && !cs.hasVertexPos);
    const bool waits = colourOnly && !stillReuse && rebakeCredit_ < static_cast<int64_t>(draw.vertexCount) &&
                       frameIndex - entry.bakedFrame < 16u;
    if (colourOnly && !stillReuse && !waits) rebakeCredit_ -= draw.vertexCount;
    if (stillReuse || waits) {
        entry.lastUsedFrame = frameIndex;
        outFlags.bakedFragColor = entry.bakedFragColor;
        outFlags.hookCutout = entry.bakedHookCutout;
        outFlags.voxelCarve = entry.bakedVoxelCarve;
        return &entry;
    }

    const VkDeviceSize vbBytes = static_cast<VkDeviceSize>(draw.vertexCount) * SceneGpuResources::kVertexStride;
    if (geomChanged) {
        destroyAsDeferred(gpu, entry.as, entry.storage);
        gpu.allocator.destroyBuffer(entry.bakedVerts);
        releaseTriRange(gpu, entry.triOffset, entry.triCount);
        entry.triCount = 0;
        const VkBufferUsageFlags vbUsage =
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        if (!gpu.allocator.createBuffer(vbBytes, vbUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, entry.bakedVerts)) {
            return nullptr;
        }
        const uint32_t triOff = allocTriRange(gpu, cmd, triCount);
        if (triOff == UINT32_MAX) return nullptr;
        entry.triOffset = triOff;
        entry.triCount = triCount;
        entry.vertexCount = draw.vertexCount;
        entry.indexCount = draw.indexCount;
    }

    if (!dispatchHookBake(frame, cmd, hp, draw, draw.vertices, entry.bakedVerts.buffer)) return nullptr;
    barrierComputeToComputeAndAs(cmd);

    // Pack RtTri records from the hook-baked PackedVertex buffer
    queueTriBake(entry.bakedVerts.buffer, draw.indices, triCount, entry.triOffset, hp.bakesFragmentColor);

    const auto baked = [&]() -> DynamicBlas* {
        entry.lastUsedFrame = frameIndex;
        entry.bakedFrame = frameIndex;
        entry.bakedChangeGen = node.contentGeneration();
        entry.bakedEditGen = node.editGeneration();
        entry.bakedGeometryGen = node.geometryGeneration();
        entry.bakedFragColor = hp.bakesFragmentColor;
        entry.bakedHookCutout = hp.hasFragmentDiscard;
        entry.bakedVoxelCarve = hp.usesVoxelCarve;
        outFlags.bakedFragColor = hp.bakesFragmentColor;
        outFlags.hookCutout = hp.hasFragmentDiscard;
        outFlags.voxelCarve = hp.usesVoxelCarve;
        return &entry;
    };
    // Its vertices are where its BLAS has them.
    if (colourOnly) return baked();

    // Build or refit BLAS in-place
    const auto& rt = gpu.device.context().rt();
    VkDevice dev = gpu.device.device();

    VkAccelerationStructureGeometryTrianglesDataKHR triData{};
    triData.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    triData.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    triData.vertexData.deviceAddress = bufferAddress(entry.bakedVerts.buffer);
    triData.vertexStride = SceneGpuResources::kVertexStride;
    triData.maxVertex = draw.vertexCount - 1u;
    triData.indexType = VK_INDEX_TYPE_UINT32;
    triData.indexData.deviceAddress = bufferAddress(draw.indices);

    VkAccelerationStructureGeometryKHR geom{};
    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geom.geometry.triangles = triData;
    geom.flags = 0;

    VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
    buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
                      VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    buildInfo.geometryCount = 1;
    buildInfo.pGeometries = &geom;

    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    rt.getAccelerationStructureBuildSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                          &buildInfo, &triCount, &sizes);
    const bool needCreate = (entry.as == VK_NULL_HANDLE);
    // (A refit keeps the triangles it was built with.)
    const bool build = needCreate || reshaped;
    const VkDeviceSize scratchNeed = build ? sizes.buildScratchSize : sizes.updateScratchSize;
    if (!ensureScratch(gpu, scratchNeed)) return nullptr;

    if (needCreate) {
        const VkBufferUsageFlags asUsage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                           VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        if (!gpu.allocator.createBuffer(sizes.accelerationStructureSize, asUsage,
                                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, entry.storage)) {
            return nullptr;
        }
        VkAccelerationStructureCreateInfoKHR ci{};
        ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        ci.buffer = entry.storage.buffer;
        ci.size = sizes.accelerationStructureSize;
        ci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        if (rt.createAccelerationStructure(dev, &ci, nullptr, &entry.as) != VK_SUCCESS) {
            gpu.allocator.destroyBuffer(entry.storage);
            return nullptr;
        }
        VkAccelerationStructureDeviceAddressInfoKHR addrInfo{};
        addrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
        addrInfo.accelerationStructure = entry.as;
        entry.deviceAddress = rt.getAccelerationStructureDeviceAddress(dev, &addrInfo);
    }

    const VkDeviceSize align =
        std::max<VkDeviceSize>(256, rt.props.minAccelerationStructureScratchOffsetAlignment);
    buildInfo.mode = build ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR
                                : VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
    buildInfo.srcAccelerationStructure = build ? VK_NULL_HANDLE : entry.as;
    buildInfo.dstAccelerationStructure = entry.as;
    buildInfo.scratchData.deviceAddress = alignAddr(bufferAddress(scratchBuf_.buffer), align);

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = triCount;
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;
    rt.cmdBuildAccelerationStructures(cmd, 1, &buildInfo, &pRange);
    barrierAsScratch(cmd);

    return baked();
}

}  // namespace bro::scene::vk
