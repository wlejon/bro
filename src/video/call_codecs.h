#pragma once
// The codecs of a call, which live with what the network does: encoders that
// are told their rate as they go, a sound decoder that fills in for what was
// lost, and a picture decoder that says when it has lost its way.

#include "video/codec_session.h"
#include "video/live_encoders.h"
#include "video/media_packet.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace bro::video {

/// What an encoder asks, and where its packets go; all on its session's thread.
struct CallSending {
    std::function<bool()> ready;     // packets are wanted now
    std::function<bool()> wantsKey;  // and a whole picture is; asked once for each
    std::function<int()> kbps;       // of pictures
    std::function<void(EncodedPacket&&)> packet;
};

/// Picture jobs into VP8 or VP9. A picture is made smaller, by `scaleDown` and
/// further where the rate is too low for its size.
std::unique_ptr<CodecWork> callVideoWork(bool vp8, double scaleDown, CallSending out);
/// Sound jobs of any rate, one or two channels, into Opus. `bitrate` 0: as it thinks best.
std::unique_ptr<CodecWork> callSoundWork(int bitrate, CallSending out);

/// Chunk jobs, each decodable after the one before, into pictures. `lost` is
/// called for one that is not, after which it goes on from the next key frame.
std::unique_ptr<CodecWork> callPicturesWork(Codec codec, std::function<void(PictureRef, int64_t timestampUs)> picture,
                                            std::function<void()> lost);

/// Opus packets into 48 kHz stereo, interleaved.
class CallSound {
public:
    static constexpr int kRate = 48000;
    static std::unique_ptr<CallSound> create();
    virtual ~CallSound() = default;
    /// The samples are good until the next call; empty for a packet that is none.
    virtual const std::vector<float>& decode(const uint8_t* packet, size_t size) = 0;
    /// In the place of a packet as long as the last one.
    virtual const std::vector<float>& conceal() = 0;
};

} // namespace bro::video
