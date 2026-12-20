#pragma once

#include <vulkan/vulkan.h>
#include <cstdint>
#include <string>
#include <vector>

namespace bro::render {

/// Checks if validation layers are supported on the host system.
bool checkValidationLayerSupport(const std::vector<const char*>& requestedLayers);

/// Returns the prioritized list of validation layers available on this system.
std::vector<const char*> getAvailableValidationLayers();

/// Populates a VkDebugUtilsMessengerCreateInfoEXT struct with standard severity, types, and callback.
void populateDebugMessengerCreateInfo(VkDebugUtilsMessengerCreateInfoEXT& createInfo);

/// Creates the debug utils messenger for the given Vulkan instance.
VkResult createDebugUtilsMessenger(VkInstance instance,
                                   const VkDebugUtilsMessengerCreateInfoEXT* pCreateInfo,
                                   const VkAllocationCallbacks* pAllocator,
                                   VkDebugUtilsMessengerEXT* pDebugMessenger);

/// Destroys the debug utils messenger.
void destroyDebugUtilsMessenger(VkInstance instance,
                                VkDebugUtilsMessengerEXT debugMessenger,
                                const VkAllocationCallbacks* pAllocator);

/// Error-severity messages the debug messenger has reported in this process,
/// not counting the ones listed as known (below). bro-headless exits nonzero
/// when this is nonzero, so a validation error fails the test that caused it.
uint32_t vulkanValidationErrorCount();

/// Known errors are message ids (VUIDs) listed, one per line ('#' comments),
/// in the file named by BRO_VK_VALIDATION_KNOWN: logged as warnings and
/// counted here instead, so a tree can carry a burn-down list of errors owned
/// elsewhere without them failing every test.
uint32_t vulkanKnownValidationErrorCount();

/// BRO_VK_ADDRESSES=1: the driver reports which object every GPU address is
/// given to and taken from (VK_EXT_device_address_binding_report), and
/// deviceFault says whose the address that faulted was, live or freed.
/// Costs a callback an object made; for finding a fault.
bool trackAddresses();
/// While addresses are tracked: what `handle`, just bound, is, and which part
/// of its memory is its own (the driver reports the whole of the memory).
void noteBound(uint64_t handle, VkDeviceSize offset, VkDeviceSize size, const std::string& what);
/// The same of a buffer, noted by whoever binds and destroys it where the
/// driver reports nothing (MoltenVK). There the address that faulted is in the
/// system's report alone (bif0_fault in gpuEvent-*.ips), so when the device is
/// lost every note is written to a file in the temporary folder, to look it up in.
void noteBuffer(VkDeviceAddress at, VkDeviceSize size, uint64_t handle, bool given);
/// The same of memory given back to the driver: a buffer taken back leaves its
/// pages as they were, and these are gone.
void noteMemoryFreed(VkDeviceMemory memory, VkDeviceSize size);

/// While addresses are tracked: what is recorded in `cmd` until endGpuLabel is
/// `name`'s (VK_EXT_debug_utils), for a driver or a capture that tells of work
/// by its labels.
void beginGpuLabel(VkCommandBuffer cmd, const char* name);
void endGpuLabel(VkCommandBuffer cmd);

/// What the driver says of why `device` was lost (VK_EXT_device_fault): its
/// own words and the addresses that faulted, how each was touched, as ": ..."
/// to go after a message. Empty where it says nothing or cannot.
std::string deviceFault(VkDevice device);

/// Standard debug callback for Vulkan validation and performance warnings.
VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT type,
    const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
    void* userData);

} // namespace bro::render
