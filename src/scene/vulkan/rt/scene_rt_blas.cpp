#include "scene/vulkan/rt/scene_ray_world.h"

#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "scene/nodes/mesh_node.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_shader_sets.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "util/log.h"

#include "rt_bake_vert.bk.src.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

struct alignas(16) BakePush {
    uint32_t count = 0;
    uint32_t dstOffset = 0;
    uint32_t extra0 = 0;
    uint32_t extra1 = 0;
};

VkDeviceAddress alignUpAddr(VkDeviceAddress addr, VkDeviceSize align) {
    if (align <= 1) return addr;
    return (addr + align - 1) & ~(align - 1);
}

void barrierComputeToAsBuild(VkCommandBuffer cmd) {
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &b, 0, nullptr, 0, nullptr);
}

void barrierAsScratchReuse(VkCommandBuffer cmd) {
    VkMemoryBarrier b{};
    b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    b.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    b.dstAccessMask =
        VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1, &b, 0, nullptr, 0,
                         nullptr);
}

void downsampleTileRgba(const uint8_t* src, int sw, int sh, uint8_t* dst, uint32_t tileSize) {
    const float sx = static_cast<float>(sw) / static_cast<float>(tileSize);
    const float sy = static_cast<float>(sh) / static_cast<float>(tileSize);
    for (uint32_t y = 0; y < tileSize; ++y) {
        const float fy = (static_cast<float>(y) + 0.5f) * sy - 0.5f;
        const int y0 = std::clamp(static_cast<int>(std::floor(fy)), 0, sh - 1);
        const int y1 = std::min(y0 + 1, sh - 1);
        const float wy = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
        for (uint32_t x = 0; x < tileSize; ++x) {
            const float fx = (static_cast<float>(x) + 0.5f) * sx - 0.5f;
            const int x0 = std::clamp(static_cast<int>(std::floor(fx)), 0, sw - 1);
            const int x1 = std::min(x0 + 1, sw - 1);
            const float wx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);
            const uint8_t* p00 = src + (static_cast<size_t>(y0) * sw + x0) * 4;
            const uint8_t* p10 = src + (static_cast<size_t>(y0) * sw + x1) * 4;
            const uint8_t* p01 = src + (static_cast<size_t>(y1) * sw + x0) * 4;
            const uint8_t* p11 = src + (static_cast<size_t>(y1) * sw + x1) * 4;
            uint8_t* out = dst + (static_cast<size_t>(y) * tileSize + x) * 4;
            for (int c = 0; c < 4; ++c) {
                const float a = static_cast<float>(p00[c]) * (1.0f - wx) + static_cast<float>(p10[c]) * wx;
                const float b = static_cast<float>(p01[c]) * (1.0f - wx) + static_cast<float>(p11[c]) * wx;
                out[c] = static_cast<uint8_t>(std::clamp(a * (1.0f - wy) + b * wy + 0.5f, 0.0f, 255.0f));
            }
        }
    }
}

}  // namespace

VkDeviceAddress SceneRayWorld::bufferAddress(VkBuffer buf) const {
    if (buf == VK_NULL_HANDLE || !device_) return 0;
    VkBufferDeviceAddressInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    info.buffer = buf;
    return vkGetBufferDeviceAddress(device_->device(), &info);
}

void SceneRayWorld::destroyAsDeferred(SceneGpu& gpu, VkAccelerationStructureKHR& as, SceneVkBuffer& storage) {
    if (as != VK_NULL_HANDLE) {
        VkDevice dev = gpu.device.device();
        auto fn = gpu.device.context().rt().destroyAccelerationStructure;
        VkAccelerationStructureKHR dead = as;
        as = VK_NULL_HANDLE;
        gpu.device.defer([dev, fn, dead] {
            if (fn && dead != VK_NULL_HANDLE) fn(dev, dead, nullptr);
        });
    }
    if (storage.isValid()) {
        gpu.allocator.destroyBuffer(storage);
    }
}

bool SceneRayWorld::ensureBakeTriPipeline(SceneGpu& gpu) {
    if (bakeTriPipe_) return true;
    if (bakeTriFailed_) return false;
    VkDevice dev = gpu.device.device();

    SceneVkDescriptorLayoutBuilder b;
    b.addBinding(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    bakeTriLayout_ = b.build(dev);
    if (!bakeTriLayout_) { bakeTriFailed_ = true; return false; }

    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(BakePush)};
    VkPipelineLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = 1;
    li.pSetLayouts = &bakeTriLayout_;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev, &li, nullptr, &bakeTriPipeLayout_) != VK_SUCCESS) {
        bakeTriFailed_ = true;
        return false;
    }

    VkShaderModule mod =
        createKernelStageModule(dev, "rt/rt_bake_vert.bk", kBkRtBakeVertSrc, "rt_bake_static_tri");
    if (!mod) { bakeTriFailed_ = true; return false; }
    bakeTriPipe_ =
        createComputePipeline(dev, mod, bakeTriPipeLayout_, "rt_bake_static_tri", "rt_bake_static_tri");
    SceneVkShaderModule::destroy(dev, mod);
    if (!bakeTriPipe_) { bakeTriFailed_ = true; return false; }
    return true;
}

bool SceneRayWorld::ensureBakeSkinPipeline(SceneGpu& gpu) {
    if (bakeSkinPipe_) return true;
    if (bakeSkinFailed_) return false;
    VkDevice dev = gpu.device.device();

    SceneVkDescriptorLayoutBuilder b;
    b.addBinding(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    b.addBinding(3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    bakeSkinLayout_ = b.build(dev);
    if (!bakeSkinLayout_) { bakeSkinFailed_ = true; return false; }

    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(BakePush)};
    VkPipelineLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = 1;
    li.pSetLayouts = &bakeSkinLayout_;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev, &li, nullptr, &bakeSkinPipeLayout_) != VK_SUCCESS) {
        bakeSkinFailed_ = true;
        return false;
    }

    VkShaderModule mod =
        createKernelStageModule(dev, "rt/rt_bake_vert.bk", kBkRtBakeVertSrc, "rt_bake_skinned");
    if (!mod) { bakeSkinFailed_ = true; return false; }
    bakeSkinPipe_ =
        createComputePipeline(dev, mod, bakeSkinPipeLayout_, "rt_bake_skinned", "rt_bake_skinned");
    SceneVkShaderModule::destroy(dev, mod);
    if (!bakeSkinPipe_) { bakeSkinFailed_ = true; return false; }
    return true;
}

void SceneRayWorld::cleanupBlasPipelines(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    if (bakeTriPipe_) destroyScenePipeline(dev, bakeTriPipe_, nullptr);
    if (bakeTriPipeLayout_) vkDestroyPipelineLayout(dev, bakeTriPipeLayout_, nullptr);
    if (bakeTriLayout_) vkDestroyDescriptorSetLayout(dev, bakeTriLayout_, nullptr);
    if (bakeSkinPipe_) destroyScenePipeline(dev, bakeSkinPipe_, nullptr);
    if (bakeSkinPipeLayout_) vkDestroyPipelineLayout(dev, bakeSkinPipeLayout_, nullptr);
    if (bakeSkinLayout_) vkDestroyDescriptorSetLayout(dev, bakeSkinLayout_, nullptr);
    bakeTriPipe_ = bakeSkinPipe_ = VK_NULL_HANDLE;
    bakeTriPipeLayout_ = bakeSkinPipeLayout_ = VK_NULL_HANDLE;
    bakeTriLayout_ = bakeSkinLayout_ = VK_NULL_HANDLE;
}

bool SceneRayWorld::ensureScratch(SceneGpu& gpu, VkDeviceSize minBytes) {
    const VkDeviceSize align = std::max<VkDeviceSize>(
        256, gpu.device.context().rt().props.minAccelerationStructureScratchOffsetAlignment);
    const VkDeviceSize need = std::max<VkDeviceSize>(minBytes + align, 2u * 1024u * 1024u);
    if (scratchBuf_.isValid() && scratchBuf_.size >= need) return true;
    const VkDeviceSize prevSize = scratchBuf_.size;
    gpu.allocator.destroyBuffer(scratchBuf_);
    const VkDeviceSize alloc = std::max(need, prevSize * 2);
    const VkBufferUsageFlags usage =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    return gpu.allocator.createBuffer(alloc, usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, scratchBuf_);
}

bool SceneRayWorld::ensureTriBuffer(SceneGpu& gpu, VkCommandBuffer cmd, uint32_t neededTris) {
    if (triBuf_.isValid() && neededTris <= triCapacity_) return true;
    uint32_t nextCap = std::max(triCapacity_ ? triCapacity_ * 2u : kInitialTriCapacity, neededTris);
    if (nextCap > kMaxTriCapacity) {
        if (neededTris > kMaxTriCapacity) return false;
        nextCap = kMaxTriCapacity;
    }
    SceneVkBuffer nextBuf;
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!gpu.allocator.createBuffer(static_cast<VkDeviceSize>(nextCap) * kRtTriBytes, usage,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, nextBuf)) {
        return false;
    }
    if (triBuf_.isValid() && triCursor_ > 0 && cmd != VK_NULL_HANDLE) {
        const VkDeviceSize copyBytes = static_cast<VkDeviceSize>(triCursor_) * kRtTriBytes;
        render::cmdBufferBarrier(cmd, triBuf_.buffer, 0, copyBytes, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_ACCESS_TRANSFER_READ_BIT);
        VkBufferCopy cp{0, 0, copyBytes};
        vkCmdCopyBuffer(cmd, triBuf_.buffer, nextBuf.buffer, 1, &cp);
        render::cmdBufferBarrier(cmd, nextBuf.buffer, 0, copyBytes, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
    gpu.allocator.destroyBuffer(triBuf_);
    triBuf_ = nextBuf;
    triCapacity_ = nextCap;
    return true;
}

uint32_t SceneRayWorld::allocTriRange(SceneGpu& gpu, VkCommandBuffer cmd, uint32_t triCount) {
    if (triCount == 0) return 0;
    // First fit among the freed ranges. (Meshes come and go all match long,
    // a swarm's dead among them: without reuse the arena's end is reached,
    // and the ranges of the BLASes alive this frame can't be taken back.)
    auto& free = triFree_->ranges;
    for (auto it = free.begin(); it != free.end(); ++it) {
        if (it->second < triCount) continue;
        const uint32_t off = it->first, left = it->second - triCount;
        free.erase(it);
        if (left) free.emplace(off + triCount, left);
        return off;
    }
    if (triCursor_ + triCount > kMaxTriCapacity) return UINT32_MAX;
    if (!ensureTriBuffer(gpu, cmd, triCursor_ + triCount)) return UINT32_MAX;
    const uint32_t off = triCursor_;
    triCursor_ += triCount;
    return off;
}

void SceneRayWorld::releaseTriRange(SceneGpu& gpu, uint32_t offset, uint32_t count) {
    if (count == 0) return;
    gpu.device.defer([list = triFree_, offset, count] {
        auto& free = list->ranges;
        auto [it, _] = free.emplace(offset, count);
        if (auto next = std::next(it); next != free.end() && it->first + it->second == next->first) {
            it->second += next->second;
            free.erase(next);
        }
        if (it != free.begin()) {
            if (auto prev = std::prev(it); prev->first + prev->second == it->first) {
                prev->second += it->second;
                free.erase(it);
            }
        }
    });
}

void SceneRayWorld::queueTriBake(VkBuffer vb, VkBuffer ib, uint32_t triCount, uint32_t dstOffset,
                                 bool sentLight) {
    if (triCount == 0 || vb == VK_NULL_HANDLE || ib == VK_NULL_HANDLE) return;
    triBakes_.push_back({vb, ib, triCount, dstOffset, sentLight});
}

void SceneRayWorld::flushTriBakes(SceneGpu& gpu, VkCommandBuffer cmd) {
    if (triBakes_.empty()) return;
    if (!triBuf_.isValid() || !ensureBakeTriPipeline(gpu)) {
        triBakes_.clear();
        return;
    }
    // After the builds just recorded (and the skinned and hooked vertices
    // they read) and whatever read triBuf_ before (the last frame's rays).
    render::cmdMemoryBarrier(cmd,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR | VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bakeTriPipe_);
    for (const TriBake& b : triBakes_) {
        VkDescriptorSet set = gpu.device.frameSet(bakeTriLayout_);
        if (!set) break;
        SceneVkDescriptorWriter w;
        w.writeBuffer(0, b.vb, VK_WHOLE_SIZE, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.writeBuffer(1, b.ib, VK_WHOLE_SIZE, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.writeBuffer(2, triBuf_.buffer, triBuf_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        w.updateSet(gpu.device.device(), set);
        const BakePush push{b.triCount, b.dstOffset, b.sentLight ? 1u : 0u, 0};
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bakeTriPipeLayout_, 0, 1, &set, 0, nullptr);
        vkCmdPushConstants(cmd, bakeTriPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, (b.triCount + 63u) / 64u, 1, 1);
    }
    triBakes_.clear();
    // The rays this frame's passes cast read them (updatePersistentRtSet's
    // barrier orders the TLAS build; this orders the attributes).
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT);
}

void SceneRayWorld::dispatchBakeSkinned(SceneGpu& gpu, VkCommandBuffer cmd, VkBuffer srcVb, VkBuffer skinBuf,
                                        VkBuffer dstVb, const VkDescriptorBufferInfo& paletteUbo,
                                        uint32_t vertexCount) {
    if (vertexCount == 0 || !paletteUbo.buffer || !ensureBakeSkinPipeline(gpu)) return;
    VkDescriptorSet set = gpu.device.frameSet(bakeSkinLayout_);
    if (!set) return;
    SceneVkDescriptorWriter w;
    w.writeBuffer(0, srcVb, VK_WHOLE_SIZE, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(1, skinBuf, VK_WHOLE_SIZE, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(2, dstVb, VK_WHOLE_SIZE, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(3, paletteUbo.buffer, paletteUbo.range, paletteUbo.offset, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    w.updateSet(gpu.device.device(), set);

    BakePush push{vertexCount, 0, 0, 0};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bakeSkinPipe_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, bakeSkinPipeLayout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, bakeSkinPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (vertexCount + 63u) / 64u, 1, 1);
}

SceneRayWorld::StaticBlas* SceneRayWorld::ensureStaticBlas(SceneGpu& gpu, VkCommandBuffer cmd,
                                                           const MeshDraw& draw, uint64_t frameIndex) {
    if (draw.vertices == VK_NULL_HANDLE || draw.indices == VK_NULL_HANDLE || draw.vertexCount == 0 ||
        draw.indexCount < 3) {
        return nullptr;
    }
    const uint64_t key = reinterpret_cast<uint64_t>(draw.vertices) ^
                         (reinterpret_cast<uint64_t>(draw.indices) * 1099511628211ull);
    auto it = staticBlas_.find(key);
    if (it != staticBlas_.end() && it->second.as != VK_NULL_HANDLE &&
        it->second.vertexCount == draw.vertexCount && it->second.indexCount == draw.indexCount) {
        it->second.lastUsedFrame = frameIndex;
        return &it->second;
    }
    if (it != staticBlas_.end()) {
        destroyAsDeferred(gpu, it->second.as, it->second.storage);
        releaseTriRange(gpu, it->second.triOffset, it->second.triCount);
        staticBlas_.erase(it);
    }

    // Strictly 1 copy of the mesh (ignoring SceneGpuResources::repeated copies!).
    const uint32_t triCount = draw.indexCount / 3u;
    const uint32_t triOffset = allocTriRange(gpu, cmd, triCount);
    if (triOffset == UINT32_MAX) return nullptr;
    // (Every return short of storing the entry gives its range back.)
    struct RangeGuard {
        SceneRayWorld* self; SceneGpu& gpu; uint32_t off, count; bool kept = false;
        ~RangeGuard() { if (!kept) self->releaseTriRange(gpu, off, count); }
    } guard{this, gpu, triOffset, triCount};

    const auto& rt = gpu.device.context().rt();
    VkDevice dev = gpu.device.device();

    VkAccelerationStructureGeometryTrianglesDataKHR tris{};
    tris.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    tris.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    tris.vertexData.deviceAddress = bufferAddress(draw.vertices);
    tris.vertexStride = SceneGpuResources::kVertexStride;
    tris.maxVertex = draw.vertexCount - 1u;
    tris.indexType = VK_INDEX_TYPE_UINT32;
    tris.indexData.deviceAddress = bufferAddress(draw.indices);
    if (!tris.vertexData.deviceAddress || !tris.indexData.deviceAddress) return nullptr;

    VkAccelerationStructureGeometryKHR geom{};
    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geom.geometry.triangles = tris;
    geom.flags = (draw.push.pbrParams[2] > 0.0f) ? 0u : VK_GEOMETRY_OPAQUE_BIT_KHR;

    VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
    buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    buildInfo.geometryCount = 1;
    buildInfo.pGeometries = &geom;

    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    rt.getAccelerationStructureBuildSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                          &buildInfo, &triCount, &sizes);
    if (!ensureScratch(gpu, sizes.buildScratchSize)) return nullptr;

    StaticBlas entry{};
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

    const VkDeviceSize align =
        std::max<VkDeviceSize>(256, rt.props.minAccelerationStructureScratchOffsetAlignment);
    buildInfo.dstAccelerationStructure = entry.as;
    buildInfo.scratchData.deviceAddress = alignUpAddr(bufferAddress(scratchBuf_.buffer), align);

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = triCount;
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;
    rt.cmdBuildAccelerationStructures(cmd, 1, &buildInfo, &pRange);
    barrierAsScratchReuse(cmd);

    queueTriBake(draw.vertices, draw.indices, triCount, triOffset);

    VkAccelerationStructureDeviceAddressInfoKHR addrInfo{};
    addrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    addrInfo.accelerationStructure = entry.as;
    entry.deviceAddress = rt.getAccelerationStructureDeviceAddress(dev, &addrInfo);
    entry.vertexCount = draw.vertexCount;
    entry.indexCount = draw.indexCount;
    entry.triOffset = triOffset;
    entry.triCount = triCount;
    entry.lastUsedFrame = frameIndex;
    guard.kept = true;

    auto [ins, _] = staticBlas_.emplace(key, std::move(entry));
    return &ins->second;
}

SceneRayWorld::DynamicBlas* SceneRayWorld::updateSkinnedBlas(SceneGpu& gpu, VkCommandBuffer cmd,
                                                             const MeshDraw& draw, const float* bonePalette,
                                                             size_t boneFloats, uint64_t frameIndex) {
    if (draw.vertices == VK_NULL_HANDLE || draw.indices == VK_NULL_HANDLE || draw.skin == VK_NULL_HANDLE ||
        draw.vertexCount == 0 || draw.indexCount < 3 || !bonePalette || boneFloats < 16) {
        return nullptr;
    }

    const uint32_t triCount = draw.indexCount / 3u;
    const VkDeviceSize vbBytes =
        static_cast<VkDeviceSize>(draw.vertexCount) * SceneGpuResources::kVertexStride;
    auto& entry = dynamicBlas_[draw.nodeId];
    const bool needCreate = entry.as == VK_NULL_HANDLE || entry.vertexCount != draw.vertexCount ||
                            entry.indexCount != draw.indexCount || !entry.bakedVerts.isValid();
    if (needCreate) {
        destroyAsDeferred(gpu, entry.as, entry.storage);
        gpu.allocator.destroyBuffer(entry.bakedVerts);
        releaseTriRange(gpu, entry.triOffset, entry.triCount);
        entry.triCount = 0;
        const VkBufferUsageFlags vbUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                           VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        if (!gpu.allocator.createBuffer(vbBytes, vbUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                        entry.bakedVerts)) {
            return nullptr;
        }
        entry.triOffset = allocTriRange(gpu, cmd, triCount);
        if (entry.triOffset == UINT32_MAX) return nullptr;
        entry.vertexCount = draw.vertexCount;
        entry.indexCount = draw.indexCount;
        entry.triCount = triCount;
    }

    // Pad bone palette to 16 KB std140 UBO matching SkinBones { bones: array<vec4<f32>, 1024> }.
    std::array<float, 4096> padded{};
    const size_t copyFloats = std::min(boneFloats, padded.size());
    std::memcpy(padded.data(), bonePalette, copyFloats * sizeof(float));
    const VkDescriptorBufferInfo ubo = gpu.device.frameUniform(padded.data(), sizeof(padded));
    if (!ubo.buffer) return nullptr;

    dispatchBakeSkinned(gpu, cmd, draw.vertices, draw.skin, entry.bakedVerts.buffer, ubo, draw.vertexCount);
    barrierComputeToAsBuild(cmd);
    queueTriBake(entry.bakedVerts.buffer, draw.indices, triCount, entry.triOffset);

    const auto& rt = gpu.device.context().rt();
    VkDevice dev = gpu.device.device();

    VkAccelerationStructureGeometryTrianglesDataKHR tris{};
    tris.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    tris.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    tris.vertexData.deviceAddress = bufferAddress(entry.bakedVerts.buffer);
    tris.vertexStride = SceneGpuResources::kVertexStride;
    tris.maxVertex = draw.vertexCount - 1u;
    tris.indexType = VK_INDEX_TYPE_UINT32;
    tris.indexData.deviceAddress = bufferAddress(draw.indices);

    VkAccelerationStructureGeometryKHR geom{};
    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geom.geometry.triangles = tris;
    geom.flags = (draw.push.pbrParams[2] > 0.0f) ? 0u : VK_GEOMETRY_OPAQUE_BIT_KHR;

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
    const VkDeviceSize scratchNeed = needCreate ? sizes.buildScratchSize : sizes.updateScratchSize;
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
    buildInfo.mode = needCreate ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR
                                : VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
    buildInfo.srcAccelerationStructure = needCreate ? VK_NULL_HANDLE : entry.as;
    buildInfo.dstAccelerationStructure = entry.as;
    buildInfo.scratchData.deviceAddress = alignUpAddr(bufferAddress(scratchBuf_.buffer), align);

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = triCount;
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;
    rt.cmdBuildAccelerationStructures(cmd, 1, &buildInfo, &pRange);
    barrierAsScratchReuse(cmd);

    entry.lastUsedFrame = frameIndex;
    return &entry;
}

SceneRayWorld::DynamicBlas* SceneRayWorld::updateDynamicVertexBlas(SceneGpu& gpu, VkCommandBuffer cmd,
                                                                   const MeshDraw& draw,
                                                                   uint64_t frameIndex) {
    if (draw.vertices == VK_NULL_HANDLE || draw.indices == VK_NULL_HANDLE ||
        draw.vertexCount == 0 || draw.indexCount < 3) {
        return nullptr;
    }

    const uint32_t triCount = draw.indexCount / 3u;
    auto& entry = dynamicBlas_[draw.nodeId];
    const bool needCreate = entry.as == VK_NULL_HANDLE || entry.vertexCount != draw.vertexCount ||
                            entry.indexCount != draw.indexCount;
    if (needCreate) {
        destroyAsDeferred(gpu, entry.as, entry.storage);
        gpu.allocator.destroyBuffer(entry.bakedVerts);
        releaseTriRange(gpu, entry.triOffset, entry.triCount);
        entry.triCount = 0;
        entry.triOffset = allocTriRange(gpu, cmd, triCount);
        if (entry.triOffset == UINT32_MAX) return nullptr;
        entry.vertexCount = draw.vertexCount;
        entry.indexCount = draw.indexCount;
        entry.triCount = triCount;
    }

    const VkDeviceAddress vbAddr = bufferAddress(draw.vertices);
    const VkDeviceAddress ibAddr = bufferAddress(draw.indices);
    if (!vbAddr || !ibAddr) return nullptr;

    queueTriBake(draw.vertices, draw.indices, triCount, entry.triOffset);

    const auto& rt = gpu.device.context().rt();
    VkDevice dev = gpu.device.device();

    VkAccelerationStructureGeometryTrianglesDataKHR tris{};
    tris.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    tris.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    tris.vertexData.deviceAddress = vbAddr;
    tris.vertexStride = SceneGpuResources::kVertexStride;
    tris.maxVertex = draw.vertexCount - 1u;
    tris.indexType = VK_INDEX_TYPE_UINT32;
    tris.indexData.deviceAddress = ibAddr;

    VkAccelerationStructureGeometryKHR geom{};
    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geom.geometry.triangles = tris;
    geom.flags = (draw.push.pbrParams[2] > 0.0f) ? 0u : VK_GEOMETRY_OPAQUE_BIT_KHR;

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
    const VkDeviceSize scratchNeed = needCreate ? sizes.buildScratchSize : sizes.updateScratchSize;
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
    buildInfo.mode = needCreate ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR
                                : VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
    buildInfo.srcAccelerationStructure = needCreate ? VK_NULL_HANDLE : entry.as;
    buildInfo.dstAccelerationStructure = entry.as;
    buildInfo.scratchData.deviceAddress = alignUpAddr(bufferAddress(scratchBuf_.buffer), align);

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = triCount;
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;
    rt.cmdBuildAccelerationStructures(cmd, 1, &buildInfo, &pRange);
    barrierAsScratchReuse(cmd);

    entry.lastUsedFrame = frameIndex;
    return &entry;
}

bool SceneRayWorld::buildVoxelAabbBlas(SceneGpu& gpu, VkCommandBuffer cmd,
                                       const std::vector<VkAabbPositionsKHR>& aabbs) {
    destroyAsDeferred(gpu, voxelBlas_.as, voxelBlas_.storage);
    voxelBlas_.deviceAddress = 0;
    voxelBlas_.regionCount = 0;
    if (aabbs.empty()) return false;

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(aabbs.size() * sizeof(VkAabbPositionsKHR));
    render::UploadSlice slice = gpu.device.frameUpload(bytes, 16);
    if (!slice) return false;
    std::memcpy(slice.mapped, aabbs.data(), static_cast<size_t>(bytes));

    const auto& rt = gpu.device.context().rt();
    VkDevice dev = gpu.device.device();
    const uint32_t primCount = static_cast<uint32_t>(aabbs.size());

    VkAccelerationStructureGeometryAabbsDataKHR aabbData{};
    aabbData.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
    aabbData.data.deviceAddress = bufferAddress(slice.buffer) + slice.offset;
    aabbData.stride = sizeof(VkAabbPositionsKHR);

    VkAccelerationStructureGeometryKHR geom{};
    geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType = VK_GEOMETRY_TYPE_AABBS_KHR;
    geom.geometry.aabbs = aabbData;
    geom.flags = 0;  // non-opaque so ray_query yields CANDIDATE_AABB for voxeldag::trace_region

    VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
    buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    buildInfo.geometryCount = 1;
    buildInfo.pGeometries = &geom;

    VkAccelerationStructureBuildSizesInfoKHR sizes{};
    sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    rt.getAccelerationStructureBuildSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                          &buildInfo, &primCount, &sizes);
    if (!ensureScratch(gpu, sizes.buildScratchSize)) return false;

    const VkBufferUsageFlags asUsage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (!gpu.allocator.createBuffer(sizes.accelerationStructureSize, asUsage,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, voxelBlas_.storage)) {
        return false;
    }

    VkAccelerationStructureCreateInfoKHR ci{};
    ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    ci.buffer = voxelBlas_.storage.buffer;
    ci.size = sizes.accelerationStructureSize;
    ci.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    if (rt.createAccelerationStructure(dev, &ci, nullptr, &voxelBlas_.as) != VK_SUCCESS) {
        gpu.allocator.destroyBuffer(voxelBlas_.storage);
        return false;
    }

    const VkDeviceSize align =
        std::max<VkDeviceSize>(256, rt.props.minAccelerationStructureScratchOffsetAlignment);
    buildInfo.dstAccelerationStructure = voxelBlas_.as;
    buildInfo.scratchData.deviceAddress = alignUpAddr(bufferAddress(scratchBuf_.buffer), align);

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = primCount;
    const VkAccelerationStructureBuildRangeInfoKHR* pRange = &range;
    rt.cmdBuildAccelerationStructures(cmd, 1, &buildInfo, &pRange);
    barrierAsScratchReuse(cmd);

    VkAccelerationStructureDeviceAddressInfoKHR addrInfo{};
    addrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    addrInfo.accelerationStructure = voxelBlas_.as;
    voxelBlas_.deviceAddress = rt.getAccelerationStructureDeviceAddress(dev, &addrInfo);
    voxelBlas_.regionCount = primCount;
    return true;
}

bool SceneRayWorld::ensureAtlasTile(SceneGpu& gpu, uint32_t nodeId, const NodeTexture& tex, uint64_t frameIndex,
                                    float outUv[4]) {
    if (tex.empty() || !atlasImg_.isValid()) return false;

    uint32_t slotIdx = UINT32_MAX;
    if (auto it = nodeToAtlasSlot_.find(nodeId); it != nodeToAtlasSlot_.end()) {
        slotIdx = it->second;
        if (atlasSlots_[slotIdx].occupied && atlasSlots_[slotIdx].nodeId == nodeId &&
            atlasSlots_[slotIdx].texGen == tex.generation) {
            atlasSlots_[slotIdx].lastUsedFrame = frameIndex;
        } else {
            // Re-upload into same slot
            std::vector<uint8_t> tile(kAtlasTile * kAtlasTile * 4);
            downsampleTileRgba(tex.rgba.data(), tex.width, tex.height, tile.data(), kAtlasTile);
            const uint32_t tx = slotIdx % kAtlasGrid;
            const uint32_t ty = slotIdx / kAtlasGrid;
            ImageRegion reg{};
            reg.x = static_cast<int32_t>(tx * kAtlasTile);
            reg.y = static_cast<int32_t>(ty * kAtlasTile);
            reg.width = kAtlasTile;
            reg.height = kAtlasTile;
            gpu.allocator.uploadImage(atlasImg_, tile.data(), tile.size(), reg, false);
            atlasSlots_[slotIdx] = {nodeId, tex.generation, frameIndex, true};
        }
    } else {
        // Find free slot or LRU slot
        uint64_t oldest = UINT64_MAX;
        for (uint32_t i = 0; i < kAtlasSlots; ++i) {
            if (!atlasSlots_[i].occupied) {
                slotIdx = i;
                break;
            }
            if (atlasSlots_[i].lastUsedFrame < oldest) {
                oldest = atlasSlots_[i].lastUsedFrame;
                slotIdx = i;
            }
        }
        if (slotIdx >= kAtlasSlots) return false;
        if (atlasSlots_[slotIdx].occupied) {
            nodeToAtlasSlot_.erase(atlasSlots_[slotIdx].nodeId);
        }
        std::vector<uint8_t> tile(kAtlasTile * kAtlasTile * 4);
        downsampleTileRgba(tex.rgba.data(), tex.width, tex.height, tile.data(), kAtlasTile);
        const uint32_t tx = slotIdx % kAtlasGrid;
        const uint32_t ty = slotIdx / kAtlasGrid;
        ImageRegion reg{};
        reg.x = static_cast<int32_t>(tx * kAtlasTile);
        reg.y = static_cast<int32_t>(ty * kAtlasTile);
        reg.width = kAtlasTile;
        reg.height = kAtlasTile;
        gpu.allocator.uploadImage(atlasImg_, tile.data(), tile.size(), reg, false);
        atlasSlots_[slotIdx] = {nodeId, tex.generation, frameIndex, true};
        nodeToAtlasSlot_[nodeId] = slotIdx;
    }

    const uint32_t tx = slotIdx % kAtlasGrid;
    const uint32_t ty = slotIdx / kAtlasGrid;
    const float invGrid = 1.0f / static_cast<float>(kAtlasGrid);
    const float halfTexel = 0.5f / static_cast<float>(kAtlasSize);
    outUv[0] = static_cast<float>(tx) * invGrid + halfTexel;
    outUv[1] = static_cast<float>(ty) * invGrid + halfTexel;
    outUv[2] = invGrid - 2.0f * halfTexel;
    outUv[3] = invGrid - 2.0f * halfTexel;
    return true;
}

void SceneRayWorld::pruneUnusedBlas(SceneGpu& gpu, uint64_t currentFrame) {
    constexpr uint64_t kMaxIdleFrames = 240;
    for (auto it = staticBlas_.begin(); it != staticBlas_.end();) {
        if (currentFrame > it->second.lastUsedFrame + kMaxIdleFrames) {
            destroyAsDeferred(gpu, it->second.as, it->second.storage);
            releaseTriRange(gpu, it->second.triOffset, it->second.triCount);
            it = staticBlas_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = dynamicBlas_.begin(); it != dynamicBlas_.end();) {
        if (currentFrame > it->second.lastUsedFrame + kMaxIdleFrames) {
            destroyAsDeferred(gpu, it->second.as, it->second.storage);
            gpu.allocator.destroyBuffer(it->second.bakedVerts);
            releaseTriRange(gpu, it->second.triOffset, it->second.triCount);
            it = dynamicBlas_.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace bro::scene::vk
