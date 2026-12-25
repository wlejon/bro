#pragma once
// One encoder of a call's pictures, whatever makes them.

#include "video/layered_encoder.h"
#include "video/live_encoders.h"
#include "video/media_packet.h"
#include "video/picture.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bro::video {

struct LayeredPacket {
    EncodedPacket packet;
    CallLayer layer;
};

struct LayeredSettings {
    Codec codec = Codec::VP8;
    int width = 0, height = 0, kbps = 300;
    double fps = 30;
    int temporal = 1, spatial = 1;
    unsigned threads = 1;
    bool isVp8() const { return codec == Codec::VP8; }
};

class CallEncoder {
public:
    virtual ~CallEncoder() = default;
    virtual bool begin(const LayeredSettings& settings, std::string& error) = 0;
    /// From the next picture on, which need not be a key picture for it.
    virtual void setBitrate(int kbps) = 0;
    /// None come out when the picture is left out to keep to the rate.
    virtual bool encode(const EncoderPlanes& planes, int64_t timestampUs, int64_t durationUs, bool key,
                        std::vector<LayeredPacket>& out, std::string& error) = 0;
};

} // namespace bro::video
