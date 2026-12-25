#pragma once
// The few bytes before each piece of a picture: VP8 (RFC 7741) and VP9
// (RFC 9628) payload descriptors, with the layers and what a picture needs.

#include "net/rtc/media/media_types.h"
#include "net/rtc/transport/wire.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace bro::net::rtc {

enum class VideoPayload : uint8_t { Vp8, Vp9 };

struct VideoDescriptor {
    size_t size = 0;               // of itself
    bool start = false, end = false;   // of a frame; VP8 does not say the end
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

/// The payloads of one frame, in order, none over `most` bytes. The marker goes
/// on the last of the last layer.
std::vector<ByteBuffer> packetizeFrame(VideoPayload kind, ByteView frame, bool key, const FrameLayers& layers,
                                       const PictureNumbers& numbers, size_t most);

}  // namespace bro::net::rtc
