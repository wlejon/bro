#pragma once

#include "video/media_source.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::video {

/// What a stream's bytes turn out to be, in the order they lie in.
class SegmentSink {
public:
    virtual ~SegmentSink() = default;
    /// An initialization segment: the tracks from here on, and how long it all
    /// is (0: not said). False, with a reason in `why`, refuses it.
    virtual bool tracks(const std::vector<TrackInfo>& tracks, TimeNs length, std::string& why) = 0;
    /// Every packet has a duration.
    virtual void packet(MediaPacket&& packet) = 0;
};

/// Reads a container that comes in pieces cut anywhere. What is not whole yet waits here.
class SegmentParser {
public:
    virtual ~SegmentParser() = default;
    /// False, with error(), when the bytes are not what they should be; reset() begins anew.
    virtual bool feed(const uint8_t* data, size_t size, SegmentSink& sink) = 0;
    /// Forgets a segment that is half there. Its tracks stay.
    virtual void reset() = 0;
    /// Whether the bytes so far end within a piece of sound or picture.
    virtual bool midway() const { return false; }
    const std::string& error() const { return error_; }

protected:
    bool fail(std::string why) {
        error_ = std::move(why);
        return false;
    }
    std::string error_;
};

/// For "video/webm", "audio/mp4", "audio/aac" (ADTS) and the like, whatever follows it; null for another container.
std::unique_ptr<SegmentParser> makeSegmentParser(const std::string& type);
/// Whether what is of that type says no times of its own: its frames go one after another.
bool saysNoTimes(const std::string& type);

} // namespace bro::video
