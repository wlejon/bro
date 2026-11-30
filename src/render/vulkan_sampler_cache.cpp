#include "render/vulkan_sampler_cache.h"

#include "util/log.h"

#include <algorithm>

namespace bro::render {

namespace {

VkSamplerCreateInfo normalized(const VkSamplerCreateInfo& in, float maxAnisotropy) {
    VkSamplerCreateInfo key{};
    key.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    key.flags = in.flags;
    key.magFilter = in.magFilter;
    key.minFilter = in.minFilter;
    key.mipmapMode = in.mipmapMode;
    key.addressModeU = in.addressModeU;
    key.addressModeV = in.addressModeV;
    key.addressModeW = in.addressModeW;
    key.mipLodBias = in.mipLodBias;
    key.anisotropyEnable = in.anisotropyEnable;
    key.maxAnisotropy = in.anisotropyEnable ? std::min(in.maxAnisotropy, maxAnisotropy) : 1.0f;
    key.compareEnable = in.compareEnable;
    key.compareOp = in.compareEnable ? in.compareOp : VK_COMPARE_OP_NEVER;
    key.minLod = in.minLod;
    key.maxLod = in.maxLod;
    key.borderColor = in.borderColor;
    key.unnormalizedCoordinates = in.unnormalizedCoordinates;
    return key;
}

bool sameKey(const VkSamplerCreateInfo& a, const VkSamplerCreateInfo& b) {
    return a.flags == b.flags && a.magFilter == b.magFilter && a.minFilter == b.minFilter &&
           a.mipmapMode == b.mipmapMode && a.addressModeU == b.addressModeU &&
           a.addressModeV == b.addressModeV && a.addressModeW == b.addressModeW &&
           a.mipLodBias == b.mipLodBias && a.anisotropyEnable == b.anisotropyEnable &&
           a.maxAnisotropy == b.maxAnisotropy && a.compareEnable == b.compareEnable &&
           a.compareOp == b.compareOp && a.minLod == b.minLod && a.maxLod == b.maxLod &&
           a.borderColor == b.borderColor && a.unnormalizedCoordinates == b.unnormalizedCoordinates;
}

}  // namespace

VkSampler VulkanSamplerCache::get(VkDevice device, const VkSamplerCreateInfo& info, float maxAnisotropy) {
    if (info.pNext != nullptr) {
        LOG_ERROR("VulkanSamplerCache: a sampler create-info with a pNext chain is not cacheable");
        return VK_NULL_HANDLE;
    }
    const VkSamplerCreateInfo key = normalized(info, maxAnisotropy);
    std::lock_guard<std::mutex> lock(mutex_);
    for (const Entry& e : entries_) {
        if (sameKey(e.key, key)) return e.sampler;
    }
    VkSampler s = VK_NULL_HANDLE;
    if (vkCreateSampler(device, &key, nullptr, &s) != VK_SUCCESS) {
        LOG_ERROR("VulkanSamplerCache: vkCreateSampler failed (%zu samplers alive)", entries_.size());
        return VK_NULL_HANDLE;
    }
    entries_.push_back({key, s});
    return s;
}

void VulkanSamplerCache::shutdown(VkDevice device) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const Entry& e : entries_) vkDestroySampler(device, e.sampler, nullptr);
    entries_.clear();
}

size_t VulkanSamplerCache::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

}  // namespace bro::render
