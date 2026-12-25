#pragma once

#include "video/video_decoder.h"

#include <cstdint>
#include <memory>
#include <span>

namespace bro::render { class VulkanContext; }

namespace bro::video {

/// The device that decodes H.264 and H.265 here, and AV1 and VP9 in hw/
/// (VK_KHR_video_decode_queue), for every decoder made from here on; null when
/// it is about to go, which every decoder on it still held lets go of first
/// (device_decoder.h).
void setVideoDevice(render::VulkanContext* vulkan);

/// That device, or null.
render::VulkanContext* videoDevice();

/// Whether that device decodes `codec`.
bool vulkanDecodes(Codec codec);

/// A decoder on that device; null without one, or when it does not decode
/// `codec`. `configuration`: MP4's avcC or hvcC, whose packets have their
/// units' lengths before them; empty for start codes.
std::unique_ptr<VideoDecoder> createVulkanDecoder(Codec codec, std::span<const uint8_t> configuration,
                                                  const PictureColour& container = {});

} // namespace bro::video
