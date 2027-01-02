#include "scene/vulkan/post/pass_ssr.h"
#include "scene/vulkan/frame/scene_shader_sets.h"

#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "postfx.bk.src.h"

#include <cstring>

namespace bro::scene::vk {

bool PassSSR::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    VkDevice dev = gpu.device.device();
    SceneVkDescriptorLayoutBuilder builder;
    builder.addBinding(0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    builder.addBinding(4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    setLayout_ = builder.build(dev);
    if (!setLayout_) return false;

    VkPipelineLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    info.setLayoutCount = 1;
    info.pSetLayouts = &setLayout_;
    if (vkCreatePipelineLayout(dev, &info, nullptr, &layout_) != VK_SUCCESS) return false;

    vs_ = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "postfx_vert");
    fs_ = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "ssr_frag");
    return vs_ && fs_;
}

void PassSSR::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    pipelines_.destroy(gpu.device);
    SceneVkShaderModule::destroy(dev, vs_);
    SceneVkShaderModule::destroy(dev, fs_);
    vs_ = fs_ = VK_NULL_HANDLE;
    if (layout_ || setLayout_) {
        gpu.device.defer([dev, lay = layout_, set = setLayout_] {
            if (lay) vkDestroyPipelineLayout(dev, lay, nullptr);
            if (set) vkDestroyDescriptorSetLayout(dev, set, nullptr);
        });
    }
    layout_ = VK_NULL_HANDLE;
    setLayout_ = VK_NULL_HANDLE;
}

bool PassSSR::active(const SceneFrame& frame) const {
    return !frame.rtActive && frame.ssr;
}

void PassSSR::declare(const SceneFrame& frame, PassIO& io) const {
    io.sample(frame.gpu.targets.colorSnapshot);
    io.sample(frame.gpu.targets.depthSnapshot);
    io.sample(frame.gpu.targets.gbuffer[2]);   // normal
    io.sample(frame.gpu.targets.gbuffer[3]);   // roughness
    io.hdr();
}

void PassSSR::record(SceneFrame& frame) {
    VkPipeline pipeline = pipelines_.get(0, frame.hdrTarget, [&] {
        SceneVkPipelineBuilder b;
        b.setLabel("ssr")
         .setShaderStages(vs_, fs_, "postfx_vert", "ssr_frag")
         .setCullMode(VK_CULL_MODE_NONE)
         .setTarget(frame.hdrTarget)
         .disableBlending(1)
         .disableDepthTest();
        return b.build(device_->device(), layout_);
    });
    if (!pipeline) return;

    const SceneRenderer& r = frame.renderer;
    Uniforms u{};
    std::memcpy(u.proj, frame.view.proj.data, sizeof(u.proj));
    std::memcpy(u.invProj, frame.view.invProj.data, sizeof(u.invProj));
    u.params1[0] = frame.view.perspective ? 1.0f : 0.0f;
    u.params1[1] = r.ssrMaxDistance();
    u.params1[2] = static_cast<float>(r.ssrSteps());
    u.params1[3] = r.ssrThickness();
    u.params2[0] = r.ssrIntensity();
    u.params2[1] = r.ssrEdgeFade();
    const SceneTargets& t = frame.gpu.targets;
    std::memcpy(u.view, frame.view.view.data, sizeof(u.view));
    u.params3[0] = static_cast<float>(frame.view.frameIndex % 1024u);
    u.params3[1] = frame.temporal ? 1.0f : 0.0f;
    u.params3[2] = static_cast<float>(t.hdr.width);
    u.params3[3] = static_cast<float>(t.hdr.height);
    const VkDescriptorBufferInfo ubo = device_->frameUniform(&u, sizeof(u));

    VkDescriptorSet set = device_->frameSet(setLayout_);
    if (ubo.buffer == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;
    SceneVkDescriptorWriter writer;
    writer.writeImage(0, t.colorSnapshot.view, frame.gpu.defaults.sampler);
    writer.writeImage(1, t.depthSnapshot.view, t.depthSnapshot.sampler);   // nearest: depths never blend
    writer.writeBuffer(2, ubo.buffer, ubo.range, ubo.offset);
    writer.writeImage(3, t.gbuffer[2].view, frame.gpu.defaults.nearestSampler);
    writer.writeImage(4, t.gbuffer[3].view, frame.gpu.defaults.nearestSampler);
    writer.updateSet(device_->device(), set);

    bindScenePipeline(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
    vkCmdDraw(frame.cmd, 3, 1, 0, 0);
}

}  // namespace bro::scene::vk
