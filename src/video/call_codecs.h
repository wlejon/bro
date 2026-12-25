#pragma once
// The decoders of a call, which live with what the network does: one of sound
// that fills in for what was lost, and one of pictures that says when it has
// lost its way. The encoders are layered_encoder.h and call_sound_encoder.h.

#include "video/codec_session.h"
#include "video/media_packet.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace bro::video {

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
    /// The same, from what the packet after it holds of the lost one, if anything.
    virtual const std::vector<float>& recover(const uint8_t* next, size_t size) = 0;
};

} // namespace bro::video
