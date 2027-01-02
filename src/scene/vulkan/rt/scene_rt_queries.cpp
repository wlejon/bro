// Hardware GPU Ray-Query Batch Service (`rt_query_batch`) for SceneRayWorld:
//   - Immediate ticket-waited `raycastBatch` for `scene.raycastBatch` (JS / AI sensors)
//   - Zero-stall 3-slot async readback ring executed inside `buildFrame` for `WorldAcoustics`
#include "scene/vulkan/rt/scene_ray_world.h"

#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "scene/vulkan/draw/pass_voxel_dag.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "util/log.h"

#include "rt_query_batch.bk.src.h"
#include "rt_query_tensor.bk.src.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {

struct alignas(16) QueryPush {
    uint32_t count = 0;
    uint32_t mask = 0;
    uint32_t extra0 = 0;
    uint32_t extra1 = 0;
};
static_assert(sizeof(QueryPush) == 16);

struct alignas(16) TensorQueryPush {
    uint32_t count = 0;
    uint32_t mask = 0;
    uint32_t origCols = 3;
    uint32_t dirCols = 3;
    float eyeX = 0.0f;
    float eyeY = 0.0f;
    float eyeZ = 0.0f;
    float sharedMax = 100.0f;
    uint32_t maxStride = 0;
    uint32_t maskValidW = 0;
    float tmin = 1e-3f;
    uint32_t pad0 = 0;
};
static_assert(sizeof(TensorQueryPush) == 48);

void deferBuffer(SceneGpu& gpu, SceneVkBuffer& buf) {
    gpu.allocator.destroyBuffer(buf);
}

bool ensureRayBuffers(SceneGpu& gpu, SceneVkBuffer& rayBuf, SceneVkBuffer& hitDevBuf,
                      SceneVkBuffer& hitReadBuf, uint32_t& cap, uint32_t needed) {
    if (needed == 0) return true;
    if (cap >= needed && rayBuf.isValid() && hitDevBuf.isValid() && hitReadBuf.isValid()) return true;
    const uint32_t nextCap = std::max(needed, std::max(cap * 2u, 256u));
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(nextCap) * 2u * 4u * sizeof(float);  // 32 B/ray

    deferBuffer(gpu, rayBuf);
    deferBuffer(gpu, hitDevBuf);
    deferBuffer(gpu, hitReadBuf);
    cap = 0;

    if (!gpu.allocator.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, rayBuf) ||
        !gpu.allocator.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, hitDevBuf) ||
        !gpu.allocator.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                    gpu.allocator.readbackMemory(), hitReadBuf) ||
        !hitReadBuf.mappedData) {
        deferBuffer(gpu, rayBuf);
        deferBuffer(gpu, hitDevBuf);
        deferBuffer(gpu, hitReadBuf);
        return false;
    }
    cap = nextCap;
    return true;
}

uint32_t floatBitsToU32(float f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, 4);
    return u;
}

}  // namespace

bool SceneRayWorld::ensureQueryPipeline(SceneGpu& gpu) {
    if (queryPipe_) return true;
    if (queryPipeFailed_ || !rtSetLayout_) return false;
    VkDevice dev = gpu.device.device();

    SceneVkDescriptorLayoutBuilder b;
    b.addBinding(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);  // query_rays
    b.addBinding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);  // query_hits
    querySetLayout_ = b.build(dev);
    if (!querySetLayout_) { queryPipeFailed_ = true; return false; }

    const VkDescriptorSetLayout sets[2] = {rtSetLayout_, querySetLayout_};
    VkPushConstantRange pushRange{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(QueryPush)};
    VkPipelineLayoutCreateInfo li{};
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    li.setLayoutCount = 2;
    li.pSetLayouts = sets;
    li.pushConstantRangeCount = 1;
    li.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(dev, &li, nullptr, &queryPipeLayout_) != VK_SUCCESS) {
        queryPipeFailed_ = true;
        return false;
    }

    VkShaderModule mod = createKernelStageModule(dev, "rt/rt_query_batch.bk", kBkRtQueryBatchSrc, "rt_query_batch");
    if (!mod) { queryPipeFailed_ = true; return false; }
    queryPipe_ = createComputePipeline(dev, mod, queryPipeLayout_, "rt_query_batch", "rt_query_batch");
    SceneVkShaderModule::destroy(dev, mod);
    if (!queryPipe_) { queryPipeFailed_ = true; return false; }
    return true;
}

bool SceneRayWorld::ensureTensorQueryPipeline(SceneGpu& gpu) {
    if (tensorQueryPipe_) return true;
    if (tensorQueryPipeFailed_ || !rtSetLayout_) return false;
    VkDevice dev = gpu.device.device();

    SceneVkDescriptorLayoutBuilder tb;
    tb.addBinding(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);  // in_origins
    tb.addBinding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);  // in_dirs
    tb.addBinding(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);  // in_max_dists
    tb.addBinding(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);  // out_obs
    tensorQuerySetLayout_ = tb.build(dev);
    if (!tensorQuerySetLayout_) { tensorQueryPipeFailed_ = true; return false; }

    const VkDescriptorSetLayout tsets[2] = {rtSetLayout_, tensorQuerySetLayout_};
    VkPushConstantRange tpushRange{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(TensorQueryPush)};
    VkPipelineLayoutCreateInfo tli{};
    tli.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    tli.setLayoutCount = 2;
    tli.pSetLayouts = tsets;
    tli.pushConstantRangeCount = 1;
    tli.pPushConstantRanges = &tpushRange;
    if (vkCreatePipelineLayout(dev, &tli, nullptr, &tensorQueryPipeLayout_) != VK_SUCCESS) {
        tensorQueryPipeFailed_ = true;
        return false;
    }

    VkShaderModule tmod = createKernelStageModule(dev, "rt/rt_query_tensor.bk", kBkRtQueryTensorSrc, "rt_query_tensor");
    if (!tmod) { tensorQueryPipeFailed_ = true; return false; }
    tensorQueryPipe_ = createComputePipeline(dev, tmod, tensorQueryPipeLayout_, "rt_query_tensor", "rt_query_tensor");
    SceneVkShaderModule::destroy(dev, tmod);
    if (!tensorQueryPipe_) { tensorQueryPipeFailed_ = true; return false; }
    return true;
}

void SceneRayWorld::cleanupQueryPipelines(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    if (tensorQueryPipe_) {
        destroyScenePipeline(dev, tensorQueryPipe_, nullptr);
        tensorQueryPipe_ = VK_NULL_HANDLE;
    }
    if (tensorQueryPipeLayout_) {
        vkDestroyPipelineLayout(dev, tensorQueryPipeLayout_, nullptr);
        tensorQueryPipeLayout_ = VK_NULL_HANDLE;
    }
    if (tensorQuerySetLayout_) {
        vkDestroyDescriptorSetLayout(dev, tensorQuerySetLayout_, nullptr);
        tensorQuerySetLayout_ = VK_NULL_HANDLE;
    }
    if (queryPipe_) {
        destroyScenePipeline(dev, queryPipe_, nullptr);
        queryPipe_ = VK_NULL_HANDLE;
    }
    if (queryPipeLayout_) {
        vkDestroyPipelineLayout(dev, queryPipeLayout_, nullptr);
        queryPipeLayout_ = VK_NULL_HANDLE;
    }
    if (querySetLayout_) {
        vkDestroyDescriptorSetLayout(dev, querySetLayout_, nullptr);
        querySetLayout_ = VK_NULL_HANDLE;
    }
    lastRtBindings_ = {};
    persistentRtReady_ = false;
    primaryVoxelNodeId_ = 0;

    gpu.allocator.destroyBuffer(voxelRegsBuf_);
    voxelRegsCap_ = 0;
    gpu.allocator.destroyBuffer(syncRayBuf_);
    gpu.allocator.destroyBuffer(syncHitDevBuf_);
    gpu.allocator.destroyBuffer(syncHitReadBuf_);
    syncQueryCap_ = 0;
    for (AsyncRaySlot& s : asyncRing_) {
        gpu.allocator.destroyBuffer(s.rayBuf);
        gpu.allocator.destroyBuffer(s.hitDevBuf);
        gpu.allocator.destroyBuffer(s.hitReadBuf);
        s = {};
    }
    queuedAsyncRays_.clear();
}

bool SceneRayWorld::ensurePersistentVoxelRegs(SceneGpu& gpu, VkDeviceSize bytes) {
    if (bytes == 0) return true;
    if (voxelRegsBuf_.isValid() && voxelRegsCap_ >= bytes) return true;
    const VkDeviceSize nextCap = std::max<VkDeviceSize>(bytes, std::max<VkDeviceSize>(voxelRegsCap_ * 2, 1024));
    deferBuffer(gpu, voxelRegsBuf_);
    voxelRegsCap_ = 0;
    if (!gpu.allocator.createBuffer(nextCap, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, voxelRegsBuf_)) {
        return false;
    }
    voxelRegsCap_ = nextCap;
    return true;
}

void SceneRayWorld::updatePersistentRtSet(SceneGpu& gpu, VkBuffer geomBuf, VkDeviceSize geomBytes,
                                          VkBuffer voxelRegsBuf, VkDeviceSize voxelRegsBytes,
                                          const void* voxelPoolPtr, const double eyeWorld[3], uint32_t voxelNodeId) {
    (void)gpu;
    if (!rtSetLayout_ || !tlas_ || !geomBuf) {
        lastRtBindings_ = {};
        persistentRtReady_ = false;
        return;
    }
    const auto* voxelPool = static_cast<const PassVoxelDag::GpuPool*>(voxelPoolPtr);
    lastRtBindings_.tlas = tlas_;
    lastRtBindings_.geomBuf = geomBuf;
    lastRtBindings_.geomBytes = geomBytes;
    lastRtBindings_.voxelRegsBuf = voxelRegsBuf;
    lastRtBindings_.voxelRegsBytes = voxelRegsBytes;
    auto captureBuf = [&](uint32_t idx, const SceneVkBuffer& b) {
        const SceneVkBuffer& use = (voxelPool && b.buffer != VK_NULL_HANDLE && b.size > 0) ? b : dummySsbo_;
        lastRtBindings_.voxelBufs[idx] = {use.buffer, 0, use.size};
    };
    if (voxelPool) {
        captureBuf(0, voxelPool->nodes);
        captureBuf(1, voxelPool->children);
        captureBuf(2, voxelPool->bricks);
        captureBuf(3, voxelPool->attrs);
        captureBuf(4, voxelPool->animClips);
        captureBuf(5, voxelPool->animFrames);
    } else {
        for (uint32_t i = 0; i < 6; ++i) {
            lastRtBindings_.voxelBufs[i] = {dummySsbo_.buffer, 0, dummySsbo_.size};
        }
    }
    lastTlasEye_[0] = eyeWorld[0];
    lastTlasEye_[1] = eyeWorld[1];
    lastTlasEye_[2] = eyeWorld[2];
    primaryVoxelNodeId_ = voxelNodeId;
    persistentRtReady_ = true;
}

VkDescriptorSet SceneRayWorld::allocateQueryRtSet(SceneGpu& gpu) const {
    if (!persistentRtReady_ || !rtSetLayout_ || !lastRtBindings_.tlas || !lastRtBindings_.geomBuf) {
        return VK_NULL_HANDLE;
    }
    VkDescriptorSet rtSet = gpu.device.frameSet(rtSetLayout_);
    if (!rtSet) return VK_NULL_HANDLE;
    SceneVkDescriptorWriter w;
    w.writeAccelerationStructure(0, lastRtBindings_.tlas);
    w.writeBuffer(1, lastRtBindings_.geomBuf, lastRtBindings_.geomBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(2, triBuf_.buffer, triBuf_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeImage(3, atlasImg_.view, gpu.defaults.sampler);
    w.writeBuffer(4, cacheBuf_.buffer, cacheBuf_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(5, lastRtBindings_.voxelRegsBuf, lastRtBindings_.voxelRegsBytes, 0,
                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    for (uint32_t i = 0; i < 6; ++i) {
        w.writeBuffer(6 + i, lastRtBindings_.voxelBufs[i].buffer, lastRtBindings_.voxelBufs[i].range,
                      lastRtBindings_.voxelBufs[i].offset, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    }
    w.updateSet(gpu.device.device(), rtSet);
    return rtSet;
}

uint64_t SceneRayWorld::queueAsyncRays(std::span<const RtRayQueryDesc> rays, uint32_t mask) {
    if (!available_ || rays.empty()) return 0;
    const size_t n = std::min<size_t>(rays.size(), 4096u);
    queuedAsyncRays_.assign(rays.begin(), rays.begin() + static_cast<ptrdiff_t>(n));
    queuedAsyncMask_ = mask;
    queuedAsyncBatchId_ = nextAsyncBatchId_++;
    return queuedAsyncBatchId_;
}

void SceneRayWorld::recordAsyncRays(SceneFrame& frame, VkCommandBuffer cmd, VkDescriptorSet rtSet,
                                    const double eyeWorld[3]) {
    if (queuedAsyncRays_.empty() || !rtSet || !ensureQueryPipeline(frame.gpu)) return;
    const uint32_t count = static_cast<uint32_t>(queuedAsyncRays_.size());
    AsyncRaySlot& slot = asyncRing_[asyncNextSlot_];
    asyncNextSlot_ = (asyncNextSlot_ + 1u) % kAsyncQueryRing;

    if (!ensureRayBuffers(frame.gpu, slot.rayBuf, slot.hitDevBuf, slot.hitReadBuf, slot.capacity, count)) {
        queuedAsyncRays_.clear();
        return;
    }

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(count) * 8u * sizeof(float);
    render::UploadSlice up = frame.gpu.device.frameUpload(bytes, 16);
    if (!up) {
        queuedAsyncRays_.clear();
        return;
    }
    auto* dst = static_cast<float*>(up.mapped);
    for (uint32_t i = 0; i < count; ++i) {
        const RtRayQueryDesc& q = queuedAsyncRays_[i];
        float dx = q.dir[0], dy = q.dir[1], dz = q.dir[2];
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len > 1e-6f) { dx /= len; dy /= len; dz /= len; }
        dst[i * 8 + 0] = static_cast<float>(q.origin[0] - eyeWorld[0]);
        dst[i * 8 + 1] = static_cast<float>(q.origin[1] - eyeWorld[1]);
        dst[i * 8 + 2] = static_cast<float>(q.origin[2] - eyeWorld[2]);
        dst[i * 8 + 3] = q.tmin;
        dst[i * 8 + 4] = dx;
        dst[i * 8 + 5] = dy;
        dst[i * 8 + 6] = dz;
        dst[i * 8 + 7] = q.tmax;
    }

    VkBufferCopy rc{up.offset, 0, bytes};
    vkCmdCopyBuffer(cmd, up.buffer, slot.rayBuf.buffer, 1, &rc);
    render::cmdBufferBarrier(cmd, slot.rayBuf.buffer, 0, bytes,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

    VkDescriptorSet set1 = frame.gpu.device.frameSet(querySetLayout_);
    if (!set1) {
        queuedAsyncRays_.clear();
        return;
    }
    SceneVkDescriptorWriter w;
    w.writeBuffer(0, slot.rayBuf.buffer, bytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(1, slot.hitDevBuf.buffer, bytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.updateSet(frame.gpu.device.device(), set1);

    const VkDescriptorSet sets[2] = {rtSet, set1};
    QueryPush push{count, queuedAsyncMask_, 0, 0};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, queryPipe_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, queryPipeLayout_, 0, 2, sets, 0, nullptr);
    vkCmdPushConstants(cmd, queryPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (count + 63u) / 64u, 1, 1);

    render::cmdBufferBarrier(cmd, slot.hitDevBuf.buffer, 0, bytes,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferCopy hc{0, 0, bytes};
    vkCmdCopyBuffer(cmd, slot.hitDevBuf.buffer, slot.hitReadBuf.buffer, 1, &hc);
    render::cmdBufferBarrier(cmd, slot.hitReadBuf.buffer, 0, bytes,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);

    slot.rays = std::move(queuedAsyncRays_);
    slot.count = count;
    slot.batchId = queuedAsyncBatchId_;
    slot.recorded = true;
    slot.pending = false;
    queuedAsyncRays_.clear();
}

void SceneRayWorld::submitted(uint64_t ticket) {
    for (AsyncRaySlot& s : asyncRing_) {
        if (!s.recorded) continue;
        s.recorded = false;
        s.pending = true;
        s.ticket = ticket;
    }
}

bool SceneRayWorld::pollAsyncRays(SceneVkDevice& device, uint64_t& outBatchId,
                                  std::vector<RtRayQueryHit>& outHits) {
    AsyncRaySlot* best = nullptr;
    for (AsyncRaySlot& s : asyncRing_) {
        if (!s.pending) continue;
        if (!device.context().queue().isComplete(s.ticket)) continue;
        if (!best || s.batchId > best->batchId) best = &s;
    }
    if (!best || best->batchId <= lastPolledBatchId_) return false;

    const auto* raw = static_cast<const float*>(best->hitReadBuf.mappedData);
    outHits.resize(best->count);
    for (uint32_t i = 0; i < best->count; ++i) {
        const float* h = raw + i * 8;
        const RtRayQueryDesc& q = best->rays[i];
        RtRayQueryHit& dst = outHits[i];
        dst = RtRayQueryHit{};
        if (h[0] >= 0.0f) {
            float dx = q.dir[0], dy = q.dir[1], dz = q.dir[2];
            const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (len > 1e-6f) { dx /= len; dy /= len; dz /= len; }
            dst.hit = true;
            dst.distance = h[0];
            dst.point[0] = static_cast<float>(q.origin[0]) + dx * h[0];
            dst.point[1] = static_cast<float>(q.origin[1]) + dy * h[0];
            dst.point[2] = static_cast<float>(q.origin[2]) + dz * h[0];
            dst.normal[0] = h[1];
            dst.normal[1] = h[2];
            dst.normal[2] = h[3];
            dst.nodeId = floatBitsToU32(h[4]);
            dst.transmission = h[5];
            dst.roughness = h[6];
            dst.flags = floatBitsToU32(h[7]);
        }
    }
    outBatchId = best->batchId;
    lastPolledBatchId_ = best->batchId;
    for (AsyncRaySlot& s : asyncRing_) {
        if (s.pending && s.batchId <= lastPolledBatchId_ && device.context().queue().isComplete(s.ticket)) {
            s.pending = false;
        }
    }
    return true;
}

bool SceneRayWorld::raycastBatch(SceneGpu& gpu, const double* origins, const float* dirs,
                                 const float* maxDists, size_t maxDistStride, size_t count,
                                 uint32_t mask, float* outHits9, render::ComputeBuffer* outGpuBuf) {
    if (!hasQueryWorld() || count == 0 || !origins || !dirs || !maxDists || !ensureQueryPipeline(gpu)) return false;
    const uint32_t n = static_cast<uint32_t>(std::min<size_t>(count, 65536u));
    if (!ensureRayBuffers(gpu, syncRayBuf_, syncHitDevBuf_, syncHitReadBuf_, syncQueryCap_, n)) return false;

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(n) * 8u * sizeof(float);
    render::UploadSlice up = gpu.device.frameUpload(bytes, 16);
    if (!up) return false;
    auto* dst = static_cast<float*>(up.mapped);
    for (uint32_t i = 0; i < n; ++i) {
        float dx = dirs[i * 3 + 0], dy = dirs[i * 3 + 1], dz = dirs[i * 3 + 2];
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len > 1e-6f) { dx /= len; dy /= len; dz /= len; }
        const float tmax = maxDists[maxDistStride ? i : 0];
        dst[i * 8 + 0] = static_cast<float>(origins[i * 3 + 0] - lastTlasEye_[0]);
        dst[i * 8 + 1] = static_cast<float>(origins[i * 3 + 1] - lastTlasEye_[1]);
        dst[i * 8 + 2] = static_cast<float>(origins[i * 3 + 2] - lastTlasEye_[2]);
        dst[i * 8 + 3] = 1e-3f;
        dst[i * 8 + 4] = dx;
        dst[i * 8 + 5] = dy;
        dst[i * 8 + 6] = dz;
        dst[i * 8 + 7] = tmax;
    }

    VkCommandBuffer cmd = gpu.device.frames().beginCommands();
    if (cmd == VK_NULL_HANDLE) return false;

    render::cmdBufferBarrier(cmd, syncRayBuf_.buffer, 0, bytes,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkBufferCopy rc{up.offset, 0, bytes};
    vkCmdCopyBuffer(cmd, up.buffer, syncRayBuf_.buffer, 1, &rc);
    render::cmdBufferBarrier(cmd, syncRayBuf_.buffer, 0, bytes,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    render::cmdBufferBarrier(cmd, syncHitDevBuf_.buffer, 0, bytes,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);

    VkDescriptorSet rtSet = allocateQueryRtSet(gpu);
    VkDescriptorSet set1 = gpu.device.frameSet(querySetLayout_);
    if (!rtSet || !set1) {
        gpu.device.frames().submit(cmd);
        return false;
    }
    SceneVkDescriptorWriter w;
    w.writeBuffer(0, syncRayBuf_.buffer, bytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(1, syncHitDevBuf_.buffer, bytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.updateSet(gpu.device.device(), set1);

    const VkDescriptorSet sets[2] = {rtSet, set1};
    QueryPush push{n, mask, 0, 0};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, queryPipe_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, queryPipeLayout_, 0, 2, sets, 0, nullptr);
    vkCmdPushConstants(cmd, queryPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (n + 63u) / 64u, 1, 1);

    render::cmdBufferBarrier(cmd, syncHitDevBuf_.buffer, 0, bytes,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    if (outGpuBuf && outGpuBuf->buffer() != VK_NULL_HANDLE && outGpuBuf->size() >= bytes) {
        VkBufferCopy gc{0, 0, bytes};
        vkCmdCopyBuffer(cmd, syncHitDevBuf_.buffer, outGpuBuf->buffer(), 1, &gc);
        render::cmdBufferBarrier(cmd, outGpuBuf->buffer(), 0, bytes,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
    if (outHits9) {
        VkBufferCopy hc{0, 0, bytes};
        vkCmdCopyBuffer(cmd, syncHitDevBuf_.buffer, syncHitReadBuf_.buffer, 1, &hc);
        render::cmdBufferBarrier(cmd, syncHitReadBuf_.buffer, 0, bytes,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    }

    const uint64_t ticket = gpu.device.frames().submit(cmd);
    if (!outHits9) return ticket != 0;
    if (ticket == 0 || !gpu.device.context().queue().wait(ticket)) return false;

    const auto* raw = static_cast<const float*>(syncHitReadBuf_.mappedData);
    for (uint32_t i = 0; i < n; ++i) {
        const float* h = raw + i * 8;
        float* o9 = outHits9 + i * 9;
        if (h[0] >= 0.0f) {
            float dx = dirs[i * 3 + 0], dy = dirs[i * 3 + 1], dz = dirs[i * 3 + 2];
            const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (len > 1e-6f) { dx /= len; dy /= len; dz /= len; }
            o9[0] = h[0];
            o9[1] = static_cast<float>(origins[i * 3 + 0]) + dx * h[0];
            o9[2] = static_cast<float>(origins[i * 3 + 1]) + dy * h[0];
            o9[3] = static_cast<float>(origins[i * 3 + 2]) + dz * h[0];
            o9[4] = h[1];
            o9[5] = h[2];
            o9[6] = h[3];
            o9[7] = static_cast<float>(floatBitsToU32(h[4]));
            o9[8] = h[5];
        } else {
            o9[0] = -1.0f;
            o9[1] = o9[2] = o9[3] = 0.0f;
            o9[4] = 0.0f; o9[5] = 1.0f; o9[6] = 0.0f;
            o9[7] = 0.0f;
            o9[8] = 0.0f;
        }
    }
    return true;
}

bool SceneRayWorld::raycastTensorGpu(SceneGpu& gpu, const render::ComputeBuffer& originsBuf, uint32_t origCols,
                                     const render::ComputeBuffer& dirsBuf, uint32_t dirCols,
                                     const render::ComputeBuffer* maxDistBuf, float sharedMax, size_t count,
                                     uint32_t mask, bool maskValidW, render::ComputeBuffer& outBuf) {
    if (!hasQueryWorld() || count == 0 || !ensureTensorQueryPipeline(gpu)) return false;
    if (!originsBuf.buffer() || !dirsBuf.buffer() || !outBuf.buffer()) return false;
    if ((origCols != 3u && origCols != 4u) || (dirCols != 3u && dirCols != 4u)) return false;

    const VkDeviceSize origNeed = static_cast<VkDeviceSize>(count) * origCols * sizeof(float);
    const VkDeviceSize dirNeed = static_cast<VkDeviceSize>(count) * dirCols * sizeof(float);
    const VkDeviceSize outNeed = static_cast<VkDeviceSize>(count) * 4u * sizeof(float);
    if (originsBuf.size() < origNeed || dirsBuf.size() < dirNeed || outBuf.size() < outNeed) return false;
    if (maxDistBuf && (!maxDistBuf->buffer() || maxDistBuf->size() < static_cast<VkDeviceSize>(count) * sizeof(float))) {
        return false;
    }

    VkCommandBuffer cmd = gpu.device.frames().beginCommands();
    if (cmd == VK_NULL_HANDLE) return false;

    render::cmdBufferBarrier(cmd, originsBuf.buffer(), 0, originsBuf.size(),
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    render::cmdBufferBarrier(cmd, dirsBuf.buffer(), 0, dirsBuf.size(),
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    if (maxDistBuf) {
        render::cmdBufferBarrier(cmd, maxDistBuf->buffer(), 0, maxDistBuf->size(),
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }

    VkDescriptorSet rtSet = allocateQueryRtSet(gpu);
    VkDescriptorSet set1 = gpu.device.frameSet(tensorQuerySetLayout_);
    if (!rtSet || !set1) {
        gpu.device.frames().submit(cmd);
        return false;
    }
    SceneVkDescriptorWriter w;
    w.writeBuffer(0, originsBuf.buffer(), originsBuf.size(), 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(1, dirsBuf.buffer(), dirsBuf.size(), 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    if (maxDistBuf) {
        w.writeBuffer(2, maxDistBuf->buffer(), maxDistBuf->size(), 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    } else {
        w.writeBuffer(2, dummySsbo_.buffer, dummySsbo_.size, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    }
    w.writeBuffer(3, outBuf.buffer(), outBuf.size(), 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.updateSet(gpu.device.device(), set1);

    const VkDescriptorSet sets[2] = {rtSet, set1};
    TensorQueryPush push{};
    push.count = static_cast<uint32_t>(count);
    push.mask = mask;
    push.origCols = origCols;
    push.dirCols = dirCols;
    push.eyeX = static_cast<float>(lastTlasEye_[0]);
    push.eyeY = static_cast<float>(lastTlasEye_[1]);
    push.eyeZ = static_cast<float>(lastTlasEye_[2]);
    push.sharedMax = sharedMax;
    push.maxStride = maxDistBuf ? 1u : 0u;
    push.maskValidW = maskValidW ? 1u : 0u;
    push.tmin = 1e-3f;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tensorQueryPipe_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, tensorQueryPipeLayout_, 0, 2, sets, 0, nullptr);
    vkCmdPushConstants(cmd, tensorQueryPipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (push.count + 63u) / 64u, 1, 1);

    render::cmdBufferBarrier(cmd, outBuf.buffer(), 0, outBuf.size(),
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);

    const uint64_t ticket = gpu.device.frames().submit(cmd);
    return ticket != 0 && gpu.device.context().queue().wait(ticket);
}

}  // namespace bro::scene::vk
