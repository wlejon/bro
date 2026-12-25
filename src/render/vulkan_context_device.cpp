// Physical device discovery, queue family selection, and requirement checks
// for VulkanContext (split from vulkan_context.cpp to keep files concise).

#include "render/vulkan_context.h"
#include "render/pci_link.h"
#include "render/vulkan_descriptor_check.h"
#include "util/log.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace bro::render {

namespace {

const std::vector<const char*> kRequiredDeviceExtensions = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME
};

std::vector<VkExtensionProperties> deviceExtensions(VkPhysicalDevice dev) {
    uint32_t count = 0;
    vkEnumerateDeviceExtensionProperties(dev, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> exts(count);
    vkEnumerateDeviceExtensionProperties(dev, nullptr, &count, exts.data());
    return exts;
}

bool hasExtension(const std::vector<VkExtensionProperties>& exts, const char* name) {
    for (const auto& e : exts)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

struct DeviceFeatureSupport {
    bool dynamicRendering = false;
    bool synchronization2 = false;
    bool timelineSemaphore = false;
    bool demoteToHelperInvocation = false;
};

DeviceFeatureSupport queryFeatureSupport(VkPhysicalDevice dev) {
    VkPhysicalDeviceVulkan13Features f13{};
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    VkPhysicalDeviceVulkan12Features f12{};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.pNext = &f13;
    VkPhysicalDeviceFeatures2 f2{};
    f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    f2.pNext = &f12;
    vkGetPhysicalDeviceFeatures2(dev, &f2);
    return {f13.dynamicRendering == VK_TRUE, f13.synchronization2 == VK_TRUE,
            f12.timelineSemaphore == VK_TRUE, f13.shaderDemoteToHelperInvocation == VK_TRUE};
}

} // namespace

VulkanQueueFamilyIndices VulkanContext::findQueueFamilies(VkPhysicalDevice device, VkSurfaceKHR surface) {
    VulkanQueueFamilyIndices indices;
    uint32_t queueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &queueFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(device, &queueFamilyCount, queueFamilies.data());

    auto canPresent = [&](uint32_t i) {
        VkBool32 support = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &support);
        return support == VK_TRUE;
    };

    for (uint32_t i = 0; i < queueFamilyCount; ++i) {
        const auto& qf = queueFamilies[i];
        if ((qf.queueFlags & VK_QUEUE_GRAPHICS_BIT) && indices.graphicsFamily < 0) {
            indices.graphicsFamily = static_cast<int>(i);
        }
        if ((qf.queueFlags & VK_QUEUE_COMPUTE_BIT) && !(qf.queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
            indices.computeFamily < 0) {
            indices.computeFamily = static_cast<int>(i);
        }
        if (qf.queueFlags & VK_QUEUE_TRANSFER_BIT) {
            auto rank = [](VkQueueFlags f) {
                if (f & VK_QUEUE_GRAPHICS_BIT) return 0;
                return (f & VK_QUEUE_COMPUTE_BIT) ? 1 : 2;
            };
            if (indices.transferFamily < 0 ||
                rank(qf.queueFlags) > rank(queueFamilies[static_cast<uint32_t>(indices.transferFamily)].queueFlags)) {
                indices.transferFamily = static_cast<int>(i);
            }
        }
        if (surface != VK_NULL_HANDLE && indices.presentFamily < 0 && canPresent(i)) {
            indices.presentFamily = static_cast<int>(i);
        }
    }

    if (surface != VK_NULL_HANDLE && indices.graphicsFamily >= 0 &&
        canPresent(static_cast<uint32_t>(indices.graphicsFamily))) {
        indices.presentFamily = indices.graphicsFamily;
    }
    if (surface == VK_NULL_HANDLE) {
        indices.presentFamily = indices.graphicsFamily;
    }
    if (indices.transferFamily < 0) {
        indices.transferFamily = indices.graphicsFamily;
    }
    if (indices.computeFamily < 0) {
        indices.computeFamily = indices.graphicsFamily;
    }

    return indices;
}

bool VulkanContext::canPresentTo(VkSurfaceKHR surface) const {
    if (surface == VK_NULL_HANDLE || queueIndices_.presentFamily < 0) return false;
    VkBool32 support = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice_,
                                         static_cast<uint32_t>(queueIndices_.presentFamily),
                                         surface, &support);
    return support == VK_TRUE;
}

bool VulkanContext::deviceMeetsRequirements(VkPhysicalDevice dev,
                                            const VkPhysicalDeviceProperties& props) const {
    if (props.apiVersion < VK_API_VERSION_1_3) {
        LOG_INFO("Vulkan: skipping %s (API %u.%u; bro needs 1.3)", props.deviceName,
                 VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion));
        return false;
    }
    const DeviceFeatureSupport f = queryFeatureSupport(dev);
    if (!f.dynamicRendering || !f.timelineSemaphore) {
        LOG_INFO("Vulkan: skipping %s (dynamicRendering=%d timelineSemaphore=%d)", props.deviceName,
                 f.dynamicRendering, f.timelineSemaphore);
        return false;
    }
    VkPhysicalDeviceFeatures core{};
    vkGetPhysicalDeviceFeatures(dev, &core);
    if (!core.drawIndirectFirstInstance) {
        LOG_INFO("Vulkan: skipping %s (no drawIndirectFirstInstance)", props.deviceName);
        return false;
    }
    if (!core.shaderStorageImageExtendedFormats) {
        LOG_INFO("Vulkan: skipping %s (no shaderStorageImageExtendedFormats)", props.deviceName);
        return false;
    }
    if (!config_.headless) {
        const auto exts = deviceExtensions(dev);
        for (const char* req : kRequiredDeviceExtensions) {
            if (!hasExtension(exts, req)) {
                LOG_INFO("Vulkan: skipping %s (no %s)", props.deviceName, req);
                return false;
            }
        }
    }
    return true;
}

bool VulkanContext::selectPhysicalDevice(VkSurfaceKHR compatibleSurface, const uint8_t* displayLuid) {
    uint32_t deviceCount = 0;
    vkEnumeratePhysicalDevices(instance_, &deviceCount, nullptr);
    if (deviceCount == 0) {
        LOG_ERROR("Vulkan: No physical devices with Vulkan support found");
        return false;
    }

    std::vector<VkPhysicalDevice> devices(deviceCount);
    vkEnumeratePhysicalDevices(instance_, &deviceCount, devices.data());

    struct CandidateEntry {
        VkPhysicalDevice dev = VK_NULL_HANDLE;
        VulkanQueueFamilyIndices indices;
        VkPhysicalDeviceProperties props;
        DeviceCandidate candidate;
    };
    std::vector<CandidateEntry> candidates;

    for (uint32_t i = 0; i < deviceCount; ++i) {
        VkPhysicalDevice dev = devices[i];
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(dev, &props);

        if (config_.preferredDeviceIndex >= 0 && static_cast<int>(i) != config_.preferredDeviceIndex)
            continue;

        VulkanQueueFamilyIndices indices = findQueueFamilies(dev, compatibleSurface);
        if (!indices.isComplete(compatibleSurface != VK_NULL_HANDLE)) {
            LOG_INFO("Vulkan: skipping %s (no graphics%s queue family)", props.deviceName,
                     compatibleSurface != VK_NULL_HANDLE ? " or present" : "");
            continue;
        }
        if (!deviceMeetsRequirements(dev, props)) continue;

        int score = 0;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score += 1000;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score += 500;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) score += 200;
        else score += 100;

        const auto exts = deviceExtensions(dev);
        const bool hasPciBusInfo = hasExtension(exts, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME);
        PciLink link{};
        uint32_t domain = 0, bus = 0, devNum = 0, func = 0;
        if (hasPciBusInfo) {
            VkPhysicalDevicePCIBusInfoPropertiesEXT pciBusProps{};
            pciBusProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT;
            VkPhysicalDeviceProperties2 props2{};
            props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props2.pNext = &pciBusProps;
            vkGetPhysicalDeviceProperties2(dev, &props2);

            domain = pciBusProps.pciDomain;
            bus = pciBusProps.pciBus;
            devNum = pciBusProps.pciDevice;
            func = pciBusProps.pciFunction;
            link = queryPciLink(domain, bus, devNum, func);
        }

        VkPhysicalDeviceMemoryProperties memProps{};
        vkGetPhysicalDeviceMemoryProperties(dev, &memProps);
        uint64_t vramBytes = 0;
        for (uint32_t h = 0; h < memProps.memoryHeapCount; ++h) {
            if (memProps.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                vramBytes += memProps.memoryHeaps[h].size;
            }
        }
        const uint64_t vramMB = vramBytes / (1024 * 1024);

        char pciBuf[32];
        if (hasPciBusInfo) {
            std::snprintf(pciBuf, sizeof(pciBuf), "%04x:%02x:%02x.%x", domain, bus, devNum, func);
        } else {
            std::snprintf(pciBuf, sizeof(pciBuf), "unknown");
        }

        char linkBuf[32];
        if (link.bandwidth() > 0.0) {
            std::snprintf(linkBuf, sizeof(linkBuf), "x%d @ %g GT/s", link.width, link.gtPerSec);
        } else {
            std::snprintf(linkBuf, sizeof(linkBuf), "unknown");
        }

        bool drivesDisplay = false;
        if (displayLuid) {
            VkPhysicalDeviceIDProperties idProps{};
            idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
            VkPhysicalDeviceProperties2 props2{};
            props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props2.pNext = &idProps;
            vkGetPhysicalDeviceProperties2(dev, &props2);
            drivesDisplay = idProps.deviceLUIDValid && std::memcmp(idProps.deviceLUID, displayLuid, VK_LUID_SIZE) == 0;
        }

        LOG_INFO("Vulkan: candidate %u: %s, PCI %s, link %s, %llu MB VRAM%s",
                 i, props.deviceName, pciBuf, linkBuf, static_cast<unsigned long long>(vramMB),
                 drivesDisplay ? ", drives the window's display" : "");

        candidates.push_back({dev, indices, props, {score, link.bandwidth(), vramBytes, i, drivesDisplay}});
    }

    if (candidates.empty()) {
        if (config_.preferredDeviceIndex >= 0)
            LOG_ERROR("Vulkan: device %d (BRO_VK_DEVICE) is missing or unsuitable",
                      config_.preferredDeviceIndex);
        else
            LOG_ERROR("Vulkan: Failed to find a suitable physical device");
        return false;
    }

    size_t bestIdx = 0;
    for (size_t c = 1; c < candidates.size(); ++c) {
        if (isDeviceCandidateBetter(candidates[c].candidate, candidates[bestIdx].candidate)) {
            bestIdx = c;
        }
    }
    const CandidateEntry& chosen = candidates[bestIdx];

    if (config_.preferredDeviceIndex >= 0) {
        LOG_INFO("Vulkan: selected device %u (%s) (forced by BRO_VK_DEVICE)",
                 chosen.candidate.index, chosen.props.deviceName);
    } else if (candidates.size() == 1) {
        LOG_INFO("Vulkan: selected device %u (%s): only suitable device",
                 chosen.candidate.index, chosen.props.deviceName);
    } else {
        size_t runnerUpIdx = (bestIdx == 0) ? 1 : 0;
        for (size_t c = 0; c < candidates.size(); ++c) {
            if (c == bestIdx) continue;
            if (runnerUpIdx == bestIdx || isDeviceCandidateBetter(candidates[c].candidate, candidates[runnerUpIdx].candidate)) {
                runnerUpIdx = c;
            }
        }
        const std::string reason = deviceCandidateSelectionReason(chosen.candidate, candidates[runnerUpIdx].candidate);
        LOG_INFO("Vulkan: selected device %u (%s): %s",
                 chosen.candidate.index, chosen.props.deviceName, reason.c_str());
    }

    physicalDevice_ = chosen.dev;
    queueIndices_ = chosen.indices;
    vkGetPhysicalDeviceProperties(physicalDevice_, &deviceProperties_);
    vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &memoryProperties_);
    vkGetPhysicalDeviceFeatures(physicalDevice_, &deviceFeatures_);
    apiVersion_ = std::min<uint32_t>(VK_API_VERSION_1_3, deviceProperties_.apiVersion);
    {
        VkPhysicalDeviceVulkan13Properties vk13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
        VkPhysicalDeviceMaintenance3Properties maintenance3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
        if (apiVersion_ >= VK_API_VERSION_1_3) maintenance3.pNext = &vk13;
        VkPhysicalDeviceProperties2 props2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props2.pNext = &maintenance3;
        vkGetPhysicalDeviceProperties2(physicalDevice_, &props2);
        if (maintenance3.maxMemoryAllocationSize > 0) maxAllocationSize_ = maintenance3.maxMemoryAllocationSize;
        if (apiVersion_ >= VK_API_VERSION_1_3 && vk13.maxBufferSize > 0) {
            maxAllocationSize_ = std::min(maxAllocationSize_, vk13.maxBufferSize);
        }
        if (deviceProperties_.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
            maxAllocationSize_ = std::min<VkDeviceSize>(maxAllocationSize_, 1ull << 30);
        }
    }
    descriptorCheckSetLimits(deviceProperties_.limits.maxStorageBufferRange,
                             deviceProperties_.limits.maxUniformBufferRange);
    return true;
}

void VulkanContext::findVideoDecode(const std::set<int>& taken, std::vector<const char*>& extensions) {
    videoDecode_ = {};
    const auto exts = deviceExtensions(physicalDevice_);
    // Its commands' barriers are synchronization2's.
    if (!synchronization2_ || !hasExtension(exts, VK_KHR_VIDEO_QUEUE_EXTENSION_NAME) ||
        !hasExtension(exts, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME))
        return;
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties2(physicalDevice_, &n, nullptr);
    std::vector<VkQueueFamilyVideoPropertiesKHR> video(n, {VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR});
    std::vector<VkQueueFamilyProperties2> families(n, {VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2});
    for (uint32_t i = 0; i < n; ++i) families[i].pNext = &video[i];
    vkGetPhysicalDeviceQueueFamilyProperties2(physicalDevice_, &n, families.data());
    for (uint32_t i = 0; i < n; ++i) {
        const VkQueueFlags flags = families[i].queueFamilyProperties.queueFlags;
        if (!(flags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) || taken.count(int(i))) continue;
        std::vector<const char*> needed;
        VkVideoCodecOperationFlagsKHR codecs = 0;
        auto codec = [&](VkVideoCodecOperationFlagBitsKHR bit, const char* extension) {
            if (!(video[i].videoCodecOperations & bit) || !hasExtension(exts, extension)) return;
            codecs |= bit;
            needed.push_back(extension);
        };
        codec(VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME);
        codec(VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR, VK_KHR_VIDEO_DECODE_H265_EXTENSION_NAME);
#ifdef VK_KHR_video_decode_av1
        codec(VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR, VK_KHR_VIDEO_DECODE_AV1_EXTENSION_NAME);
#endif
#ifdef VK_KHR_video_decode_vp9
        codec(VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR, VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME);
#endif
        if (!codecs) continue;
        videoDecode_ = {int(i), codecs, (flags & (VK_QUEUE_TRANSFER_BIT | VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != 0};
        extensions.push_back(VK_KHR_VIDEO_QUEUE_EXTENSION_NAME);
        extensions.push_back(VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME);
        extensions.insert(extensions.end(), needed.begin(), needed.end());
        return;
    }
}

} // namespace bro::render
