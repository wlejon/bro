#pragma once

// The GPU that decodes AV1 and VP9 (VK_KHR_video_decode_av1, _vp9), and the
// pictures it leaves there to be drawn.

#include "video/media_packet.h"

#include <memory>

namespace bro::render {
class DevicePlanesPool;
class VulkanContext;
}

namespace bro::video::hw {

struct Device {
    render::VulkanContext* vulkan = nullptr;
    std::shared_ptr<render::DevicePlanesPool> pictures;
};

/// The device from here on; null when it is about to go, which takes every
/// picture of it still held.
void setDevice(render::VulkanContext* vulkan);

/// The device where it decodes `codec`, else an empty one.
Device deviceFor(Codec codec);

} // namespace bro::video::hw
