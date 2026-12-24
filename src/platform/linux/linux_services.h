#pragma once
// The desktop services a Linux bro has whichever window system draws it:
// Wayland's and the DRM one's both answer with these. Internal to
// src/platform.

#include "platform/dialogs.h"
#include "platform/gamepads.h"
#include "platform/system_info.h"

#include <string>

namespace bro::platform {

class EventLoop;

/// Power from sysfs, the theme from the desktop portal, URLs through
/// xdg-open.
SystemInfo& linuxSystemInfo();
/// What `root` (/sys/class/power_supply) says about the machine's batteries.
PowerInfo readPowerSupplies(const std::string& root);

/// File dialogs through xdg-desktop-portal; message boxes, which the portal
/// does not have, through zenity or kdialog.
DialogBackend& linuxDialogs();

/// Controllers through evdev (/dev/input/event*).
Gamepads& linuxGamepads();
/// Hand what the controllers did since the last call to `loop`; nothing
/// before linuxGamepads().start().
void pollLinuxGamepads(EventLoop& loop);

/// The OS light/dark preference from the XDG desktop portal
/// (org.freedesktop.appearance color-scheme): 1 dark, 2 light, 0 none / no
/// portal. Read on a background thread; `changed` is set when it flips.
int portalColorScheme();
bool portalColorSchemeChanged();

}  // namespace bro::platform
