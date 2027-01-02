#include "scene/vulkan/post/pass_temporal.h"

#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_frame_graph.h"
#include "scene/vulkan/frame/scene_fullscreen.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_descriptors.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "scene/vulkan/lighting/scene_layers.h"
#include "scene/vulkan/post/pass_postfx.h"
#include "util/log.h"
#include "postfx.bk.src.h"
#include "temporal.bk.src.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene::vk {

namespace {
constexpr VkFormat kHeldFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
/// The most samples' worth a pixel holds: a new one's share settles at about
/// one in as many.
constexpr float kMostHeld = 12.0f;

float halton(uint32_t i, uint32_t base) {
    float f = 1.0f, r = 0.0f;
    for (; i > 0; i /= base) {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(i % base);
    }
    return r;
}
}  // namespace

std::array<float, 2> PassTemporal::jitter(uint32_t index, float scale) {
    const float a = 1.0f / std::clamp(scale, 0.25f, 1.0f);
    const auto points = static_cast<uint32_t>(std::lround(8.0f * a * a));
    const uint32_t i = index % std::max(points, 8u) + 1;
    return {halton(i, 2) - 0.5f, halton(i, 3) - 0.5f};
}

bool PassTemporal::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    VkDevice dev = gpu.device.device();
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter = VK_FILTER_LINEAR;
    info.minFilter = VK_FILTER_LINEAR;
    info.addressModeU = info.addressModeV = info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_ = gpu.device.sampler(info);
    // temporal.bk's: the render, its depth, the history, what it holds, the
    // uniforms, the exposure, the surfaces' own motion, the blended ones'
    // layers.
    SceneVkDescriptorLayoutBuilder b;
    for (uint32_t i : {7u, 8u}) b.addBinding(i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    b.addBinding(6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    for (uint32_t i = 0; i < 4; ++i)
        b.addBinding(i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    b.addBinding(4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    b.addBinding(5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    setLayout_ = b.build(dev);
    if (!sampler_ || !setLayout_) return false;
    layout_ = fullscreen::layout(dev, setLayout_, 0);
    return layout_ != VK_NULL_HANDLE;
}

void PassTemporal::resize(SceneGpu& gpu, uint32_t, uint32_t) {
    for (SceneVkImage* img : {&color_[0], &color_[1], &held_[0], &held_[1]}) gpu.allocator.destroyImage(*img);
    have_ = false;
}

void PassTemporal::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    for (SceneVkImage* img : {&color_[0], &color_[1], &held_[0], &held_[1]}) gpu.allocator.destroyImage(*img);
    gpu.device.defer([dev, p = pipeline_, lay = layout_, set = setLayout_] {
        if (p) destroyScenePipeline(dev, p, nullptr);
        if (lay) vkDestroyPipelineLayout(dev, lay, nullptr);
        if (set) vkDestroyDescriptorSetLayout(dev, set, nullptr);
    });
    pipeline_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
}

bool PassTemporal::active(const SceneFrame& frame) const { return frame.temporal && post_; }

void PassTemporal::declare(const SceneFrame& frame, PassIO& io) const {
    SceneTargets& t = frame.gpu.targets;
    io.sample(*frame.hdrResult);
    io.sample(t.depthSnapshot);
    io.sample(t.gbuffer[SceneTargets::kGBufferMotion]);
}

void PassTemporal::record(SceneFrame& frame) {
    SceneTargets& t = frame.gpu.targets;
    VkDevice dev = device_->device();
    if (!pipeline_) {
        VkShaderModule vs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "postfx_vert");
        VkShaderModule fs = createKernelStageModule(dev, "post/temporal.bk", kBkTemporalSrc, "temporal_frag");
        if (vs && fs) {
            TargetFormat target = TargetFormat::colorOnly(SceneTargets::kHdrFormat);
            target.color[1] = kHeldFormat;
            target.colorCount = 2;
            SceneVkPipelineBuilder b;
            b.setLabel("temporal")
             .setShaderStages(vs, fs, "postfx_vert", "temporal_frag")
             .setCullMode(VK_CULL_MODE_NONE)
             .setTarget(target)
             .disableBlending(2)
             .disableDepthTest();
            pipeline_ = b.build(dev, layout_);
        }
        SceneVkShaderModule::destroy(dev, vs);
        SceneVkShaderModule::destroy(dev, fs);
        if (!pipeline_) return;
    }
    if (!color_[0].isValid()) {
        constexpr VkImageUsageFlags kUse = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                           VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        for (int i = 0; i < 2; ++i) {
            if (!frame.gpu.allocator.createImage(t.outputWidth(), t.outputHeight(), SceneTargets::kHdrFormat, kUse,
                                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, color_[i]) ||
                !frame.gpu.allocator.createImage(t.outputWidth(), t.outputHeight(), kHeldFormat, kUse,
                                                 VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, held_[i])) {
                LOG_ERROR("PassTemporal: Failed creating the %ux%u images", t.outputWidth(), t.outputHeight());
                resize(frame.gpu, 0, 0);
                return;
            }
        }
        have_ = false;
    }

    const SceneView& view = frame.view;
    const bool follows = have_ && view.frameIndex == lastIndex_ + 1;
    const uint32_t prev = current_;
    current_ ^= 1u;
    Uniforms u{};
    const bromath::Mat4 inv = bromath::minverse(view.steadyViewProj);
    std::memcpy(u.invViewProj, inv.data, sizeof(u.invViewProj));
    std::memcpy(u.prevViewProj, prevViewProj_.data, sizeof(u.prevViewProj));
    const bromath::Vec3 delta = view.eye - prevEye_ +
                                bromath::Vec3{static_cast<float>(view.origin[0] - prevOrigin_[0]),
                                              static_cast<float>(view.origin[1] - prevOrigin_[1]),
                                              static_cast<float>(view.origin[2] - prevOrigin_[2])};
    u.eyeDelta[0] = delta.x;
    u.eyeDelta[1] = delta.y;
    u.eyeDelta[2] = delta.z;
    u.eyeDelta[3] = follows ? 1.0f : 0.0f;
    u.frame[0] = static_cast<float>(t.width());
    u.frame[1] = static_cast<float>(t.height());
    u.frame[2] = view.jitter[0];
    u.frame[3] = view.jitter[1];
    u.output[0] = static_cast<float>(t.outputWidth());
    u.output[1] = static_cast<float>(t.outputHeight());
    u.output[2] = kMostHeld;
    const SceneLayers& layers = frame.gpu.layers;
    const bool layered = !frame.lists.translucent.empty() && layers.heads() && layers.nodes();
    u.output[3] = layered ? 1.0f : 0.0f;
    const VkDescriptorBufferInfo ubo = device_->frameUniform(&u, sizeof(u));
    VkDescriptorSet set = device_->frameSet(setLayout_);
    if (ubo.buffer == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;

    SceneVkImage& color = color_[current_];
    SceneVkImage& held = held_[current_];
    VkCommandBuffer cmd = frame.cmd;
    SceneFrameGraph::transition(cmd, color_[prev], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    SceneFrameGraph::transition(cmd, held_[prev], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    SceneFrameGraph::transition(cmd, color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    SceneFrameGraph::transition(cmd, held, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    SceneVkDescriptorWriter w;
    w.writeImage(0, frame.hdrResult->view, sampler_);
    w.writeImage(1, t.depthSnapshot.view, t.depthSnapshot.sampler);
    w.writeImage(2, color_[prev].view, sampler_);
    w.writeImage(3, held_[prev].view, sampler_);
    w.writeBuffer(4, ubo.buffer, ubo.range, ubo.offset);
    w.writeBuffer(5, post_->exposure().state(), SceneExposure::kStateBytes, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeImage(6, t.gbuffer[SceneTargets::kGBufferMotion].view, t.depthSnapshot.sampler);
    // (Without one they are not read, and anything will do.)
    w.writeBuffer(7, layered ? layers.heads() : post_->exposure().state(), VK_WHOLE_SIZE, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.writeBuffer(8, layered ? layers.nodes() : post_->exposure().state(), VK_WHOLE_SIZE, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    w.updateSet(dev, set);

    VkRenderingAttachmentInfo att[2]{};
    for (int i = 0; i < 2; ++i) {
        att[i].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        att[i].imageView = i == 0 ? color.view : held.view;
        att[i].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        att[i].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    }
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea = {{0, 0}, {color.width, color.height}};
    info.layerCount = 1;
    info.colorAttachmentCount = 2;
    info.pColorAttachments = att;
    device_->cmdBeginRendering(cmd, &info);
    const VkViewport vp{0.0f, 0.0f, static_cast<float>(color.width), static_cast<float>(color.height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {color.width, color.height}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    device_->cmdEndRendering(cmd);
    SceneFrameGraph::transition(cmd, color, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    SceneFrameGraph::transition(cmd, held, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    frame.hdrResult = &color;

    have_ = true;
    lastIndex_ = view.frameIndex;
    prevViewProj_ = view.steadyViewProj;
    prevEye_ = view.eye;
    prevOrigin_ = view.origin;
}

}  // namespace bro::scene::vk
