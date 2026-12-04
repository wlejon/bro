#include "scene/vulkan/lighting/pass_deferred_light.h"

#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "scene/vulkan/post/pass_ssao.h"
#include "scene/vulkan/shadow/scene_shadow_pages.h"
#include "deferred.bk.src.h"
#include "postfx.bk.src.h"

namespace bro::scene::vk {

namespace {
// Set 2: the G-buffer (0-5), the depth snapshot (6), the SSAO visibility (7).
constexpr uint32_t kDepthBinding = SceneTargets::kGBufferCount;
constexpr uint32_t kAoBinding = kDepthBinding + 1;
}  // namespace

bool PassDeferredLight::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    VkDevice dev = gpu.device.device();
    SceneVkDescriptorLayoutBuilder builder;
    for (uint32_t b = 0; b <= kAoBinding; ++b) {
        builder.addBinding(b, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    }
    setLayout_ = builder.build(dev);
    if (!setLayout_) return false;

    const VkDescriptorSetLayout sets[3] = {gpu.defaults.cameraLayout, gpu.defaults.lightingLayout, setLayout_};
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    push.size = 4 * sizeof(float);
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

void PassDeferredLight::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    pipelines_.destroy(gpu.device);
    SceneVkShaderModule::destroy(dev, vs_);
    SceneVkShaderModule::destroy(dev, fs_);
    vs_ = fs_ = VK_NULL_HANDLE;
    if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
    if (setLayout_) vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
}

void PassDeferredLight::declare(const SceneFrame& frame, PassIO& io) const {
    SceneTargets& t = frame.gpu.targets;
    for (SceneVkImage& g : t.gbuffer) io.sample(g);
    io.sample(t.depthSnapshot);
    io.sample(frame.gpu.shadows.pool);
    io.sample(frame.gpu.shadows.scratch);
    io.hdr();
}

void PassDeferredLight::record(SceneFrame& frame) {
    VkPipeline pipeline = pipelines_.get(0, frame.hdrTarget, [&] {
        // The far plane's depth, so only the samples a surface covers pass.
        SceneVkPipelineBuilder b;
        b.setLabel("deferred light")
         .setShaderStages(vs_, fs_, "postfx_vert", "deferred_frag")
         .setCullMode(VK_CULL_MODE_NONE)
         .setTarget(frame.hdrTarget)
         .disableBlending(frame.hdrTarget.colorCount)
         .enableDepthTest(false, VK_COMPARE_OP_NOT_EQUAL);
        return b.build(device_->device(), layout_);
    });
    if (!pipeline) return;

    VkDescriptorSet set = device_->frameSet(setLayout_);
    if (set == VK_NULL_HANDLE) return;
    SceneTargets& t = frame.gpu.targets;
    const bool ao = frame.ssao && frame.renderer.ssaoIntensity() > 0.0f;
    SceneVkDescriptorWriter writer;
    for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) {
        writer.writeImage(i, t.gbuffer[i].view, frame.gpu.defaults.nearestSampler);
    }
    writer.writeImage(kDepthBinding, t.depthSnapshot.view, frame.gpu.defaults.nearestSampler);
    writer.writeImage(kAoBinding, ao ? ssao_.visibility().view : frame.gpu.defaults.white.view,
                      frame.gpu.defaults.sampler);
    writer.updateSet(device_->device(), set);

    VkCommandBuffer cmd = frame.cmd;
    bindScenePipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &frame.cameraSet, 0, nullptr);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 2, 1, &set, 0, nullptr);
    // Slot 0 with the frame's lighting set, then each probe's with its own.
    const size_t slots = frame.probeLightingSets.size() + 1;
    for (size_t slot = 0; slot < slots; ++slot) {
        const VkDescriptorSet lighting = slot == 0 ? frame.lightingSet : frame.probeLightingSets[slot - 1];
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 1, 1, &lighting, 0, nullptr);
        const float push[4] = {frame.renderer.ssaoIntensity(), ao ? 1.0f : 0.0f, static_cast<float>(slot), 0.0f};
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
}

}  // namespace bro::scene::vk
