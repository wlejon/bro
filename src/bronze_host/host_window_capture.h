#pragma once

#include "embed/embed.h"

#include <cstdint>
#include <string>

namespace bro::bronze_host {

/// A Promise of one window's capture (captureScreen({ window })), taken on a
/// capture thread and settled by a frame pump (host_window_capture.cpp).
bronze::Value captureWindowAsync(uint64_t window, bool pixels);

/// A rectangle of the desktop (desktop coordinates), the display it was asked
/// by (-1 for all), whether to draw the pointer, and a PNG to write (or none).
struct DesktopGrab {
    int x = 0, y = 0, width = 0, height = 0;
    int display = -1;
    bool cursor = false;
    std::string path;
};

/// A Promise of the desktop's capture (captureScreen without { window }), taken
/// on the same capture thread.
bronze::Value captureDesktopAsync(const DesktopGrab& area, bool pixels);

}  // namespace bro::bronze_host
