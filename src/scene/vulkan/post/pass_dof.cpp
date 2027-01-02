#include "scene/vulkan/post/pass_dof.h"
#include "scene/vulkan/frame/scene_shader_sets.h"

#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_frame_graph.h"
#include "scene/vulkan/frame/scene_fullscreen.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/frame/scene_vk_pipeline.h"
#include "postfx.bk.src.h"
#include "util/log.h"

#include <algorithm>

namespace bro::scene::vk {

namespace {
/// The largest disc's radius, in half-resolution pixels, for a maxBlur of 1.
constexpr float kDiscRadius = 3.0f;
}  // namespace

bool PassDoF::setup(SceneGpu& gpu) {
    device_ = &gpu.device;
    VkDevice dev = gpu.device.device();
    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler_ = gpu.device.sampler(sampler);
    if (!sampler_) return false;

    VkShaderModule vs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, "postfx_vert");
    const auto make = [&](Stage& stage, uint32_t samplers, uint32_t pushBytes, const char* entry, const char* label) {
        stage.set = fullscreen::samplerSetLayout(dev, samplers);
        if (!stage.set) return;
        stage.layout = fullscreen::layout(dev, stage.set, pushBytes);
        VkShaderModule fs = createKernelStageModule(dev, "post/postfx.bk", kBkPostFxSrc, entry);
        stage.pipeline =
            fullscreen::pipeline(dev, stage.layout, vs, fs, SceneTargets::kHdrFormat, label, "postfx_vert", entry);
        SceneVkShaderModule::destroy(dev, fs);
    };
    make(halve_, 2, 6 * sizeof(float), "dof_half_frag", "dof half");
    make(gather_, 1, 4 * sizeof(float), "dof_gather_frag", "dof gather");
    make(composite_, 3, 6 * sizeof(float), "dof_frag", "dof");
    SceneVkShaderModule::destroy(dev, vs);
    return halve_.pipeline && gather_.pipeline && composite_.pipeline;
}

void PassDoF::resize(SceneGpu& gpu, uint32_t width, uint32_t height) {
    const uint32_t w = std::max(1u, width / 2);
    const uint32_t h = std::max(1u, height / 2);
    for (SceneVkImage* img : {&half_, &blur_}) {
        gpu.allocator.destroyImage(*img);
        if (!gpu.allocator.createImage(w, h, SceneTargets::kHdrFormat,
                                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, *img)) {
            LOG_ERROR("PassDoF: Failed creating the %ux%u blur targets", w, h);
        }
    }
}

void PassDoF::cleanup(SceneGpu& gpu) {
    VkDevice dev = gpu.device.device();
    for (SceneVkImage* img : {&half_, &blur_}) gpu.allocator.destroyImage(*img);
    sampler_ = VK_NULL_HANDLE;
    for (Stage* stage : {&halve_, &gather_, &composite_}) {
        gpu.device.defer([dev, p = stage->pipeline, lay = stage->layout, set = stage->set] {
            if (p) destroyScenePipeline(dev, p, nullptr);
            if (lay) vkDestroyPipelineLayout(dev, lay, nullptr);
            if (set) vkDestroyDescriptorSetLayout(dev, set, nullptr);
        });
        *stage = {};
    }
}

bool PassDoF::active(const SceneFrame& frame) const {
    return frame.dof && (!isSetupDone() || (half_.isValid() && blur_.isValid()));
}

void PassDoF::declare(const SceneFrame& frame, PassIO& io) const {
    SceneTargets& t = frame.gpu.targets;
    io.sample(*frame.hdrResult);
    io.sample(t.depthSnapshot);
    io.colorTarget(t.dofHdr);
}

void PassDoF::record(SceneFrame& frame) {
    VkCommandBuffer cmd = frame.cmd;
    SceneTargets& t = frame.gpu.targets;
    SceneVkImage& hdr = *frame.hdrResult;
    // (As wide on the output, however small the render is.)
    const float scale = static_cast<float>(t.width()) / static_cast<float>(std::max(1u, t.outputWidth()));
    const float radius = std::max(1.0f, kDiscRadius * scale * frame.renderer.depthOfFieldMaxBlur());
    const float focus[6] = {frame.renderer.depthOfFieldFocusDistance(), frame.renderer.depthOfFieldFocusRange(),
                            frame.view.nearZ, frame.view.farZ, frame.view.perspective ? 1.0f : 0.0f, radius};

    // hdr, and how far out of focus it is -> half_.
    {
        VkDescriptorSet set = device_->frameSet(halve_.set);
        SceneVkDescriptorWriter writer;
        writer.writeImage(0, hdr.view, sampler_);
        writer.writeImage(1, t.depthSnapshot.view, t.depthSnapshot.sampler);
        writer.updateSet(device_->device(), set);
        SceneFrameGraph::transition(cmd, half_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        fullscreen::draw(*device_, cmd, half_, halve_.pipeline, halve_.layout, set, focus, sizeof(focus));
        SceneFrameGraph::transition(cmd, half_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }

    // The lens's disc -> blur_.
    {
        const float reach[4] = {1.0f / static_cast<float>(half_.width), 1.0f / static_cast<float>(half_.height), radius,
                                0.0f};
        VkDescriptorSet set = device_->frameSet(gather_.set);
        SceneVkDescriptorWriter writer;
        writer.writeImage(0, half_.view, sampler_);
        writer.updateSet(device_->device(), set);
        SceneFrameGraph::transition(cmd, blur_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        fullscreen::draw(*device_, cmd, blur_, gather_.pipeline, gather_.layout, set, reach, sizeof(reach));
        SceneFrameGraph::transition(cmd, blur_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }

    // Sharp and blurred -> dofHdr.
    VkDescriptorSet set = device_->frameSet(composite_.set);
    SceneVkDescriptorWriter writer;
    writer.writeImage(0, hdr.view, sampler_);
    writer.writeImage(1, blur_.view, sampler_);
    writer.writeImage(2, t.depthSnapshot.view, t.depthSnapshot.sampler);
    writer.updateSet(device_->device(), set);
    fullscreen::draw(*device_, cmd, t.dofHdr, composite_.pipeline, composite_.layout, set, focus, sizeof(focus));
    frame.hdrResult = &t.dofHdr;
}

}  // namespace bro::scene::vk
