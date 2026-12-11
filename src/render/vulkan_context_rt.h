#pragma once

#include <vulkan/vulkan.h>

namespace bro::render {

/// Function pointers and properties for VK_KHR_acceleration_structure + VK_KHR_ray_query.
struct VulkanRtDispatch {
    bool enabled = false;
    bool positionFetch = false;
    VkPhysicalDeviceAccelerationStructurePropertiesKHR props{};

    PFN_vkCreateAccelerationStructureKHR createAccelerationStructure = nullptr;
    PFN_vkDestroyAccelerationStructureKHR destroyAccelerationStructure = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR getAccelerationStructureBuildSizes = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR getAccelerationStructureDeviceAddress = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR cmdBuildAccelerationStructures = nullptr;

    explicit operator bool() const noexcept {
        return enabled && createAccelerationStructure && destroyAccelerationStructure &&
               getAccelerationStructureBuildSizes && getAccelerationStructureDeviceAddress &&
               cmdBuildAccelerationStructures;
    }
};

/// Returns true if BRO_RAY_QUERY=0 is set in the environment.
bool isRayQueryDisabledByEnv();

/// Populate `out` after vkCreateDevice when ray query extensions were enabled.
bool loadVulkanRtDispatch(VkPhysicalDevice physicalDevice, VkDevice device, bool enablePositionFetch,
                          VulkanRtDispatch& out);

} // namespace bro::render
