#pragma once

// VideoFrame (host_video_frame.cpp): WebCodecs' picture, and what the rest of
// the host draws, uploads and encodes one from.

#include "bronze_host/host_class.h"
#include "gfx/paint.h"
#include "video/picture.h"

#include <cstdint>
#include <optional>

namespace bro::bronze_host {

struct HostVideoFrame {
    video::PictureRef picture;          // null once closed
    int64_t timestamp = 0;              // us
    std::optional<int64_t> duration;
    int x = 0, y = 0, width = 0, height = 0;   // of the picture that is shown
    int displayWidth = 0, displayHeight = 0;
    int64_t counted = 0;                // bytes the collector was told of
    mutable gfx::ImageRef drawn;

    ~HostVideoFrame();
    void close();
    bool whole() const { return picture && width == picture->width && height == picture->height; }
    /// What is shown of it, as a picture of its own.
    video::PictureRef visible() const;
    /// The same to draw; its pixels() are straight RGBA. Null once closed.
    const gfx::ImageRef& image() const;
};

/// On the page and on each worker's thread.
void installVideoFrameGlobal();
/// Null for anything else; a closed one has no picture.
const HostVideoFrame* hostVideoFrameOf(Value v);
Value makeVideoFrame(video::PictureRef picture, int64_t timestamp, std::optional<int64_t> duration);

}  // namespace bro::bronze_host
