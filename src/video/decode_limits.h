#pragma once

#include "video/media_packet.h"

#include <cstdint>

namespace bro::video {

/// What the device that decodes a codec takes. A side or a rate of 0 is one it does not tell.
struct DeviceLimits {
    bool decodes = false;   // it takes the codec at that depth
    int minWidth = 0, minHeight = 0;
    int maxWidth = 0, maxHeight = 0;
    double pixelsPerSecond = 0.0;   // of the highest level it decodes
};
DeviceLimits deviceLimits(Codec codec, int bitDepth);

/// Pixels a second the software decoder of `codec` made of the videos played
/// so far, 0 before there were enough of them. For any thread, as is the next.
double softwareSpeed(Codec codec);
/// `pixels` were decoded in software, in `ns` of the time of whoever asked for them.
void noteSoftwareDecode(Codec codec, uint64_t pixels, int64_t ns);

} // namespace bro::video
