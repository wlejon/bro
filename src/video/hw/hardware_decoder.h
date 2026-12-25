#pragma once

#include "video/video_decoder.h"

#include <functional>
#include <memory>
#include <span>

namespace bro::video::hw {

/// AV1 or VP9 by the GPU for as long as it takes the stream, and by what
/// `software` makes from there on: that is given what came since the last key
/// frame, and goes on at the picture after the last one handed out. Null where
/// there is no such GPU.
std::unique_ptr<VideoDecoder> createHardwareDecoder(Codec codec, std::span<const uint8_t> configuration, const PictureColour& container,
                                                    std::function<std::unique_ptr<VideoDecoder>()> software);

} // namespace bro::video::hw
