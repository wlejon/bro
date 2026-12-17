// VulkanPresenter's flash reduction (PictureAdjust::flashRise): before the
// picture pass draws the frame, present.bk's present_flash_frag measures its
// mean relative luminance into a 1x1 state, against the last frame's: the
// mean may fall at once but rise only so fast, and the state's gain is what
// brings this frame down to that. The picture pass multiplies the frame's
// light by it. A white flash, a strobe or lightning across the screen comes
// out dim; motion and a still page are untouched (their mean barely moves).

#include "render/vulkan_presenter.h"
#include "render/vulkan_util.h"
#include "util/log.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace bro::render {

namespace {

constexpr VkFormat kStateFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

// present.bk's FlashPush.
struct FlashPush {
    float rise;
    float primed;
    float pq;
    float pad;
};

double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// An IEEE half, read back from the state, as a float.
float halfBits(uint16_t h) {
    const int exp = (h >> 10) & 0x1F;
    const float mant = static_cast<float>(h & 0x3FF);
    const float v = exp == 0 ? std::ldexp(mant, -24) : exp == 31 ? 65504.0f : std::ldexp(1024.0f + mant, exp - 25);
    return (h & 0x8000) ? -v : v;
}

} // namespace

void VulkanPresenter::destroyFlashResources() {
    VkDevice device = context_.device();
    if (flashPipeline_ != VK_NULL_HANDLE) vkDestroyPipeline(device, flashPipeline_, nullptr);
    flashPipeline_ = VK_NULL_HANDLE;
    flashPipelineTried_ = false;
    if (flashPipelineLayout_ != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, flashPipelineLayout_, nullptr);
    flashPipelineLayout_ = VK_NULL_HANDLE;
    for (auto& s : flashState_) destroyImageNow(s);
    flashPrimed_ = false;
    if (flashReadBuffer_ != VK_NULL_HANDLE) context_.destroyBuffer(flashReadBuffer_, flashReadAllocId_);
    flashReadBuffer_ = VK_NULL_HANDLE;
    flashReadAllocId_ = 0;
    flashReadMapped_ = nullptr;
    flashReadTicket_[0] = flashReadTicket_[1] = 0;
    flashReadSerial_[0] = flashReadSerial_[1] = 0;
    flashPendingSlot_ = -1;
    flashDimmed_ = false;
    flashSeen_ = flashOwed_ = flashSerial_;
}

// The frame just recorded was submitted as `ticket` (0: it was not, and its
// measure is never written).
void VulkanPresenter::submittedFlash(uint64_t ticket) {
    if (flashPendingSlot_ < 0) return;
    if (ticket == 0) flashReadSerial_[flashPendingSlot_] = 0;
    flashReadTicket_[flashPendingSlot_] = ticket;
    flashPendingSlot_ = -1;
}

bool VulkanPresenter::flashSettling() {
    if (picture_.flashRise <= 0.0f || flashReadMapped_ == nullptr) return false;
    for (int s = 0; s < 2; ++s) {
        if (flashReadSerial_[s] <= flashSeen_ || flashReadTicket_[s] == 0) continue;
        if (!context_.queue().isComplete(flashReadTicket_[s])) continue;
        const auto* h = reinterpret_cast<const uint16_t*>(static_cast<const char*>(flashReadMapped_) + s * 8);
        flashSeen_ = flashReadSerial_[s];
        flashDimmed_ = halfBits(h[1]) < 0.998f;   // the gain the frame was shown at
    }
    // Only while presents go on: a window that stops presenting (hidden)
    // is not kept from going idle.
    if (nowMs() - flashLastMs_ > 1000.0) return false;
    return flashDimmed_ || flashOwed_ > flashSeen_;
}

// Both states made and shader-readable (their first frame unprimed).
bool VulkanPresenter::ensureFlashState(VkCommandBuffer cmd) {
    if (flashState_[0].image != VK_NULL_HANDLE && flashState_[1].image != VK_NULL_HANDLE) return true;
    constexpr VkImageUsageFlags kUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    for (auto& s : flashState_) {
        if (!ensureImage(s, 1, 1, kStateFormat, kUsage)) return false;
        ImageBarrier b;
        b.image = s.image;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcStages = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        b.dstStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        b.dstAccess = VK_ACCESS_SHADER_READ_BIT;
        cmdImageBarrier(cmd, b);
    }
    flashPrimed_ = false;
    return true;
}

bool VulkanPresenter::flashStateSet(VkCommandBuffer cmd, VkDescriptorSet& stateSet) {
    if (!ensureFlashState(cmd)) return false;
    flashPrimed_ = false;   // turned on again, it starts from the frame it sees
    BlendDraw d;
    if (!describeTexture(flashState_[flashIndex_].view, blendSampler_, d)) return false;
    stateSet = d.set;
    return true;
}

bool VulkanPresenter::recordFlash(VkCommandBuffer cmd, VkImageView frame, bool pq, VkDescriptorSet& stateSet) {
    if (!ensureFlashState(cmd)) return false;
    VkDevice device = context_.device();
    if (flashPipelineLayout_ == VK_NULL_HANDLE) {
        const VkDescriptorSetLayout sets[2] = {blendSetLayout_, blendSetLayout_};
        const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(FlashPush)};
        VkPipelineLayoutCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        info.setLayoutCount = 2;
        info.pSetLayouts = sets;
        info.pushConstantRangeCount = 1;
        info.pPushConstantRanges = &push;
        if (vkCreatePipelineLayout(device, &info, nullptr, &flashPipelineLayout_) != VK_SUCCESS) {
            flashPipelineLayout_ = VK_NULL_HANDLE;
            return false;
        }
    }
    if (!flashPipelineTried_) {
        flashPipelineTried_ = true;   // (a failure is remembered: no retry each frame)
        flashPipeline_ = createPresentPipeline(kStateFormat, "present_flash_frag", flashPipelineLayout_, false);
    }
    if (flashPipeline_ == VK_NULL_HANDLE) return false;

    const int last = flashIndex_, next = 1 - flashIndex_;
    BlendDraw frameSet, lastSet;
    if (!describeTexture(frame, blendSampler_, frameSet) ||
        !describeTexture(flashState_[last].view, blendSampler_, lastSet))
        return false;

    // The state two frames back is written over: its reads came before.
    ImageBarrier toWrite;
    toWrite.image = flashState_[next].image;
    toWrite.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    toWrite.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    toWrite.srcStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    toWrite.dstStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    toWrite.dstAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    cmdImageBarrier(cmd, toWrite);

    // How far the mean may rise: the rate times the time since the last
    // frame, that time at most a 30 Hz frame's (a frame after a pause is not
    // let through whole), and a tenth of white at any rate: under the change
    // WCAG counts toward a flash (10 % of relative luminance), so a box that
    // turns a brighter colour is not dimmed for the frames a fast present
    // rate gives it, while a screen turning white still comes up in steps.
    const double now = nowMs();
    const double dt = flashPrimed_ ? std::clamp(now - flashLastMs_, 0.0, 1000.0 / 30.0) / 1000.0 : 0.0;
    flashLastMs_ = now;
    const double rise = std::max(picture_.flashRise * dt, 0.1);
    FlashPush push{static_cast<float>(rise), flashPrimed_ ? 1.0f : 0.0f, pq ? 1.0f : 0.0f, 0.0f};

    VkRenderingAttachmentInfo color{};
    color.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color.imageView = flashState_[next].view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = {{0, 0}, {1, 1}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    const VkDescriptorSet sets[2] = {frameSet.set, lastSet.set};
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, flashPipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, flashPipelineLayout_, 0, 2, sets, 0, nullptr);
    const VkViewport vp{0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {1, 1}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdPushConstants(cmd, flashPipelineLayout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);

    ImageBarrier toRead;
    toRead.image = flashState_[next].image;
    toRead.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    toRead.srcStages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    toRead.srcAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    // The measure copied out for flashSettling (8 bytes a slot, read once
    // its submission has run).
    if (flashReadBuffer_ == VK_NULL_HANDLE &&
        !context_.createBuffer(16, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                               flashReadBuffer_, flashReadMemory_, flashReadOffset_, flashReadAllocId_,
                               flashReadMapped_)) {
        flashReadBuffer_ = VK_NULL_HANDLE;
        flashReadMapped_ = nullptr;
    }
    if (flashReadBuffer_ != VK_NULL_HANDLE && flashReadMapped_ != nullptr) {
        ImageBarrier toCopy = toRead;
        toCopy.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toCopy.dstStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
        toCopy.dstAccess = VK_ACCESS_TRANSFER_READ_BIT;
        cmdImageBarrier(cmd, toCopy);
        VkBufferImageCopy region{};
        region.bufferOffset = static_cast<VkDeviceSize>(next) * 8;
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {1, 1, 1};
        vkCmdCopyImageToBuffer(cmd, flashState_[next].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, flashReadBuffer_,
                               1, &region);
        VkBufferMemoryBarrier toHost{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        toHost.srcQueueFamilyIndex = toHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toHost.buffer = flashReadBuffer_;
        toHost.offset = region.bufferOffset;
        toHost.size = 8;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1,
                             &toHost, 0, nullptr);
        toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        toRead.srcStages = VK_PIPELINE_STAGE_TRANSFER_BIT;
        toRead.srcAccess = 0;
        flashReadSerial_[next] = ++flashSerial_;
        flashReadTicket_[next] = 0;
        flashPendingSlot_ = next;
    }
    toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    toRead.dstStages = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    toRead.dstAccess = VK_ACCESS_SHADER_READ_BIT;
    cmdImageBarrier(cmd, toRead);

    flashIndex_ = next;
    flashPrimed_ = true;
    BlendDraw d;
    if (!describeTexture(flashState_[next].view, blendSampler_, d)) return false;
    stateSet = d.set;
    return true;
}

} // namespace bro::render
