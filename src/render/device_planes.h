#pragma once

// Decoded pictures that stay on the GPU: the images hardware decoders copy
// their pictures to and the 2D renderer draws from, used again once nobody has
// them and the queues are done with them.

#include "render/vulkan_queue.h"
#include "util/device_picture.h"

#include <vulkan/vulkan.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace bro::render {

class VulkanContext;
class DevicePlanesPool;

/// Memory for one thing alone: of the device's own where `wanted` is 0 and
/// there is any, else with those properties (and cached, where that can be had).
/// `only`: the image it is dedicated to, or null. Null when there is none.
VkDeviceMemory allocateAlone(const VulkanContext& vulkan, const VkMemoryRequirements& need, VkMemoryPropertyFlags wanted, VkImage only);

/// A picture in two images: Y in one channel, and U and V side by side in two at
/// half the size (rounded up). Of more than eight bits, a sample's are the high
/// ones of sixteen. Both are to be read by shaders (SHADER_READ_ONLY_OPTIMAL)
/// once ready() has been waited for.
class DevicePlanes final : public util::DevicePicture {
public:
    struct Plane {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };

    ~DevicePlanes() override;
    DevicePlanes(const DevicePlanes&) = delete;
    DevicePlanes& operator=(const DevicePlanes&) = delete;

    /// Null views: the device has gone.
    const Plane& luma() const { return luma_; }
    const Plane& chroma() const { return chroma_; }
    /// The submission that fills it.
    void madeBy(VulkanQueue& queue, uint64_t ticket) {
        maker_ = &queue;
        ticket_ = ticket;
    }
    /// What a draw from it waits for.
    SemaphoreWait ready() const {
        return {maker_->timeline(), VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, ticket_};
    }
    bool drawable() const { return luma_.view && chroma_.view && maker_ && ticket_; }

    std::vector<uint8_t> read() const override;

private:
    friend class DevicePlanesPool;
    DevicePlanes() = default;
    std::shared_ptr<DevicePlanesPool> pool_;
    Plane luma_, chroma_;
    VulkanQueue* maker_ = nullptr;
    uint64_t ticket_ = 0;
};

/// The pictures of one device. Any thread.
class DevicePlanesPool : public std::enable_shared_from_this<DevicePlanesPool> {
public:
    explicit DevicePlanesPool(VulkanContext& vulkan);
    ~DevicePlanesPool();

    /// A picture to fill, its images' contents undefined. Null: no memory.
    std::shared_ptr<DevicePlanes> take(int width, int height, const util::YuvColour& colour);

    /// Where decoded pictures are copied to these when the decoding queue cannot
    /// do it itself; null when it can.
    VulkanQueue* copyQueue() const { return copyQueue_; }
    uint32_t copyFamily() const { return copyFamily_; }

    /// A decoder that takes pictures from here, for as long as it does: without
    /// any, those given back are let go.
    void join();
    void leave();

    /// The device is about to go: every image goes, those of pictures still held too.
    void close();

private:
    friend class DevicePlanes;
    using Clock = std::chrono::steady_clock;
    struct Idle {
        DevicePlanes::Plane luma, chroma;
        int width, height;
        bool deep;
        VulkanQueue* maker;
        uint64_t made;    // on `maker`
        uint64_t drawn;   // on the graphics queue
        Clock::time_point since;
    };

    void give(DevicePlanes& picture);
    std::vector<uint8_t> read(const DevicePlanes& picture);

    // Under `mutex_`.
    bool make(DevicePlanes::Plane& plane, int width, int height, VkFormat format);
    void destroy(DevicePlanes::Plane& plane);
    bool done(const Idle& idle) const;
    void sweep();

    VulkanContext* vulkan_;
    VulkanQueue* copyQueue_ = nullptr;
    uint32_t copyFamily_ = 0;
    std::mutex reading_;   // the buffer pictures are read back through; taken before `mutex_`
    VkBuffer buffer_ = VK_NULL_HANDLE;
    uint64_t bufferAlloc_ = 0;
    void* bytes_ = nullptr;
    VkDeviceSize size_ = 0;
    std::mutex mutex_;
    std::vector<uint32_t> families_;   // that touch the images
    std::vector<DevicePlanes*> held_;
    std::vector<Idle> idle_;
    int users_ = 0;
};

} // namespace bro::render
