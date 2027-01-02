#include "scene/vulkan/lighting/scene_layers.h"

#include "render/vulkan_util.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "util/log.h"
#include "layers_resolve.bk.src.h"
#include "postfx.bk.src.h"

#include <algorithm>
#include <cstring>

namespace bro::scene::vk {

namespace {
// The pool a first use makes, in records (a quarter of the pixels, or
// this), and the most it grows to, in records a pixel.
constexpr uint32_t kMinRecords = 1u << 16;
constexpr uint32_t kMaxRecordsPerPixel = 8;
uint32_t mostRecords(uint32_t width, uint32_t height) {
    const uint64_t pixels = static_cast<uint64_t>(width) * height;
    return std::max(kMinRecords, static_cast<uint32_t>(std::min<uint64_t>(pixels * kMaxRecordsPerPixel, 1u << 26)));
}
}  // namespace

void SceneLayers::prefetch() {
    prefetchKernelStage("lighting/layers_resolve.bk", kBkLayersResolveSrc, "layers_light_frag");
    prefetchKernelStage("lighting/layers_resolve.bk", kBkLayersResolveSrc, "layers_composite_frag");
}

bool SceneLayers::setup(SceneVkDevice& device, SceneVkAllocator& allocator, SceneDefaults& defaults) {
    device_ = &device;
    allocator_ = &allocator;
    defaults_ = &defaults;
    VkDevice dev = device.device();
    const VkDescriptorSetLayout sets[2] = {defaults.cameraLayout, defaults.lightingLayout};
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    push.size = 4 * sizeof(float);
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = 2;
    info.pSetLayouts = sets;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev, &info, nullptr, &layout_) != VK_SUCCESS) return false;
    vs_ = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "postfx_vert");
    lightFs_ = createKernelStageModule(dev, "lighting/layers_resolve.bk", kBkLayersResolveSrc, "layers_light_frag");
    compositeFs_ =
        createKernelStageModule(dev, "lighting/layers_resolve.bk", kBkLayersResolveSrc, "layers_composite_frag");
    if (!vs_ || !lightFs_ || !compositeFs_ ||
        !allocator.createBuffer(kUses * sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                allocator.readbackMemory(), taken_)) {
        return false;
    }
    if (taken_.mappedData) std::memset(taken_.mappedData, 0, kUses * sizeof(uint32_t));
    return true;
}

void SceneLayers::cleanup() {
    if (!device_) return;
    VkDevice dev = device_->device();
    lightPipelines_.destroy(*device_);
    compositePipelines_.destroy(*device_);
    SceneVkShaderModule::destroy(dev, vs_);
    SceneVkShaderModule::destroy(dev, lightFs_);
    SceneVkShaderModule::destroy(dev, compositeFs_);
    vs_ = lightFs_ = compositeFs_ = VK_NULL_HANDLE;
    if (layout_) {
        device_->defer([dev, lay = layout_] { vkDestroyPipelineLayout(dev, lay, nullptr); });
    }
    layout_ = VK_NULL_HANDLE;
    allocator_->destroyBuffer(heads_);
    allocator_->destroyBuffer(nodes_);
    allocator_->destroyBuffer(taken_);
    capacity_ = 0;
}

uint32_t SceneLayers::mostTaken() const {
    if (!taken_.mappedData) return 0;
    uint32_t n[kUses];
    std::memcpy(n, taken_.mappedData, sizeof(n));
    return *std::max_element(n, n + kUses);
}

bool SceneLayers::overflowed() const {
    return capacity_ > 0 && mostTaken() > capacity_ && capacity_ < mostRecords(width_, height_);
}

bool SceneLayers::ensure(uint32_t width, uint32_t height, uint32_t records) {
    const uint64_t pixels = static_cast<uint64_t>(width) * height;
    width_ = width;
    height_ = height;
    // (Kept at the largest use: with temporal upsampling the overlay's is
    // larger than the blended surfaces', every frame.)
    const VkDeviceSize bytes = (pixels + 1) * sizeof(uint32_t);
    if (!heads_.isValid() || heads_.size < bytes || heads_.size > 4 * bytes) {
        allocator_->destroyBuffer(heads_);   // (deferred past the frames in flight)
        if (!allocator_->createBuffer(bytes,
                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, heads_)) {
            LOG_ERROR("SceneLayers: Failed creating the %ux%u layer heads", width, height);
            return false;
        }
    }
    if (records > capacity_ || !nodes_.isValid()) {
        allocator_->destroyBuffer(nodes_);
        if (!allocator_->createBuffer(static_cast<VkDeviceSize>(records) * kRecordWords * sizeof(uint32_t),
                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                      nodes_)) {
            LOG_ERROR("SceneLayers: Failed creating a pool of %u layer records", records);
            capacity_ = 0;
            return false;
        }
        capacity_ = records;
    }
    return true;
}

bool SceneLayers::begin(VkCommandBuffer cmd, uint32_t width, uint32_t height) {
    if (!layout_ || width == 0 || height == 0) return false;
    const uint64_t pixels = static_cast<uint64_t>(width) * height;
    const uint32_t most = mostRecords(width, height);
    uint32_t want = std::max(capacity_, std::max(kMinRecords, static_cast<uint32_t>(pixels / 4)));
    // Grown past what an earlier use took (its overflow dropped records).
    const uint32_t taken = mostTaken();
    while (want < taken && want < most) want *= 2;
    want = std::min(want, most);
    if (taken > most && !toldFull_) {
        toldFull_ = true;
        LOG_WARN("SceneLayers: %u blended fragments at %ux%u, room for %u: the last of them are left out", taken,
                 width, height, most);
    }
    if (!ensure(width, height, want)) return false;

    // (Whatever read the lists last is done with them.)
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    vkCmdFillBuffer(cmd, heads_.buffer, 0, pixels * sizeof(uint32_t), 0xffffffffu);
    vkCmdFillBuffer(cmd, heads_.buffer, pixels * sizeof(uint32_t), sizeof(uint32_t), 0u);
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    return true;
}

VkDescriptorSet SceneLayers::cameraSet(const void* cameraUniforms, size_t size, VkImageView color,
                                       VkImageView depth) {
    const VkDescriptorBufferInfo cam = device_->frameUniform(cameraUniforms, size);
    VkDescriptorSet set = device_->frameSet(defaults_->cameraLayout);
    if (set == VK_NULL_HANDLE) return set;
    SceneVkDescriptorWriter w;
    w.writeBuffer(0, cam.buffer, cam.range, cam.offset);
    w.writeImage(1, color ? color : defaults_->black.view, defaults_->sampler);
    w.writeImage(2, depth ? depth : defaults_->black.view, defaults_->nearestSampler);
    // (This use's words alone: the shader finds the count at the last of them.)
    w.writeBuffer(3, heads_.buffer, (static_cast<VkDeviceSize>(width_) * height_ + 1) * sizeof(uint32_t), 0,
                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(4, nodes_.buffer, VK_WHOLE_SIZE, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.updateSet(device_->device(), set);
    return set;
}

void SceneLayers::beginDraws(VkCommandBuffer cmd) {
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea = {{0, 0}, {width_, height_}};
    info.layerCount = 1;
    device_->cmdBeginRendering(cmd, &info);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {width_, height_}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

void SceneLayers::endDraws(VkCommandBuffer cmd) {
    device_->cmdEndRendering(cmd);
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT);
    // The records taken (the pool's size next time; past it, dropped).
    const VkBufferCopy copy{static_cast<VkDeviceSize>(width_) * height_ * sizeof(uint32_t),
                            (use_++ % kUses) * sizeof(uint32_t), sizeof(uint32_t)};
    vkCmdCopyBuffer(cmd, heads_.buffer, taken_.buffer, 1, &copy);
}

void SceneLayers::light(VkCommandBuffer cmd, VkDescriptorSet cameraSet,
                        std::span<const VkDescriptorSet> lightingSets) {
    const TargetFormat none = drawTarget();
    VkPipeline pipeline = lightPipelines_.get(0, none, [&] {
        SceneVkPipelineBuilder b;
        b.setLabel("layers light")
         .setShaderStages(vs_, lightFs_, "postfx_vert", "layers_light_frag")
         .setCullMode(VK_CULL_MODE_NONE)
         .setTarget(none)
         .disableBlending(0)
         .disableDepthTest();
        return b.build(device_->device(), layout_);
    });
    if (!pipeline || lightingSets.empty()) return;
    beginDraws(cmd);
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &cameraSet, 0, nullptr);
    for (size_t slot = 0; slot < lightingSets.size(); ++slot) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 1, 1, &lightingSets[slot], 0, nullptr);
        const float push[4] = {static_cast<float>(slot), 0.0f, 0.0f, 0.0f};
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    device_->cmdEndRendering(cmd);
    render::cmdMemoryBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
}

void SceneLayers::composite(VkCommandBuffer cmd, const TargetFormat& target, VkDescriptorSet cameraSet) {
    VkPipeline pipeline = compositePipelines_.get(0, target, [&] {
        SceneVkPipelineBuilder b;
        b.setLabel("layers composite")
         .setShaderStages(vs_, compositeFs_, "postfx_vert", "layers_composite_frag")
         .setCullMode(VK_CULL_MODE_NONE)
         .setTarget(target)
         .enableAlphaBlending(target.colorCount)
         .disableDepthTest();
        return b.build(device_->device(), layout_);
    });
    if (!pipeline) return;
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &cameraSet, 0, nullptr);
    const float push[4] = {};
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

void SceneLayers::over(VkCommandBuffer cmd, SceneVkImage& image, const void* cameraUniforms, size_t size,
                       VkImageView color, VkImageView depth, std::span<const VkDescriptorSet> lightingSets,
                       const std::function<void(VkDescriptorSet)>& draws) {
    if (!begin(cmd, image.width, image.height)) return;
    VkDescriptorSet set = cameraSet(cameraUniforms, size, color, depth);
    if (set == VK_NULL_HANDLE) return;
    beginDraws(cmd);
    draws(set);
    endDraws(cmd);
    light(cmd, set, lightingSets);

    VkRenderingAttachmentInfo colorAtt{};
    colorAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    colorAtt.imageView = image.view;
    colorAtt.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorAtt.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    colorAtt.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea = {{0, 0}, {image.width, image.height}};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &colorAtt;
    device_->cmdBeginRendering(cmd, &info);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(image.width), static_cast<float>(image.height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {image.width, image.height}};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    composite(cmd, TargetFormat::colorOnly(image.format), set);
    device_->cmdEndRendering(cmd);
}

}  // namespace bro::scene::vk
