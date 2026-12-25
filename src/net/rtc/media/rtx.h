#pragma once
// What was sent, kept a while: to be sent again as packets of a stream of its
// own (RFC 4588), and to fill a probe with. The other end's repeats are turned
// back into what they repeat.

#include "net/link.h"
#include "net/rtc/transport/rtp.h"

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace bro::net::rtc {

class SentPackets {
public:
    static constexpr size_t kKept = 512;  // of each source
    static constexpr Micros kKeptFor = 1'000'000;
    static constexpr int kMostTimes = 8;

    /// A whole packet, as it went out.
    void keep(ByteView packet, Micros now);
    /// The packet, to be sent once more. Null when it is no longer there, or
    /// went out less than `apart` ago: the last one may still be on its way.
    const ByteBuffer* again(uint32_t ssrc, uint16_t sequence, Micros apart, Micros now);
    /// One of the last of a source, of about `bytes`: worth more as filling
    /// than zeros are. Null when there is none.
    const ByteBuffer* filling(uint32_t ssrc, size_t bytes, Micros now) const;
    void forget(uint32_t ssrc) { sources_.erase(ssrc); }

private:
    struct One {
        ByteBuffer packet;
        uint16_t sequence = 0;
        Micros at = 0, last = 0;
        int times = 0;
    };
    struct Source {
        std::vector<One> ring;
        uint16_t newest = 0;
    };
    std::map<uint32_t, Source> sources_;
};

/// The payload of a repeat: the number the packet had, and its own payload.
ByteBuffer repeatPayload(ByteView packet);

/// The packet that `repeat` stands for, as it was but for the number it had
/// for the whole transport. Extension `repairedRid` was `rid` in it. Nullopt
/// for padding.
std::optional<ByteBuffer> unrepeat(const RtpPacket& repeat, uint32_t ssrc, uint8_t payloadType, uint8_t repairedRid,
                                   uint8_t rid);

}  // namespace bro::net::rtc
