#pragma once
// The pictures of a call, encoded for a network that is not known beforehand:
// at the rate that is told as it goes, in a size that suits it, and where it is
// asked for in several encodings of different sizes (simulcast) or in layers
// that can be left out (temporal for VP8 and VP9, spatial for VP9).

#include "video/codec_session.h"
#include "video/live_encoders.h"
#include "video/media_packet.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace bro::video {

struct CallEncoding {
    bool active = true;
    double scaleDown = 1;
    double mostFps = 0;                          // 0: all
    int temporalLayers = 1, spatialLayers = 1;   // up to 3 each
};

/// Where a packet stands. Those of one picture come one after the other, the
/// lowest layer first.
struct CallLayer {
    uint8_t encoding = 0;
    uint8_t temporal = 0, temporalCount = 1;
    uint8_t spatial = 0, spatialCount = 1;
    bool sync = false;      // needs nothing of temporal layers above 0
    bool onLower = false;   // needs the spatial layer below
    bool last = true;       // of its picture
    std::array<uint16_t, 5> widths{}, heights{};   // of the spatial layers, with a key picture
};

/// What the encoder asks, and where its packets go; all on its session's thread.
struct CallPicturesOut {
    enum class Limit : uint8_t { None, Bandwidth, Processor };

    std::function<bool()> ready;       // packets are wanted now
    std::function<bool()> behind;      // but not of this picture: older ones still wait to go out
    std::function<uint32_t()> keys;    // the encodings that need a whole picture, a bit each; asked once for each
    std::function<int(size_t encoding)> kbps;   // 0: none of it now
    std::function<std::vector<CallEncoding>()> encodings;   // at least one
    std::function<void(EncodedPacket&&, const CallLayer&)> packet;
    std::function<void(size_t encoding, int width, int height)> size;   // it changed
    std::function<void(uint64_t encodeUs, Limit)> spent;   // on each picture, and what keeps it from being better
};

/// Picture jobs into VP8, VP9, or H.264 where callSendsH264() (call_h264.h).
std::unique_ptr<CodecWork> callLayersWork(Codec codec, CallPicturesOut out);

} // namespace bro::video
