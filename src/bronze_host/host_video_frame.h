#pragma once

// VideoFrame (host_video_frame.cpp): WebCodecs' picture, and what the rest of
// the host draws, uploads and encodes one from.

#include "bronze_host/host_class.h"
#include "bronze_host/video_frame_init.h"
#include "gfx/paint.h"
#include "video/picture.h"

#include <cstdint>
#include <memory>
#include <optional>

namespace bro::bronze_host {

struct HostVideoFrame {
    video::PictureRef picture;          // null once closed
    int64_t timestamp = 0;              // us
    std::optional<int64_t> duration;
    int x = 0, y = 0, width = 0, height = 0;   // of the picture that is shown
    int displayWidth = 0, displayHeight = 0;   // as it is looked at: turned
    int rotation = 0;                   // clockwise: 0, 90, 180 or 270
    bool flip = false;                  // then left to right
    std::optional<FrameSpace> space;    // as the page said it, else the picture's own
    FrameMetadata metadata;
    int64_t counted = 0;                // bytes the collector was told of
    mutable gfx::ImageRef drawn;

    ~HostVideoFrame();
    void close();
    bool whole() const { return picture && width == picture->width && height == picture->height; }
    bool turned() const { return rotation != 0 || flip; }
    /// What is shown of it, as a picture of its own, as it is stored: for an
    /// encoder, which says beside it how it is turned.
    video::PictureRef visible() const;
    /// The same the right way up.
    video::PictureRef upright() const;
    /// That to draw; its pixels() are straight RGBA. Null once closed.
    const gfx::ImageRef& image() const;
};

/// On the page and on each worker's thread.
void installVideoFrameGlobal();
/// Null for anything else; a closed one has no picture.
const HostVideoFrame* hostVideoFrameOf(Value v);
HostVideoFrame* hostVideoFrameOfMut(Value v);
Value makeVideoFrame(video::PictureRef picture, int64_t timestamp, std::optional<int64_t> duration);

/// Another of the same pixels, which no realm has yet: it may go to another
/// thread. wrapVideoFrame makes it a page's.
std::unique_ptr<HostVideoFrame> copyVideoFrame(const HostVideoFrame& frame);
Value wrapVideoFrame(std::unique_ptr<HostVideoFrame> frame);

}  // namespace bro::bronze_host
