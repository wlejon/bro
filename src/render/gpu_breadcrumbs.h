#pragma once

// Where the GPU was when it stopped: the scene's passes leave markers.
//
// Each pass the scene records is bracketed by two buffer markers
// (VK_AMD_buffer_marker): its sequence number is written to word 0 when the
// GPU reaches the pass's first command, and to word 1 once all of its work is
// done. The words live in host memory, so they survive the device: after a
// hang (the OS resets a GPU stuck about 2 s on Windows) the pass after the
// last finished is the one that hung. VulkanQueue's device-lost report and
// the hang watchdog (engine/hang_watchdog.h) both say it.
//
// A no-op on a device without the extension.

#include <vulkan/vulkan.h>

#include <cstdint>
#include <string>

namespace bro::render {

class VulkanContext;

/// The device has the extension enabled (VulkanContext, at device creation).
void gpuBreadcrumbsInit(VulkanContext& ctx, bool bufferMarkers);
void gpuBreadcrumbsShutdown(VulkanContext& ctx);

/// A pass named `name` (a literal, or a string that outlives the process's
/// frames) of frame `frame` begins in `cmd`: its crumb, 0 when there are none.
uint32_t gpuCrumbBegin(VkCommandBuffer cmd, const char* name, uint64_t frame);
/// ... and ends.
void gpuCrumbEnd(VkCommandBuffer cmd, uint32_t crumb);

/// What the markers say, one line: the pass the GPU was stuck in and the
/// last it finished. "" with no markers.
std::string gpuBreadcrumbsWhere();

} // namespace bro::render
