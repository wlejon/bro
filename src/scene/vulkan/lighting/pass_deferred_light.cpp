#include "scene/vulkan/lighting/pass_deferred_light.h"

#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "scene/vulkan/lighting/scene_bounce.h"
#include "scene/vulkan/post/pass_ssao.h"
#include "scene/vulkan/rt/pass_rt_gi.h"
#include "scene/vulkan/rt/pass_rt_reflections.h"
#include "scene/vulkan/rt/scene_ray_world.h"
#include "scene/vulkan/shadow/pass_shadow_history.h"
#include "scene/vulkan/shadow/scene_shadow_pages.h"
#include "deferred.bk.src.h"
#include "deferred_rt.bk.src.h"
#include "postfx.bk.src.h"

#include <vector>

namespace bro::scene::vk {

namespace {
// Set 2: the G-buffer (0-5), the depth (6), the SSAO visibility (7), the
// light the surfaces send of their own, for the bounce light (8: the frame's),
// and the single-sample depth the contact shadows march over (9).
constexpr uint32_t kDepthBinding = SceneTargets::kGBufferLit;
constexpr uint32_t kAoBinding = kDepthBinding + 1;
constexpr uint32_t kOwnBinding = kAoBinding + 1;
constexpr uint32_t kContactBinding = kOwnBinding + 1;
// The still shadow's history (PassShadowHistory; the frame's): last render's,
// this render's, its block.
constexpr uint32_t kShadowsLastBinding = kContactBinding + 1;
constexpr uint32_t kShadowsNowBinding = kShadowsLastBinding + 1;
constexpr uint32_t kShadowsBlockBinding = kShadowsNowBinding + 1;
constexpr const char* kRtFile = "lighting/deferred_rt.bk";
}  // namespace

void SceneDeferredLight::prefetch(bool rayQuery) {
    // (The ray-query lighting first: it alone takes seconds.)
    if (rayQuery) prefetchKernelStage(kRtFile, kBkDeferredRtSrc, "deferred_rt_inject_frag");
    prefetchKernelStage("lighting/deferred.bk", kBkDeferredSrc, "deferred_inject_frag");
    prefetchKernelStage("lighting/deferred.bk", kBkDeferredSrc, "deferred_frag");
    prefetchKernelStage("post/postfx.bk", kBkPostFxSrc, "postfx_vert");
}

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

    if (device.context().hasRayQuery()) {
        SceneVkDescriptorLayoutBuilder rtb;
        rtb.addBinding(0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
        rtb.addBinding(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
        rtb.addBinding(2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
        rtSetLayout_ = rtb.build(dev);
        if (rtSetLayout_) {
            const VkDescriptorSetLayout rtSets[4] = {defaults.cameraLayout, defaults.lightingLayout,
                                                     setLayout_, rtSetLayout_};
            VkPipelineLayoutCreateInfo rtInfo = info;
            rtInfo.setLayoutCount = 4;
            rtInfo.pSetLayouts = rtSets;
            if (vkCreatePipelineLayout(dev, &rtInfo, nullptr, &rtLayout_) != VK_SUCCESS) {
                vkDestroyDescriptorSetLayout(dev, rtSetLayout_, nullptr);
                rtSetLayout_ = VK_NULL_HANDLE;
            }
        }
    }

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
    SceneVkShaderModule::destroy(dev, fsRtInject_);
    SceneVkShaderModule::destroy(dev, fsRtMs_);
    vs_ = fs_ = fsMs_ = fsInject_ = fsRtInject_ = fsRtMs_ = VK_NULL_HANDLE;
    if (rtLayout_ || rtSetLayout_ || layout_ || setLayout_) {
        device.defer([dev, rLay = rtLayout_, rSet = rtSetLayout_, lay = layout_, set = setLayout_] {
            if (rLay) vkDestroyPipelineLayout(dev, rLay, nullptr);
            if (rSet) vkDestroyDescriptorSetLayout(dev, rSet, nullptr);
            if (lay) vkDestroyPipelineLayout(dev, lay, nullptr);
            if (set) vkDestroyDescriptorSetLayout(dev, set, nullptr);
        });
    }
    rtLayout_ = layout_ = VK_NULL_HANDLE;
    rtSetLayout_ = setLayout_ = VK_NULL_HANDLE;
}

VkShaderModule SceneDeferredLight::rtStage(bool ms) {
    VkShaderModule& fs = ms ? fsRtMs_ : fsRtInject_;
    if (fs) return fs;
    const char* entry = ms ? "deferred_rt_ms_frag" : "deferred_rt_inject_frag";
    if (pipeline_async::async() && !kernelStageReady(kRtFile, kBkDeferredRtSrc, entry)) {
        pipeline_async::noteSkip();
        return VK_NULL_HANDLE;
    }
    fs = createKernelStageModule(device_->device(), kRtFile, kBkDeferredRtSrc, entry);
    return fs;
}

void SceneDeferredLight::record(VkCommandBuffer cmd, const TargetFormat& target, const Inputs& in) {
    if (in.lightingSets.empty()) return;
    const bool ms = in.multisampled;
    const bool inject = in.own != VK_NULL_HANDLE;
    if (ms && !inject) return;
    // The ray-query lighting where its stage and pipeline are in, else the
    // screen-space lighting while they build.
    const auto pipelineFor = [&](bool rt) -> VkPipeline {
        const char* entry = rt ? (ms ? "deferred_rt_ms_frag" : "deferred_rt_inject_frag")
                               : (ms ? "deferred_ms_frag" : inject ? "deferred_inject_frag" : "deferred_frag");
        VkShaderModule fs = VK_NULL_HANDLE;
        if (rt) {
            fs = rtStage(ms);
        } else {
            VkShaderModule& own = ms ? fsMs_ : inject ? fsInject_ : fs_;
            if (!own) own = createKernelStageModule(device_->device(), "lighting/deferred.bk", kBkDeferredSrc, entry);
            fs = own;
        }
        if (!fs) return VK_NULL_HANDLE;
        const uint32_t variant = rt ? (ms ? 4u : 3u) : (ms ? 1u : inject ? 2u : 0u);
        return pipelines_.get(variant, target, [&] {
            SceneVkPipelineBuilder b;
            b.setLabel(rt ? "deferred light rt" : "deferred light")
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
            return b.build(device_->device(), rt ? rtLayout_ : layout_);
        });
    };
    bool useRt = inject && in.tlas != VK_NULL_HANDLE && rtLayout_ != VK_NULL_HANDLE;
    VkPipeline pipeline = useRt ? pipelineFor(true) : VK_NULL_HANDLE;
    if (!pipeline) {
        useRt = false;
        pipeline = pipelineFor(false);
    }
    if (!pipeline) return;
    const VkPipelineLayout activeLayout = useRt ? rtLayout_ : layout_;

    VkDescriptorSet set = device_->frameSet(setLayout_);
    if (set == VK_NULL_HANDLE) return;
    SceneVkDescriptorWriter writer;
    for (uint32_t i = 0; i < SceneTargets::kGBufferLit; ++i) {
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

    VkDescriptorSet rtSet = VK_NULL_HANDLE;
    if (useRt) {
        rtSet = device_->frameSet(rtSetLayout_);
        if (rtSet == VK_NULL_HANDLE) return;
        SceneVkDescriptorWriter rw;
        rw.writeAccelerationStructure(0, in.tlas);
        rw.writeImage(1, in.rtGi ? in.rtGi : defaults_->black.view, defaults_->nearestSampler,
                      in.rtGi ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        rw.writeImage(2, in.rtSpec ? in.rtSpec : defaults_->black.view, defaults_->nearestSampler,
                      in.rtSpec ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        rw.updateSet(device_->device(), rtSet);
    }

    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeLayout, 0, 1, &in.cameraSet, 0, nullptr);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeLayout, 2, 1, &set, 0, nullptr);
    if (useRt) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeLayout, 3, 1, &rtSet, 0, nullptr);
        const size_t slotCount = in.rtSpec ? 1 : in.lightingSets.size();
        for (size_t slot = 0; slot < slotCount; ++slot) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeLayout, 1, 1,
                                    &in.lightingSets[slot], 0, nullptr);
            const float push[8] = {in.aoIntensity,
                                   in.ao ? 1.0f : 0.0f,
                                   static_cast<float>(slot),
                                   static_cast<float>(target.samples),
                                   contact ? in.contactPixels : 0.0f,
                                   in.rtGi ? in.rtGiScale : 0.0f,
                                   in.rtSpec ? in.rtSpecScale : 0.0f,
                                   0.0f};
            vkCmdPushConstants(cmd, activeLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
        return;
    }
    for (size_t slot = 0; slot < in.lightingSets.size(); ++slot) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, activeLayout, 1, 1, &in.lightingSets[slot], 0,
                                nullptr);
        const float push[8] = {in.aoIntensity, in.ao ? 1.0f : 0.0f, static_cast<float>(slot),
                               static_cast<float>(target.samples), contact ? in.contactPixels : 0.0f,
                               0.0f, 0.0f, 0.0f};
        vkCmdPushConstants(cmd, activeLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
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
    for (uint32_t i = 0; i < SceneTargets::kGBufferLit; ++i) {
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
    if (frame.rtActive && frame.rtSet != VK_NULL_HANDLE && frame.gpu.rt.hasTlas() &&
        frame.renderer.debugView() == 0) {
        in.tlas = frame.gpu.rt.tlas();
        if (rtGi_ && rtGi_->active(frame) && rtGi_->output().isValid()) {
            in.rtGi = rtGi_->output().view;
            in.rtGiScale = frame.renderer.bounceIntensity();
        }
        if (rtRefl_ && rtRefl_->active(frame) && rtRefl_->output().isValid()) {
            in.rtSpec = rtRefl_->output().view;
            in.rtSpecScale = frame.renderer.ssrIntensity();
        }
    }
    frame.gpu.deferred.record(frame.cmd, frame.hdrTarget, in);
}

}  // namespace bro::scene::vk
