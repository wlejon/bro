#include "scene/vulkan/frame/scene_vk_device.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "render/vulkan_util.h"
#include "scene/vulkan/frame/scene_shader_sets.h"
#include "util/log.h"

#include <algorithm>
#include <cstring>

namespace bro::scene::vk {

SceneVkDevice::SceneVkDevice(render::VulkanContext& context)
    : context_(context)
{
}

SceneVkDevice::~SceneVkDevice() {
    shutdown();
}

bool SceneVkDevice::init() {
    if (initialized_) return true;
    if (!context_.isValid()) {
        LOG_ERROR("SceneVkDevice: VulkanContext is not valid");
        return false;
    }
    VkSamplerCreateInfo samplerInfo{};
    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samplerInfo.magFilter = VK_FILTER_LINEAR;
    samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    samplerInfo.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    samplerInfo.compareEnable = VK_TRUE;
    samplerInfo.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    samplerInfo.minLod = 0.0f;
    samplerInfo.maxLod = 1.0f;
    shadowCompareSampler_ = context_.sampler(samplerInfo);
    if (shadowCompareSampler_ == VK_NULL_HANDLE) {
        LOG_ERROR("SceneVkDevice: Failed to create the shadow comparison sampler");
        return false;
    }
    frameEndHook_ = context_.frames().addFrameEndHook([this] { flushUploads(); });
    shader_sets::noteDeviceQueue(context_.device(), &context_.queue());
    initialized_ = true;
    return true;
}

void SceneVkDevice::shutdown() {
    if (!initialized_) return;
    flushUploads();
    context_.frames().removeFrameEndHook(frameEndHook_);
    frameEndHook_ = 0;
    shader_sets::noteDeviceQueue(context_.device(), nullptr);
    // The samplers are the device's (VulkanContext::sampler) and outlive this.
    shadowCompareSampler_ = VK_NULL_HANDLE;
    initialized_ = false;
}

VkSampler SceneVkDevice::sampler(const VkSamplerCreateInfo& info) {
    return context_.sampler(info);
}

void SceneVkDevice::waitIdle() const {
    if (context_.isValid()) context_.waitIdle();
}

VkCommandBuffer SceneVkDevice::beginFrame() {
    return context_.frames().beginCommands();
}

bool SceneVkDevice::submitFrame(VkCommandBuffer cmd) {
    render::VulkanFrames& frames = context_.frames();
    // Compute work recorded so far (render::VulkanCompute: kernels filling
    // buffers the frame's shaders read) goes first on the graphics queue.
    context_.compute().flush();
    flushUploads();
    uint64_t computeTicket = 0;
    if (computeCmd_ != VK_NULL_HANDLE) {
        // What compute writes is versioned by frame slot, so it never waits
        // for the previous frame's graphics, except for inputs the graphics
        // queue wrote, or when an earlier render this frame still reads this
        // slot's results.
        std::vector<render::SemaphoreWait> waits;
        render::VulkanQueue& graphics = context_.queue();
        uint64_t after = computeAfterTicket_;
        if (computeAfterGraphics_ || lastFrameSerial_ == frames.frameSerial())
            after = std::max(after, graphics.lastSubmittedTicket());
        if (after) waits.push_back({graphics.timeline(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, after});
        computeTicket = frames.submitCompute(computeCmd_, std::move(waits));
        if (computeTicket == 0) LOG_ERROR("SceneVkDevice: Failed to submit the frame's compute");
    }
    if (joined_ && frames.submit(headCmds_) == 0)
        LOG_ERROR("SceneVkDevice: Failed to submit the frame's graphics before its compute join");
    std::vector<render::SemaphoreWait> waits;
    if (computeTicket != 0)
        waits.push_back({computeQueue().timeline(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, computeTicket});
    doneCmds_.push_back(cmd);
    const uint64_t ticket = frames.submit(doneCmds_, std::move(waits));
    computeCmd_ = VK_NULL_HANDLE;
    headCmds_.clear();
    doneCmds_.clear();
    joined_ = false;
    computeAfterGraphics_ = false;
    computeAfterTicket_ = 0;
    lastFrameSerial_ = frames.frameSerial();
    lastComputeTicket_ = computeTicket;
    if (ticket == 0) {
        LOG_ERROR("SceneVkDevice: Failed to submit the frame command buffer");
        return false;
    }
    lastFrameTicket_ = ticket;
    return true;
}

render::VulkanQueue& SceneVkDevice::computeQueue() {
    render::VulkanQueue* async = context_.asyncComputeQueue();
    return async ? *async : context_.queue();
}

VkCommandBuffer SceneVkDevice::computeCommands(VkCommandBuffer frameCmd) {
    if (!asyncCompute()) return frameCmd;
    if (computeCmd_ == VK_NULL_HANDLE) computeCmd_ = context_.frames().beginComputeCommands();
    return computeCmd_ != VK_NULL_HANDLE ? computeCmd_ : frameCmd;
}

VkCommandBuffer SceneVkDevice::joinCompute(VkCommandBuffer cmd) {
    if (computeCmd_ == VK_NULL_HANDLE || joined_) return cmd;
    VkCommandBuffer rest = context_.frames().beginCommands();
    if (rest == VK_NULL_HANDLE) return cmd;
    headCmds_ = std::move(doneCmds_);
    headCmds_.push_back(cmd);
    doneCmds_.clear();
    joined_ = true;
    return rest;
}

VkCommandBuffer SceneVkDevice::cut(VkCommandBuffer cmd, uint32_t lane, VkCommandBuffer& apart) {
    render::VulkanFrames& frames = context_.frames();
    apart = VK_NULL_HANDLE;
    VkCommandBuffer rest = frames.beginCommands();
    if (rest == VK_NULL_HANDLE) return cmd;
    apart = frames.beginCommands(lane);
    doneCmds_.push_back(cmd);
    if (apart != VK_NULL_HANDLE) doneCmds_.push_back(apart);
    return rest;
}

VkCommandBuffer SceneVkDevice::uploadCommands() {
    VkCommandBuffer& upload = uploadCmds_[render::VulkanFrames::lane()];
    if (upload != VK_NULL_HANDLE) return upload;
    upload = context_.frames().beginCommands();
    if (upload == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    // Copies into resources earlier submissions still read or wrote.
    render::cmdMemoryBarrier(upload, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
    return upload;
}

void SceneVkDevice::flushUploads() {
    for (VkCommandBuffer& upload : uploadCmds_) {
        if (upload == VK_NULL_HANDLE) continue;
        // Uploaded data is visible to every later reader.
        render::cmdMemoryBarrier(upload, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_READ_BIT);
        if (context_.frames().submit(upload) == 0) LOG_ERROR("SceneVkDevice: Failed to submit scene uploads");
        upload = VK_NULL_HANDLE;
    }
}

render::UploadSlice SceneVkDevice::frameUpload(VkDeviceSize size, VkDeviceSize alignment) {
    render::UploadSlice slice = context_.frames().allocUpload(size, alignment);
    if (!slice) LOG_ERROR("SceneVkDevice: out of frame upload memory (%llu bytes)",
                          static_cast<unsigned long long>(size));
    return slice;
}

VkDescriptorBufferInfo SceneVkDevice::frameUniform(const void* data, VkDeviceSize size) {
    render::UploadSlice slice = frameUpload(size, context_.deviceProperties().limits.minUniformBufferOffsetAlignment);
    if (!slice) return {};
    std::memcpy(slice.mapped, data, static_cast<size_t>(size));
    return {slice.buffer, slice.offset, size};
}

VkDescriptorBufferInfo SceneVkDevice::frameUniform(const void* data, VkDeviceSize used, VkDeviceSize size) {
    render::UploadSlice slice = frameUpload(size, context_.deviceProperties().limits.minUniformBufferOffsetAlignment);
    if (!slice) return {};
    std::memcpy(slice.mapped, data, static_cast<size_t>(std::min(used, size)));
    return {slice.buffer, slice.offset, size};
}

VkDescriptorBufferInfo SceneVkDevice::frameStorage(const void* data, VkDeviceSize size) {
    const VkDeviceSize align = std::max<VkDeviceSize>(
        16, context_.deviceProperties().limits.minStorageBufferOffsetAlignment);
    render::UploadSlice slice = frameUpload(size, align);
    if (!slice) return {};
    std::memcpy(slice.mapped, data, static_cast<size_t>(size));
    return {slice.buffer, slice.offset, size};
}

VkDescriptorSet SceneVkDevice::frameSet(VkDescriptorSetLayout layout) {
    return context_.frames().allocDescriptorSet(layout);
}

void SceneVkDevice::defer(std::function<void()> destroy) {
    context_.frames().defer(std::move(destroy));
}

void SceneVkDevice::cmdBeginRendering(VkCommandBuffer cmd, const VkRenderingInfo* renderingInfo) const {
    vkCmdBeginRendering(cmd, renderingInfo);
}

void SceneVkDevice::cmdEndRendering(VkCommandBuffer cmd) const {
    vkCmdEndRendering(cmd);
}

} // namespace bro::scene::vk
