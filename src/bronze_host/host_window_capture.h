#pragma once

#include "embed/embed.h"

#include <cstdint>

namespace bro::bronze_host {

/// A Promise of one window's capture (captureScreen({ window })), taken on a
/// capture thread and settled by a frame pump (host_window_capture.cpp).
bronze::Value captureWindowAsync(uint64_t window, bool pixels);

}  // namespace bro::bronze_host
