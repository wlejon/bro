#pragma once

#include "video/media_source.h"

#include <memory>
#include <string>

namespace bro::video {

/// A file of sound alone (WAV, FLAC, MP3, Ogg Vorbis, Ogg Opus) as a source of
/// one track, whose packets are PCM: broaudio reads and decodes the file a
/// stretch at a time. Null for anything else.
std::unique_ptr<MediaSource> openSoundFile(const std::string& path);

} // namespace bro::video
