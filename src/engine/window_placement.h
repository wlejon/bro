#pragma once

// Where each app's window was (docs/settings.md "Window"): its position,
// size and whether it was maximized, kept per app in window.placement when it
// closes and given back when it opens, while window.remember is on (its
// position only where a display still shows it: WindowConfig::onScreenOnly).
// window.onTop keeps it above other windows, over what the app asks.

#include "platform/window.h"

#include <string>

namespace bro::engine {

class Settings;

struct WindowPlacement {
    int x = 0, y = 0, width = 0, height = 0;
    bool maximized = false;
    bool valid = false;
};

void defineWindowDefaults(Settings& settings);

/// The kept placement, if remembering is on and one was kept.
WindowPlacement readWindowPlacement(const Settings& settings);
/// "x,y,w,h,max" text, and back.
std::string placementText(const WindowPlacement& p);
WindowPlacement parsePlacement(const std::string& text);

/// The window's placement now (its restored size and position if maximized).
WindowPlacement currentPlacement(platform::Window& w);

/// window.onTop: -1 the app's own, 0 never, 1 always.
int windowOnTop(const Settings& settings);

} // namespace bro::engine
