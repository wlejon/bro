#pragma once

#include "video/media_bytes.h"
#include "video/media_source.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::video {

/// A track to be written. `info` says it as a demuxer would: the codec and its
/// codecPrivate (av1C, avcC, hvcC, OpusHead, AudioSpecificConfig), the size or
/// the rate, colours, HDR grade and rotation.
struct WriterTrack {
    TrackInfo info;
    TimeNs delay = 0;           // sound at its start that is the codec's own
    TimeNs frameDuration = 0;   // 0: not constant
    int bits = 8;               // of a picture's samples
};

/// Writes one container: into a file, or into memory that is taken from it as
/// it grows. Packets come in the order they are to lie in, each of a track by
/// its id, and a track's in the order they are decoded.
class MediaWriter {
public:
    virtual ~MediaWriter() = default;
    MediaWriter(const MediaWriter&) = delete;
    MediaWriter& operator=(const MediaWriter&) = delete;

    /// Into this file from here on. Before any packet.
    bool open(const std::string& path) { return out_.open(path); }
    /// For a codec whose first packet says it. Before any packet of the file.
    void setCodecPrivate(uint32_t track, std::vector<uint8_t> bytes) {
        for (WriterTrack& t : tracks_)
            if (t.info.id == track) t.info.codecPrivate = std::move(bytes);
    }

    virtual void add(const MediaPacket& packet) = 0;
    /// What memory has got since the last time. The pieces joined are the file.
    virtual std::vector<uint8_t> take() = 0;
    /// The rest, of a file `length` long, which take() then gives, or the file
    /// has. False, with lastError(), when something of it was not written.
    virtual bool finish(TimeNs length) = 0;

    const std::string& lastError() const { return lastError_; }

protected:
    explicit MediaWriter(std::vector<WriterTrack> tracks) : tracks_(std::move(tracks)) {}

    bool closed() {
        if (!out_.close() && lastError_.empty()) lastError_ = "the file could not be written to its end";
        return lastError_.empty();
    }

    std::vector<WriterTrack> tracks_;
    MediaOut out_;
    std::string lastError_;
};

} // namespace bro::video
