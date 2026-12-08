#pragma once

// Showing a file where it lives: the system's file browser opened on its
// folder with the file selected (bro.app.revealPath, docs/app-api.js).

#include <string>

namespace bro::platform {

/// Open the file browser on `path`'s folder with `path` selected: Finder
/// (`open -R`) on macOS, Explorer (`/select,`) on Windows, and on Linux the
/// freedesktop FileManager1 `ShowItems` call (Nautilus, Dolphin, Nemo, ...)
/// through `dbus-send`, else `xdg-open` on the folder. A folder is shown
/// itself. Detached; false with `err` set when nothing could be started or the
/// path does not exist.
bool revealPath(const std::string& path, std::string& err);

} // namespace bro::platform
