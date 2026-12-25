#pragma once

#include "video/video_decoder.h"

#include <memory>

namespace bro::video {

/// A decoder that lives on the GPU, for whoever holds it for as long as they
/// like: a script's reader is held until its heap goes, after the device. When
/// the device goes first (releaseDeviceDecoders) it lets go of what it has
/// there, and from then on decodes nothing and has no more pictures. Null for null.
std::unique_ptr<VideoDecoder> whileDeviceLives(std::unique_ptr<VideoDecoder> decoder);

/// Every decoder given to whileDeviceLives and still held lets go of the
/// device, once the call it is in is over. For setVideoDevice.
void releaseDeviceDecoders();

} // namespace bro::video
