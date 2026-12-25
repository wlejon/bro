#pragma once
// Pictures as RTP payloads: VP8 (RFC 7741) and VP9 (RFC 9628) frames cut into
// packets and put together again. An Opus packet is a payload as it is.

#include "net/link.h"
#include "net/rtc/transport/rtp.h"

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace bro::net::rtc {

enum class VideoPayload : uint8_t { Vp8, Vp9 };

/// The payloads of one frame, in order; the last one takes the marker.
/// `picture` numbers the frames.
std::vector<ByteBuffer> packetizeFrame(VideoPayload kind, ByteView frame, bool key, uint16_t picture, size_t most);

struct VideoFrameData {
    ByteBuffer bytes;
    uint32_t timestamp = 0;
    bool key = false;
};

/// Packets in, whole frames out, each one decodable after the one before. A
/// packet that stays away costs the frames up to the next key frame.
class FrameAssembler {
public:
    explicit FrameAssembler(VideoPayload kind) : kind_(kind) {}

    void insert(const RtpPacket& packet, Micros now);
    /// The next frame; ask until there is none.
    std::optional<VideoFrameData> next(Micros now);
    /// Whether the peer is to be asked for a key frame now. True every so
    /// often until one is there.
    bool wantsKeyFrame(Micros now);
    /// The decoder lost its way: nothing until a key frame.
    void lost() { needKey_ = true; }
    Micros wake() const;  // the largest number for never

    uint64_t dropped() const { return dropped_; }

private:
    struct Part {
        uint32_t timestamp = 0;
        bool start = false;
        bool end = false;
        bool key = false;
        Micros at = 0;
        ByteBuffer payload;
    };
    using Parts = std::map<int64_t, Part>;
    /// The last packet of the frame that begins at `first`, or the end.
    Parts::iterator endOf(Parts::iterator first);
    VideoFrameData takeFrame(Parts::iterator first, Parts::iterator last);

    VideoPayload kind_;
    wire::Unwrapper<uint16_t> sequences_;
    Parts parts_;
    std::optional<int64_t> next_;  // the sequence number that follows the last frame
    bool needKey_ = true;
    bool heard_ = false;
    Micros askAt_ = 0;
    uint64_t dropped_ = 0;
};

}  // namespace bro::net::rtc
