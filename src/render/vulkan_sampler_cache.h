#pragma once

#include <vulkan/vulkan.h>
#include <mutex>
#include <vector>

namespace bro::render {

/// The device's samplers: equal create-infos share one VkSampler, which lives
/// until the device goes, so a caller never destroys what it gets. A device
/// caps the samplers alive at once (maxSamplerAllocationCount: 96 under
/// MoltenVK on CI's runners), and every scene, pass and WebGL context making
/// its own copies of the same few samplers ran past it; distinct sampler
/// states are few, so one per state stays far below any cap.
///
/// The create-info's pNext chain is not part of the key and must be null.
/// Thread-safe (the WebGL thread and the main thread both ask).
class VulkanSamplerCache {
public:
    /// The sampler for `info` (anisotropy clamped to `maxAnisotropy`), made on
    /// first ask; VK_NULL_HANDLE if vkCreateSampler fails.
    VkSampler get(VkDevice device, const VkSamplerCreateInfo& info, float maxAnisotropy);
    /// Destroys every sampler; the device must be idle.
    void shutdown(VkDevice device);
    size_t size() const;

private:
    struct Entry {
        VkSamplerCreateInfo key{};
        VkSampler sampler = VK_NULL_HANDLE;
    };
    mutable std::mutex mutex_;
    std::vector<Entry> entries_;
};

}  // namespace bro::render
