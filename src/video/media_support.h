#pragma once

#include "video/media_packet.h"

#include <string>
#include <string_view>

namespace bro::video {

/// Whether createVideoDecoder has a decoder for `codec` on this machine. A
/// stream may still ask more of it than it has (a size, a chroma format).
bool decodesVideo(Codec codec);

/// HTMLMediaElement.canPlayType for the files the built-in backends open:
/// "probably" when the type names its codecs and each has a decoder here,
/// "maybe" for a container named without them, "" otherwise.
std::string canPlayType(std::string_view type);

/// The same of the files of sound alone that broaudio reads, for a MIME type or
/// a file extension (".m4a", "flac").
std::string audioDecodeSupport(std::string type);

}  // namespace bro::video
