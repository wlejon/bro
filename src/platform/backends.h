#pragma once
// The window systems compiled into bro_platform. Internal to src/platform:
// everything else selects one with selectWindowSystem().

#include "platform/window_system.h"

namespace bro::platform {

/// The OS's own: Win32 on Windows (win32/), Cocoa on macOS (cocoa/), Wayland
/// on Linux (wayland/). Made without a display to show windows on, Linux's
/// still answers the services that need none.
WindowSystem& nativeWindowSystem();

/// Windows that exist in this process alone (offscreen/): every headless run's.
WindowSystem& offscreenWindowSystem();

#if defined(__linux__)
/// DRM (drm_window_system.cpp): no desktop windows; bro presents through KMS
/// and reads libinput itself. Services that need no window are the ones
/// Wayland has (linux/).
WindowSystem& drmWindowSystem();
#endif

}  // namespace bro::platform
