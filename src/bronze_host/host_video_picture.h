#pragma once

#include "bronze_host/host_builder.h"
#include "gfx/paint.h"

namespace bro::dom {
class Document;
class Element;
}
namespace bro::layout {
class ElVideo;
}

namespace bro::bronze_host {

/// The picture a <video> shows now, for a canvas to draw: its own planes, which
/// the GPU turns into colours, and the same image for as long as it is shown.
/// As decoded: a turned one (ElVideo::videoRotation) is still to be turned.
/// Null before the first.
gfx::ImageRef videoPicture(layout::ElVideo& video);

/// requestVideoFrameCallback and cancelVideoFrameCallback.
void decorateVideoFrameCallbacks(ObjectBuilder& b);
/// Calls those whose video has a new picture; before the frame's
/// requestAnimationFrame callbacks, on the same clock.
void fireVideoFrameCallbacks(double nowMs);
/// Forgets a document's callbacks, or with null everyone's.
void clearVideoFrameCallbacks(const dom::Document* doc);

}  // namespace bro::bronze_host
