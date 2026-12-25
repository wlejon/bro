#pragma once
// The few bytes before each piece of a picture: VP8 (RFC 7741) and VP9
// (RFC 9628) payload descriptors, with the layers and what a picture needs;
// and what H.264 and AV1 (video_units.h) tell without any.

#include "net/rtc/media/media_types.h"
#include "net/rtc/transport/wire.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace bro::net::rtc {

enum class VideoPayload : uint8_t { Vp8, Vp9, H264, Av1 };

struct VideoDescriptor {
    size_t size = 0;               // of itself; 0 for H.264 and AV1, whose units joinFrame() takes apart
    bool start = false, end = false;   // of a frame; only VP9 says the end
    bool perhaps = false;          // the start, if the packet before is of another picture
    bool key = false;              // the frame needs no other
    std::optional<uint16_t> picture;   // its number, of `pictureBits`
    int pictureBits = 15;
    std::optional<uint8_t> temporal, spatial, base;   // `base` counts pictures of temporal layer 0
    bool sync = false;             // needs nothing of temporal layers above 0
    bool onLower = false;          // needs the same picture's layer below
    std::vector<uint8_t> back;     // VP9, flexible: the pictures it needs, by how far back

    static std::optional<VideoDescriptor> read(VideoPayload kind, ByteView payload);
};

/// Numbers for the pictures of one stream that is sent.
struct PictureNumbers {
    uint16_t picture = 0;  // 15 bits
    uint8_t base = 0;
};

/// VP8 for a codec of another name.
VideoPayload videoPayloadOf(const RtpCodec& codec);
/// As descriptions have it: "VP8", "VP9", "H264", "AV1".
const char* payloadName(VideoPayload kind);

/// The payloads of one frame, in order, none over `most` bytes. The marker goes
/// on the last of the last layer. (None for AV1, which nothing here encodes.)
std::vector<ByteBuffer> packetizeFrame(VideoPayload kind, ByteView frame, bool key, const FrameLayers& layers,
                                       const PictureNumbers& numbers, size_t most);
/// A frame of its payloads without their descriptors, in order.
ByteBuffer joinFrame(VideoPayload kind, const std::vector<ByteView>& pieces);

}  // namespace bro::net::rtc
