#pragma once
// The sound of a call into Opus, for a network that loses some of it: a packet
// holds a poorer copy of the one before as far as packets are lost, and where
// nobody speaks there are none.

#include "video/codec_session.h"
#include "video/live_encoders.h"

#include <functional>
#include <memory>

namespace bro::video {

/// What the encoder asks, and where its packets go; all on its session's thread.
struct CallSoundOut {
    std::function<bool()> ready;         // packets are wanted now
    std::function<int()> kbps;           // 0: none now
    std::function<int()> lossPercent;    // of what the other end is sent
    std::function<bool()> dtx;           // it takes no packets as silence
    std::function<void(EncodedPacket&&)> packet;
};

/// Sound jobs of any rate, one or two channels. Without `speech` it is encoded
/// as music is, which holds no copy.
std::unique_ptr<CodecWork> callOpusWork(bool speech, CallSoundOut out);

} // namespace bro::video
