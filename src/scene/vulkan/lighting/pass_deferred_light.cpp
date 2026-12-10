#include "scene/vulkan/lighting/pass_deferred_light.h"

#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "scene/vulkan/lighting/scene_bounce.h"
#include "scene/vulkan/post/pass_ssao.h"
#include "scene/vulkan/shadow/pass_shadow_history.h"
#include "scene/vulkan/shadow/scene_shadow_pages.h"
#include "deferred.bk.src.h"
#include "postfx.bk.src.h"

#include <vector>

namespace bro::scene::vk {

namespace {
// Set 2: the G-buffer (0-5), the depth (6), the SSAO visibility (7), the
// light the surfaces send of their own, for the bounce light (8: the frame's),
// and the single-sample depth the contact shadows march over (9).
constexpr uint32_t kDepthBinding = SceneTargets::kGBufferCount;
constexpr uint32_t kAoBinding = kDepthBinding + 1;
constexpr uint32_t kOwnBinding = kAoBinding + 1;
constexpr uint32_t kContactBinding = kOwnBinding + 1;
// The still shadow's history (PassShadowHistory; the frame's): last render's,
// this render's, its block.
constexpr uint32_t kShadowsLastBinding = kContactBinding + 1;
constexpr uint32_t kShadowsNowBinding = kShadowsLastBinding + 1;
constexpr uint32_t kShadowsBlockBinding = kShadowsNowBinding + 1;
}  // namespace

bool SceneDeferredLight::setup(SceneVkDevice& device, SceneDefaults& defaults) {
    device_ = &device;
    defaults_ = &defaults;
    VkDevice dev = device.device();
    SceneVkDescriptorLayoutBuilder builder;
    for (uint32_t b = 0; b <= kAoBinding; ++b) {
        builder.addBinding(b, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    }
    builder.addBinding(kOwnBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(kContactBinding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(kShadowsLastBinding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(kShadowsNowBinding, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(kShadowsBlockBinding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    setLayout_ = builder.build(dev);
    if (!setLayout_) return false;

    const VkDescriptorSetLayout sets[3] = {defaults.cameraLayout, defaults.lightingLayout, setLayout_};
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    push.size = 8 * sizeof(float);
    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = 3;
    info.pSetLayouts = sets;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev, &info, nullptr, &layout_) != VK_SUCCESS) return false;

    vs_ = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "postfx_vert");
    fs_ = createKernelStageModule(dev, "lighting/deferred.bk", kBkDeferredSrc, "deferred_frag");
    return vs_ && fs_;
}

void SceneDeferredLight::cleanup(SceneVkDevice& device) {
    VkDevice dev = device.device();
    pipelines_.destroy(device);
    SceneVkShaderModule::destroy(dev, vs_);
    SceneVkShaderModule::destroy(dev, fs_);
    SceneVkShaderModule::destroy(dev, fsMs_);
    SceneVkShaderModule::destroy(dev, fsInject_);
    vs_ = fs_ = fsMs_ = fsInject_ = VK_NULL_HANDLE;
    if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
}

void SceneDeferredLight::record(VkCommandBuffer cmd, const TargetFormat& target, const Inputs& in) {
    if (in.lightingSets.empty()) return;
    const bool ms = in.multisampled;
    const bool inject = in.own != VK_NULL_HANDLE;
    if (ms && !inject) return;
    const char* entry = ms ? "deferred_ms_frag" : inject ? "deferred_inject_frag" : "deferred_frag";
    VkShaderModule& fs = ms ? fsMs_ : inject ? fsInject_ : fs_;
    if (!fs) {
        fs = createKernelStageModule(device_->device(), "lighting/deferred.bk", kBkDeferredSrc, entry);
        if (!fs) return;
    }
    VkPipeline pipeline = pipelines_.get(ms ? 1 : inject ? 2 : 0, target, [&] {
        SceneVkPipelineBuilder b;
        b.setLabel("deferred light")
         .setShaderStages(vs_, fs, "postfx_vert", entry)
         .setCullMode(VK_CULL_MODE_NONE)
         .setTarget(target)
         .disableBlending(target.colorCount);
        // (Drawn at the far plane: NOT_EQUAL passes only what a surface covers.)
        if (target.depth != VK_FORMAT_UNDEFINED) {
            b.enableDepthTest(false, VK_COMPARE_OP_NOT_EQUAL);
        } else {
            b.disableDepthTest();
        }
        return b.build(device_->device(), layout_);
    });
    if (!pipeline) return;

    VkDescriptorSet set = device_->frameSet(setLayout_);
    if (set == VK_NULL_HANDLE) return;
    SceneVkDescriptorWriter writer;
    for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) {
        writer.writeImage(i, in.gbuffer[i], defaults_->nearestSampler);
    }
    writer.writeImage(kDepthBinding, in.depth, defaults_->nearestSampler,
                      ms ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    writer.writeImage(kAoBinding, in.ao ? in.ao : defaults_->white.view, defaults_->sampler);
    if (inject) {
        writer.writeImage(kOwnBinding, in.own, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL,
                          VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
        writer.writeImage(kShadowsLastBinding, in.shadowsLast, defaults_->nearestSampler);
        writer.writeImage(kShadowsNowBinding, in.shadowsNow, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL,
                          VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
        writer.writeBuffer(kShadowsBlockBinding, in.shadowsBlock.buffer, in.shadowsBlock.range,
                           in.shadowsBlock.offset);
    }
    // (With none, the depth stands in, unread: the march is off.)
    const bool contact = in.contactDepth != VK_NULL_HANDLE && in.contactPixels > 0.0f;
    writer.writeImage(kContactBinding, contact ? in.contactDepth : in.depth, defaults_->nearestSampler,
                      contact || !ms ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                     : VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL);
    writer.updateSet(device_->device(), set);

    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &in.cameraSet, 0, nullptr);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 2, 1, &set, 0, nullptr);
    for (size_t slot = 0; slot < in.lightingSets.size(); ++slot) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 1, 1, &in.lightingSets[slot], 0,
                                nullptr);
        const float push[8] = {in.aoIntensity, in.ao ? 1.0f : 0.0f, static_cast<float>(slot),
                               static_cast<float>(target.samples), contact ? in.contactPixels : 0.0f,
                               0.0f, 0.0f, 0.0f};
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
}

void PassDeferredLight::declare(const SceneFrame& frame, PassIO& io) const {
    SceneTargets& t = frame.gpu.targets;
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.moving);
    io.storage(frame.gpu.bounce.own());
    io.sample(shadows_.last(frame));
    io.storage(shadows_.now(frame));
    if (t.msaa()) {
        for (SceneVkImage& g : t.gbufferMsaa) io.sample(g);
        io.sample(t.depthSnapshot);   // (the contact shadows')
        io.hdr({.readOnlyDepth = true});   // (depthMsaa: attached read-only, sampled)
        return;
    }
    for (SceneVkImage& g : t.gbuffer) io.sample(g);
    io.sample(t.depthSnapshot);
    io.hdr();
}

void PassDeferredLight::record(SceneFrame& frame) {
    SceneTargets& t = frame.gpu.targets;
    const bool ao = frame.ssao && frame.renderer.ssaoIntensity() > 0.0f;
    // Slot 0 with the frame's lighting set, then each probe's with its own.
    std::vector<VkDescriptorSet> sets{frame.lightingSet};
    sets.insert(sets.end(), frame.probeLightingSets.begin(), frame.probeLightingSets.end());
    SceneDeferredLight::Inputs in;
    in.multisampled = t.msaa();
    for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) {
        in.gbuffer[i] = (in.multisampled ? t.gbufferMsaa[i] : t.gbuffer[i]).view;
    }
    in.depth = in.multisampled ? t.depthMsaa.view : t.depthSnapshot.view;
    in.own = frame.gpu.bounce.own().view;
    in.shadowsLast = shadows_.last(frame).view;
    in.shadowsNow = shadows_.now(frame).view;
    in.shadowsBlock = shadows_.block();
    if (!in.shadowsLast || !in.shadowsNow || !in.shadowsBlock.buffer) return;
    in.ao = ao ? ssao_.visibility().view : VK_NULL_HANDLE;
    in.aoIntensity = frame.renderer.ssaoIntensity();
    in.contactDepth = t.depthSnapshot.view;
    in.contactPixels = frame.renderer.contactShadowPixels();
    in.cameraSet = frame.cameraSet;
    in.lightingSets = sets;
    frame.gpu.deferred.record(frame.cmd, frame.hdrTarget, in);
}

}  // namespace bro::scene::vk
