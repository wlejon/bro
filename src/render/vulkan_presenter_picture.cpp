// VulkanPresenter's picture pass: the viewer's adjustments to the finished
// frame (PictureAdjust). The frame's layers are composited into pictureSrc_
// as they would be onto the target, and that is drawn onto the target
// through present.bk's present_picture_frag. With a neutral picture the
// layers go straight onto the target, as ever.

#include "render/vulkan_presenter.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <algorithm>

namespace bro::render {

namespace {

// present.bk's PicturePush.
struct PicturePush {
    float row[3][4];
    float tone[4];    // brightness, contrast, 1/gamma, sharpen
    float texel[4];   // 1/width, 1/height, PQ target, invert
    float flash[4];   // dim by the flash state's gain (vulkan_presenter_flash.cpp)
    float comfort[4]; // vignette now, centre mark (0/1/2), its size in px, width / height
};

} // namespace

void VulkanPresenter::destroyPictureResources() {
    VkDevice device = context_.device();
    for (auto& [format, pipeline] : picturePipelines_) vkDestroyPipeline(device, pipeline, nullptr);
    picturePipelines_.clear();
    destroyImageNow(pictureSrc_);
    if (picturePipelineLayout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, picturePipelineLayout_, nullptr);
    picturePipelineLayout_ = VK_NULL_HANDLE;
    destroyFlashResources();
}

bool VulkanPresenter::recordPresented(VkCommandBuffer cmd, const PresentFrame& frame, const Target& target,
                                      VkPipelineStageFlags acquireStages, VkImageLayout& targetLayout) {
    const bool timed = beginTiming(cmd);
    const bool pictured = this->pictured();
    const bool ok = pictured ? recordPictured(cmd, frame, target, acquireStages, targetLayout, timed)
                             : recordFrame(cmd, frame, target, acquireStages, targetLayout);
    if (timed && !pictured) markTiming(cmd, 1);
    if (timed && ok) markTiming(cmd, 2);
    return ok;
}

bool VulkanPresenter::recordPictured(VkCommandBuffer cmd, const PresentFrame& frame, const Target& target,
                                     VkPipelineStageFlags acquireStages, VkImageLayout& targetLayout, bool timed) {
    // Straight onto the target, as with a neutral picture.
    auto straight = [&] {
        const bool ok = recordFrame(cmd, frame, target, acquireStages, targetLayout);
        if (timed) markTiming(cmd, 1);
        return ok;
    };
    VkDevice device = context_.device();
    if (picturePipelineLayout_ == VK_NULL_HANDLE) {
        // Set 0 the frame, set 1 the flash state.
        const VkDescriptorSetLayout sets[2] = {blendSetLayout_, blendSetLayout_};
        const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PicturePush)};
        VkPipelineLayoutCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        info.setLayoutCount = 2;
        info.pSetLayouts = sets;
        info.pushConstantRangeCount = 1;
        info.pPushConstantRanges = &push;
        if (vkCreatePipelineLayout(device, &info, nullptr, &picturePipelineLayout_) != VK_SUCCESS) {
            picturePipelineLayout_ = VK_NULL_HANDLE;
            return straight();
        }
    }
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (auto it = picturePipelines_.find(target.format); it != picturePipelines_.end()) {
        pipeline = it->second;
    } else {
        pipeline = createPresentPipeline(target.format, "present_picture_frag", picturePipelineLayout_, false);
        picturePipelines_[target.format] = pipeline;   // (a failure is remembered: no retry each frame)
    }
    constexpr VkImageUsageFlags kUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                         VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (pipeline == VK_NULL_HANDLE || !ensureImage(pictureSrc_, target.width, target.height, target.format, kUsage))
        return straight();

    // The frame as it would be on the target. (The last picture pass read
    // this image: its reads come before these writes.)
    const Target src{pictureSrc_.image, pictureSrc_.view, target.format, target.width, target.height, target.pq};
    VkImageLayout srcLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!recordFrame(cmd, frame, src, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                     srcLayout))
        return false;
    if (timed) markTiming(cmd, 1);

    ImageBarrier toRead;
    toRead.image = src.image;
    toRead.oldLayout = srcLayout;
    toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toRead.srcStages = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    toRead.srcAccess = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    toRead.dstStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    toRead.dstAccess = VK_ACCESS_SHADER_READ_BIT;
    cmdImageBarrier(cmd, toRead);

    // The frame's light measured for flash reduction (or, off, any state to
    // bind). Without it the frame goes on undimmed.
    VkDescriptorSet flashSet = VK_NULL_HANDLE;
    bool flash = picture_.flashRise > 0.0f && recordFlash(cmd, src.view, target.pq, flashSet);
    if (!flash && !flashStateSet(cmd, flashSet)) return false;

    ImageBarrier toTarget;
    toTarget.image = target.image;
    toTarget.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toTarget.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    toTarget.srcStages = acquireStages;
    toTarget.dstStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    toTarget.dstAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    cmdImageBarrier(cmd, toTarget);
    targetLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    BlendDraw draw;
    if (!describeTexture(src.view, blendSampler_, draw)) return false;

    VkRenderingAttachmentInfo color{};
    color.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView = target.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = {{0, 0}, {target.width, target.height}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;

    PicturePush push{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) push.row[r][c] = picture_.color[r * 3 + c];
    push.tone[0] = picture_.brightness;
    push.tone[1] = picture_.contrast;
    push.tone[2] = picture_.gamma > 0.05f ? 1.0f / picture_.gamma : 20.0f;
    push.tone[3] = picture_.sharpen;
    push.texel[0] = 1.0f / static_cast<float>(target.width);
    push.texel[1] = 1.0f / static_cast<float>(target.height);
    push.texel[2] = target.pq ? 1.0f : 0.0f;
    push.texel[3] = picture_.invert ? 1.0f : 0.0f;
    push.flash[0] = flash ? 1.0f : 0.0f;
    if (comfortScene_) {
        const float v = std::clamp(picture_.vignette, 0.0f, 0.9f);
        push.comfort[0] = picture_.vignetteAlways ? v : v * std::clamp(comfortMotion_, 0.0f, 1.0f);
        push.comfort[1] = static_cast<float>(picture_.centerDot);
        push.comfort[2] = std::max(picture_.dotSize, 1.0f);
    }
    push.comfort[3] = static_cast<float>(target.width) / static_cast<float>(std::max(target.height, 1u));

    const VkDescriptorSet sets[2] = {draw.set, flashSet};
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, picturePipelineLayout_, 0, 2, sets, 0, nullptr);
    const VkViewport vp{0.0f, 0.0f, static_cast<float>(target.width), static_cast<float>(target.height), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {target.width, target.height}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdPushConstants(cmd, picturePipelineLayout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    return true;
}

} // namespace bro::render
