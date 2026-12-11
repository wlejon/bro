#include "render/vulkan_context_rt.h"
#include "util/log.h"

#include <cstdlib>
#include <cstring>

namespace bro::render {

bool isRayQueryDisabledByEnv() {
    const char* v = std::getenv("BRO_RAY_QUERY");
    return v && (std::strcmp(v, "0") == 0 || std::strcmp(v, "false") == 0 || std::strcmp(v, "FALSE") == 0);
}

bool loadVulkanRtDispatch(VkPhysicalDevice physicalDevice, VkDevice device, bool enablePositionFetch,
                          VulkanRtDispatch& out) {
    out = VulkanRtDispatch{};
    out.props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
    VkPhysicalDeviceProperties2 props2{};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &out.props;
    vkGetPhysicalDeviceProperties2(physicalDevice, &props2);

    out.createAccelerationStructure = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(
        vkGetDeviceProcAddr(device, "vkCreateAccelerationStructureKHR"));
    out.destroyAccelerationStructure = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(
        vkGetDeviceProcAddr(device, "vkDestroyAccelerationStructureKHR"));
    out.getAccelerationStructureBuildSizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(
        vkGetDeviceProcAddr(device, "vkGetAccelerationStructureBuildSizesKHR"));
    out.getAccelerationStructureDeviceAddress = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
        vkGetDeviceProcAddr(device, "vkGetAccelerationStructureDeviceAddressKHR"));
    out.cmdBuildAccelerationStructures = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(
        vkGetDeviceProcAddr(device, "vkCmdBuildAccelerationStructuresKHR"));

    if (!out.createAccelerationStructure || !out.destroyAccelerationStructure ||
        !out.getAccelerationStructureBuildSizes || !out.getAccelerationStructureDeviceAddress ||
        !out.cmdBuildAccelerationStructures) {
        LOG_WARN("Vulkan: ray query extensions enabled but acceleration structure entry points missing");
        out = VulkanRtDispatch{};
        return false;
    }
    out.enabled = true;
    out.positionFetch = enablePositionFetch;
    return true;
}

} // namespace bro::render
