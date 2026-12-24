#pragma once

#include "video/video_decoder.h"

#include <cstdint>
#include <memory>
#include <span>

namespace bro::video {

/// macOS's decoder of H.264 and H.265 (VideoToolbox): the chip's where it has
/// one for the stream. Null for another codec. `configuration`: MP4's avcC or
/// hvcC, whose packets have their units' lengths before them; empty for start codes.
std::unique_ptr<VideoDecoder> createVideoToolboxDecoder(Codec codec, std::span<const uint8_t> configuration,
                                                        const PictureColour& container = {});

} // namespace bro::video
