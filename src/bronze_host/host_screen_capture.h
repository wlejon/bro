#pragma once

#include "embed/embed.h"

#include <string>

namespace bro::bronze_host {

/// bro.window.captureDisplays, captureWindows and the desktop capture behind
/// bro.window.captureScreen(options) (host_screen_capture.cpp).
void installBroWindowScreenCapture(bronze::Value broWin);

/// An Error with `message` and a `code` ('EACCES', 'EIO', ...).
bronze::Value screenCaptureError(const std::string& message, const char* code);

}  // namespace bro::bronze_host
