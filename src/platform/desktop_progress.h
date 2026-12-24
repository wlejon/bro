#pragma once

#include <cstdint>

namespace bro::platform { class Window; }

namespace bro::platform::desktop {

enum class ProgressState : int32_t {
    None = 0,
    Normal = 1,
    Error = 2,
    Indeterminate = 3,
    Paused = 4
};

/// Sets the taskbar's progress indicator (macOS: a bar on the Dock icon).
/// False where there is none to set.
bool setTaskbarProgress(const Window* window, ProgressState state, int value);

#ifdef __APPLE__
bool showDockProgress(ProgressState state, int value);  // desktop_progress_mac.mm
#endif

/// Headless inspection and query.
ProgressState getHeadlessProgressState();
int getHeadlessProgressValue();

} // namespace bro::platform::desktop
