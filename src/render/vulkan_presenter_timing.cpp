// VulkanPresenter's GPU timing: three timestamps around each present's
// recording (its start, the frame's layers on, its end) in a ring of slots,
// read back without waiting once their submission has run. presentTiming()
// gives the newest finished one: what a present costs, and what the picture
// pass adds over drawing the layers straight onto the target.

#include "render/vulkan_presenter.h"

#include <algorithm>
#include <vector>

namespace bro::render {

bool VulkanPresenter::beginTiming(VkCommandBuffer cmd) {
    if (timestampNs_ == 0.0) {
        timestampNs_ = -1.0;
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(context_.physicalDevice(), &props);
        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(context_.physicalDevice(), &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(context_.physicalDevice(), &familyCount, families.data());
        const int family = context_.queueFamilies().graphicsFamily;
        const uint32_t bits =
            family >= 0 && static_cast<uint32_t>(family) < familyCount ? families[family].timestampValidBits : 0u;
        if (bits != 0 && props.limits.timestampPeriod > 0.0f) {
            VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            info.queryCount = kTimingSlots * 3;
            if (vkCreateQueryPool(context_.device(), &info, nullptr, &timingPool_) == VK_SUCCESS) {
                timestampMask_ = bits >= 64 ? ~0ull : ((1ull << bits) - 1);
                timestampNs_ = props.limits.timestampPeriod;
            } else {
                timingPool_ = VK_NULL_HANDLE;
            }
        }
    }
    if (timestampNs_ <= 0.0) return false;

    // The slot this present takes: what it held is read first, or given up
    // (a present 8 back still running is not one to wait for).
    collectTiming();
    timingSlot_ = static_cast<uint32_t>(timingFrame_ % kTimingSlots);
    timingWritten_[timingSlot_] = 0;
    timingTicket_[timingSlot_] = 0;
    vkCmdResetQueryPool(cmd, timingPool_, timingSlot_ * 3, 3);
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timingPool_, timingSlot_ * 3);
    return true;
}

void VulkanPresenter::markTiming(VkCommandBuffer cmd, uint32_t stamp) {
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timingPool_, timingSlot_ * 3 + stamp);
    if (stamp == 2) timingWritten_[timingSlot_] = ++timingFrame_;
}

// The present just recorded was submitted as `ticket` (0: it was not, and
// its slot is given up: its queries were never reset on the queue).
void VulkanPresenter::submittedTiming(uint64_t ticket) {
    if (timingPool_ == VK_NULL_HANDLE || timingWritten_[timingSlot_] == 0 || timingTicket_[timingSlot_] != 0) return;
    if (ticket == 0) timingWritten_[timingSlot_] = 0;
    else timingTicket_[timingSlot_] = ticket;
}

void VulkanPresenter::collectTiming() {
    if (timingPool_ == VK_NULL_HANDLE) return;
    for (uint32_t s = 0; s < kTimingSlots; ++s) {
        if (timingWritten_[s] == 0) continue;
        // Read once its submission has run: before that the reset recorded
        // with it has not happened on the queue, and the queries are not
        // ones to read.
        if (timingTicket_[s] == 0 || !context_.queue().isComplete(timingTicket_[s])) continue;
        uint64_t t[3] = {0, 0, 0};
        if (vkGetQueryPoolResults(context_.device(), timingPool_, s * 3, 3, sizeof(t), t, sizeof(uint64_t),
                                  VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
            continue;
        if (timingWritten_[s] > timingNewest_) {
            timingNewest_ = timingWritten_[s];
            const double ms = timestampNs_ * 1e-6;
            timing_.totalMs = static_cast<double>((t[2] - t[0]) & timestampMask_) * ms;
            timing_.pictureMs = static_cast<double>((t[2] - t[1]) & timestampMask_) * ms;
        }
        timingWritten_[s] = 0;
        timingTicket_[s] = 0;
    }
}

VulkanPresenter::PresentTiming VulkanPresenter::presentTiming() {
    collectTiming();
    return timing_;
}

void VulkanPresenter::destroyTiming() {
    if (timingPool_ != VK_NULL_HANDLE) vkDestroyQueryPool(context_.device(), timingPool_, nullptr);
    timingPool_ = VK_NULL_HANDLE;
    std::fill(std::begin(timingWritten_), std::end(timingWritten_), 0ull);
    std::fill(std::begin(timingTicket_), std::end(timingTicket_), 0ull);
}

} // namespace bro::render
