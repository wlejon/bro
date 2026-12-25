#pragma once
// Pictures that are made of units, in packets: H.264 (RFC 6184, with
// packetization-mode 1) and AV1 (its RTP payload format, received only).
// Outside of packets H.264 has start codes and its parameter sets before each
// key frame; AV1 is a temporal unit of OBUs with their sizes.

#include "net/rtc/media/video_descriptor.h"

#include <optional>
#include <utility>
#include <vector>

namespace bro::net::rtc {

std::optional<VideoDescriptor> readH264(ByteView payload);
std::vector<ByteBuffer> packetizeH264(ByteView frame, size_t most);
/// Of all payloads of one picture, in order.
ByteBuffer joinH264(const std::vector<ByteView>& payloads);
/// What the parameter set of a key frame says is shown.
std::optional<std::pair<int, int>> h264Size(ByteView frame);

std::optional<VideoDescriptor> readAv1(ByteView payload);
ByteBuffer joinAv1(const std::vector<ByteView>& payloads);
std::optional<std::pair<int, int>> av1Size(ByteView frame);

}  // namespace bro::net::rtc
