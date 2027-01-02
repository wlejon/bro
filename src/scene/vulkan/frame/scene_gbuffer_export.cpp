#include "scene/vulkan/frame/scene_gbuffer_export.h"

#include "render/vulkan_compute.h"
#include "render/vulkan_queue.h"
#include "render/vulkan_util.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_frame_graph.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_view_inspect.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "gbuffer_export.bk.src.h"

#include <cstdint>
#include <cstring>

namespace bro::scene::vk {

namespace {

struct alignas(16) GBufferExportPush {
    float invProj[16];
    float camRight[4]; // xyz = relView(0, 0..2), w = eye.x
    float camUp[4];    // xyz = relView(1, 0..2), w = eye.y
    float camFwd[4];   // xyz = relView(2, 0..2), w = eye.z
    uint32_t outDims;
    uint32_t gbufDims;
    uint32_t writeMask;
    uint32_t flags;
};
static_assert(sizeof(GBufferExportPush) == 128, "GBufferExportPush must be exactly 128 bytes");

}  // namespace

bool SceneGBufferExport::setup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();

    SceneVkDescriptorLayoutBuilder b;
    for (uint32_t i = 0; i < 7u; ++i) {
        b.addBinding(i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    }
    for (uint32_t i = 7u; i < 13u; ++i) {
        b.addBinding(i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    }
    setLayout_ = b.build(dev);
    if (!setLayout_) return false;

    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(GBufferExportPush)};
    VkPipelineLayoutCreateInfo plInfo{};
    plInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plInfo.setLayoutCount = 1;
    plInfo.pSetLayouts = &setLayout_;
    plInfo.pushConstantRangeCount = 1;
    plInfo.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev, &plInfo, nullptr, &layout_) != VK_SUCCESS) {
        cleanup(gpu);
        return false;
    }

    VkShaderModule mod = createKernelStageModule(dev, "post/gbuffer_export.bk", kBkGbufferExportSrc, "gbuffer_export_comp");
    pipeline_ = createComputePipeline(dev, mod, layout_, "gbuffer_export", "gbuffer_export_comp");
    SceneVkShaderModule::destroy(dev, mod);
    if (!pipeline_) {
        cleanup(gpu);
        return false;
    }

    if (!gpu.allocator.createBuffer(64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, dummyBuffer_)) {
        cleanup(gpu);
        return false;
    }
    return true;
}

void SceneGBufferExport::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    gpu.allocator.destroyBuffer(dummyBuffer_);
    if (pipeline_ || layout_ || setLayout_) {
        gpu.device.defer([dev, p = pipeline_, lay = layout_, set = setLayout_] {
            if (p) destroyScenePipeline(dev, p, nullptr);
            if (lay) vkDestroyPipelineLayout(dev, lay, nullptr);
            if (set) vkDestroyDescriptorSetLayout(dev, set, nullptr);
        });
        pipeline_ = VK_NULL_HANDLE;
        layout_ = VK_NULL_HANDLE;
        setLayout_ = VK_NULL_HANDLE;
    }
}

bool SceneGBufferExport::exportFrame(SceneGpu& gpu,
                                     const SceneDefaults& defaults,
                                     SceneTargets& targets,
                                     const InspectCamera& cam,
                                     const GBufferExportOutputs& outs,
                                     int& outW,
                                     int& outH,
                                     std::string* err) {
    outW = outH = 0;
    if (!pipeline_ || !setLayout_ || !layout_ || !dummyBuffer_.isValid()) {
        if (err) *err = "G-buffer export pipeline is not initialized";
        return false;
    }
    if (!targets.ldr.isValid() || !targets.hdr.isValid() || !targets.depth.isValid() ||
        !targets.gbuffer[1].isValid() || !targets.gbuffer[2].isValid() ||
        !targets.gbuffer[3].isValid() || !targets.gbuffer[5].isValid()) {
        if (err) *err = "scene targets are not ready";
        return false;
    }

    const uint32_t w = targets.outputWidth();
    const uint32_t h = targets.outputHeight();
    const uint32_t gw = targets.width();
    const uint32_t gh = targets.height();
    if (w == 0 || h == 0 || gw == 0 || gh == 0 || w > 65535u || h > 65535u) {
        if (err) *err = "invalid rendered frame dimensions";
        return false;
    }

    const VkDeviceSize needBytes = static_cast<VkDeviceSize>(w) * static_cast<VkDeviceSize>(h) * 16ull;
    render::ComputeBuffer* const bufs[6] = {
        outs.hdr, outs.ldr, outs.position, outs.normal, outs.albedo, outs.material
    };
    uint32_t writeMask = 0u;
    for (uint32_t i = 0; i < 6u; ++i) {
        if (!bufs[i]) continue;
        if (bufs[i]->buffer() == VK_NULL_HANDLE || bufs[i]->size() < needBytes) {
            if (err) *err = "G-buffer export destination buffer is smaller than frame (" + std::to_string(needBytes) + " B)";
            return false;
        }
        writeMask |= (1u << i);
    }
    if (writeMask == 0u) {
        outW = static_cast<int>(w);
        outH = static_cast<int>(h);
        return true;
    }

    gpu.device.context().compute().flush();

    VkDescriptorSet set = gpu.device.frameSet(setLayout_);
    if (set == VK_NULL_HANDLE) {
        if (err) *err = "failed allocating G-buffer export descriptor set";
        return false;
    }
    SceneVkDescriptorWriter writer;
    writer.writeImage(0, targets.hdr.view, defaults.nearestSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    writer.writeImage(1, targets.ldr.view, defaults.nearestSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    writer.writeImage(2, targets.gbuffer[1].view, defaults.nearestSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    writer.writeImage(3, targets.gbuffer[2].view, defaults.nearestSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    writer.writeImage(4, targets.gbuffer[3].view, defaults.nearestSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    writer.writeImage(5, targets.gbuffer[5].view, defaults.nearestSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    writer.writeImage(6, targets.depth.view, defaults.nearestSampler, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    for (uint32_t i = 0; i < 6u; ++i) {
        if (bufs[i]) {
            writer.writeBuffer(7u + i, bufs[i]->buffer(), needBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        } else {
            writer.writeBuffer(7u + i, dummyBuffer_.buffer, 64, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        }
    }
    writer.updateSet(gpu.device.device(), set);

    VkCommandBuffer cmd = gpu.device.frames().beginCommands();
    if (cmd == VK_NULL_HANDLE) {
        if (err) *err = "failed to begin Vulkan command buffer";
        return false;
    }

    SceneVkImage* const imgs[7] = {
        &targets.hdr, &targets.ldr, &targets.gbuffer[1], &targets.gbuffer[2],
        &targets.gbuffer[3], &targets.gbuffer[5], &targets.depth
    };
    VkImageLayout prevLayouts[7];
    for (int i = 0; i < 7; ++i) {
        prevLayouts[i] = imgs[i]->currentLayout;
        SceneFrameGraph::transition(cmd, *imgs[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    for (uint32_t i = 0; i < 6u; ++i) {
        if (!bufs[i]) continue;
        render::cmdBufferBarrier(cmd, bufs[i]->buffer(), 0, needBytes,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_SHADER_WRITE_BIT);
    }

    GBufferExportPush push{};
    std::memcpy(push.invProj, cam.invProj.data, sizeof(push.invProj));
    push.camRight[0] = cam.relView.at(0, 0);
    push.camRight[1] = cam.relView.at(0, 1);
    push.camRight[2] = cam.relView.at(0, 2);
    push.camRight[3] = static_cast<float>(cam.eye[0]);
    push.camUp[0] = cam.relView.at(1, 0);
    push.camUp[1] = cam.relView.at(1, 1);
    push.camUp[2] = cam.relView.at(1, 2);
    push.camUp[3] = static_cast<float>(cam.eye[1]);
    push.camFwd[0] = cam.relView.at(2, 0);
    push.camFwd[1] = cam.relView.at(2, 1);
    push.camFwd[2] = cam.relView.at(2, 2);
    push.camFwd[3] = static_cast<float>(cam.eye[2]);
    push.outDims = w | (h << 16u);
    push.gbufDims = gw | (gh << 16u);
    push.writeMask = writeMask;
    push.flags = 0u;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (w + 15u) / 16u, (h + 15u) / 16u, 1u);

    for (uint32_t i = 0; i < 6u; ++i) {
        if (!bufs[i]) continue;
        render::cmdBufferBarrier(cmd, bufs[i]->buffer(), 0, needBytes,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_ACCESS_SHADER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                 VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
    }
    for (int i = 0; i < 7; ++i) {
        if (prevLayouts[i] != VK_IMAGE_LAYOUT_UNDEFINED) {
            SceneFrameGraph::transition(cmd, *imgs[i], prevLayouts[i]);
        }
    }

    const uint64_t ticket = gpu.device.frames().submit(cmd);
    if (ticket == 0 || !gpu.device.context().queue().wait(ticket)) {
        if (err) *err = "waiting for GPU G-buffer export dispatch failed";
        return false;
    }

    outW = static_cast<int>(w);
    outH = static_cast<int>(h);
    return true;
}

}  // namespace bro::scene::vk
