#pragma once

#include "video/media_packet.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::video {

// A video file's pictures by time, for an editor: frameAt(t) is the picture
// showing at t (the last one whose timestamp is at or before it), exact, as
// RGBA at a size asked for. Reading forward decodes on from where it is;
// going back, or a jump of more than two seconds ahead, seeks to the keyframe
// before and decodes forward. Opened through the media backend registry
// (WebM/VP9 built in; a host's backend for everything else).
//
// Single-threaded: one caller at a time.
class VideoFrameReader {
public:
    VideoFrameReader();
    ~VideoFrameReader();
    VideoFrameReader(const VideoFrameReader&) = delete;
    VideoFrameReader& operator=(const VideoFrameReader&) = delete;

    /// False, with `why`, when no backend opens a video track in `path`.
    bool open(const std::string& path, std::string& why);

    /// The displayed size (a quarter-turned clip's sides swapped), the turn,
    /// the container's average frame rate (0 if none) and the video track's
    /// duration.
    int width() const;
    int height() const;
    int rotation() const;
    double frameRate() const;
    TimeNs duration() const;

    /// The picture showing at `t` into `rgba` (outW x outH, top-down, opaque;
    /// 0 means the displayed size), and its timestamp. A `t` before the first
    /// picture gives the first; past the last, the last. False when the file
    /// gives no picture at all.
    bool frameAt(TimeNs t, int outW, int outH, std::vector<uint8_t>& rgba, TimeNs& pts);

private:
    struct State;
    std::unique_ptr<State> s_;
};

} // namespace bro::video
