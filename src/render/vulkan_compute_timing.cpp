#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

namespace bro::render {

namespace {

constexpr uint32_t kTimedQueries = 4096;
constexpr uint32_t kSpanQueries = 256;
constexpr std::chrono::seconds kStampPatience{1};

enum class Stamps { Read, Wait, Lost };

// The pair of stamps at `query`, whose submission is done. MoltenVK writes them once the driver
// has reported the work, which can be after the timeline says it is complete: Wait until then.
// `since` is when that wait began; past kStampPatience they are Lost, so that a pair that never
// comes does not hold up those behind it.
Stamps readStamps(VkDevice device, VkQueryPool pool, uint32_t query, uint64_t (&stamps)[2],
                  std::chrono::steady_clock::time_point& since) {
    const VkResult r = vkGetQueryPoolResults(device, pool, query, 2, sizeof(stamps), stamps, sizeof(uint64_t),
                                             VK_QUERY_RESULT_64_BIT);
    if (r == VK_SUCCESS) return Stamps::Read;
    if (r != VK_NOT_READY) return Stamps::Lost;
    const auto now = std::chrono::steady_clock::now();
    if (since == std::chrono::steady_clock::time_point{}) since = now;
    return now - since < kStampPatience ? Stamps::Wait : Stamps::Lost;
}

} // namespace

double VulkanCompute::takeBackgroundMs() {
    if (context_) collectBackgroundStamps();
    return std::exchange(backgroundMs_, 0.0);
}

double VulkanCompute::lastBackgroundMs() {
    if (context_) collectBackgroundStamps();
    return lastBackgroundMs_;
}

void VulkanCompute::collectBackgroundStamps() {
    while (!backgroundStamps_.empty() && queueFor(true).isComplete(backgroundStamps_.front().ticket)) {
        uint64_t stamps[2] = {0, 0};
        BackgroundStamp& b = backgroundStamps_.front();
        const Stamps got = readStamps(context_->device(), backgroundPool_, b.query, stamps, b.waitingSince);
        if (got == Stamps::Wait) return;
        if (got == Stamps::Read) {
            lastBackgroundMs_ =
                static_cast<double>((stamps[1] - stamps[0]) & owner_->timestampMask) * owner_->timestampNs * 1e-6;
            backgroundMs_ += lastBackgroundMs_;
        }
        backgroundStamps_.pop_front();
    }
}

bool VulkanCompute::timestamps() {
    if (!context_) return false;
    if (owner_->timestampNs == 0.0) {
        owner_->timestampNs = -1.0;
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(context_->physicalDevice(), &props);
        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(context_->physicalDevice(), &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(context_->physicalDevice(), &familyCount, families.data());
        auto bitsOf = [&](int family) {
            return family >= 0 && static_cast<uint32_t>(family) < familyCount ? families[family].timestampValidBits : 0u;
        };
        uint32_t bits = bitsOf(context_->queueFamilies().graphicsFamily);
        if (async()) bits = std::min(bits, bitsOf(context_->queueFamilies().computeFamily));
        if (bits != 0 && props.limits.timestampPeriod > 0.0f) {
            owner_->timestampMask = bits >= 64 ? ~0ull : ((1ull << bits) - 1);
            owner_->timestampNs = props.limits.timestampPeriod;
        }
    }
    return owner_->timestampNs > 0.0;
}

std::shared_ptr<ComputeSpan> VulkanCompute::beginSpan() {
    if (!timestamps()) return nullptr;
    if (owner_->spanPool == VK_NULL_HANDLE) {
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = kSpanQueries;
        if (vkCreateQueryPool(context_->device(), &info, nullptr, &owner_->spanPool) != VK_SUCCESS) {
            owner_->spanPool = VK_NULL_HANDLE;
            owner_->timestampNs = -1.0;
            return nullptr;
        }
        for (uint32_t q = kSpanQueries; q >= 2; q -= 2) owner_->freeSpans.push_back(q - 2);
    }
    if (owner_->freeSpans.empty()) return nullptr;
    std::shared_ptr<ComputeSpan> span(new ComputeSpan());
    span->owner_ = owner_;
    span->query_ = owner_->freeSpans.back();
    span->background_ = recordingBackground();
    span->frame_ = context_->frames().frameSerial();
    owner_->freeSpans.pop_back();
    VkCommandBuffer cmd = commands({});
    if (cmd == VK_NULL_HANDLE) {
        owner_->freeSpans.push_back(span->query_);
        span->owner_.reset();
        return nullptr;
    }
    vkCmdResetQueryPool(cmd, owner_->spanPool, span->query_, 2);
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, owner_->spanPool, span->query_);
    return span;
}

void VulkanCompute::endSpan(ComputeSpan& span) {
    if (!context_ || span.owner_ != owner_ || span.ticket_) return;
    VkCommandBuffer cmd = commands({});
    if (cmd == VK_NULL_HANDLE) return;
    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, owner_->spanPool, span.query_ + 1);
    span.crossed_ = context_->frames().frameSerial() != span.frame_;
    span.ticket_ = span.background_ ? markBackground() : flush();
}

void VulkanCompute::setTiming(bool on) {
    if (on && timePool_ == VK_NULL_HANDLE && context_) {
        if (!timestamps()) return;
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        info.queryCount = kTimedQueries;
        if (vkCreateQueryPool(context_->device(), &info, nullptr, &timePool_) != VK_SUCCESS) {
            timePool_ = VK_NULL_HANDLE;
            return;
        }
    }
    timing_ = on && timePool_ != VK_NULL_HANDLE;
}

void VulkanCompute::collectTimes() {
    while (!timed_.empty() && timed_.front().ticket &&
           queueFor(timed_.front().background).isComplete(timed_.front().ticket)) {
        TimedDispatch& t = timed_.front();
        uint64_t stamps[2] = {0, 0};
        const Stamps got = readStamps(context_->device(), timePool_, t.query, stamps, t.waitingSince);
        if (got == Stamps::Wait) return;
        if (got == Stamps::Read) {
            const double ms =
                static_cast<double>((stamps[1] - stamps[0]) & owner_->timestampMask) * owner_->timestampNs * 1e-6;
            auto it = std::find_if(times_.begin(), times_.end(), [&](const ComputeTime& c) {
                return c.label == *t.label && c.background == t.background;
            });
            if (it == times_.end()) it = times_.insert(times_.end(), ComputeTime{*t.label, 0.0, 0, t.background});
            it->ms += ms;
            ++it->dispatches;
        }
        timed_.pop_front();
    }
}

std::vector<ComputeTime> VulkanCompute::takeTimes() {
    if (context_) collectTimes();
    return std::exchange(times_, {});
}

} // namespace bro::render
