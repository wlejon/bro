#pragma once

#include "bronze_host/host_builder.h"

namespace bro::dom {
class Document;
}

namespace bro::bronze_host {

/// requestVideoFrameCallback and cancelVideoFrameCallback.
void decorateVideoFrameCallbacks(ObjectBuilder& b);
/// Calls those whose video has a new picture; before the frame's
/// requestAnimationFrame callbacks, on the same clock.
void fireVideoFrameCallbacks(double nowMs);
/// Forgets a document's callbacks, or with null everyone's.
void clearVideoFrameCallbacks(const dom::Document* doc);

}  // namespace bro::bronze_host
