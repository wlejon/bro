#pragma once

// The app's icon in the system tray and the menu under it. Windows:
// desktop_tray_win.cpp; Linux: desktop_tray_linux.cpp; macOS, in the menu bar:
// desktop_tray_mac.mm. Elsewhere there is none, and setTray says so.

#include <functional>
#include <string>
#include <vector>

namespace bro::platform::desktop {

struct TrayMenuItem {
    std::string id;       // comes back with the click
    std::string label;
    bool separator = false;  // a line between items; the rest is unused
    bool checked = false;
    bool enabled = true;
    std::vector<TrayMenuItem> items;  // not empty: opens a menu of these, and is not itself clicked
};

struct TrayConfig {
    std::string icon;     // an image file (absolute path); empty for the app's own
    std::string appIcon;  // the app's own, where the program file holds none (Linux); may be empty
    std::string appId, appName;
    std::string tooltip;
    std::vector<TrayMenuItem> menu;
    bool clickable = false;  // a click on the icon itself is wanted; on macOS it otherwise opens the menu
};

/// Called on the main thread with the id of the menu item the user chose, or
/// "" for a click on the icon itself.
using TrayClickHandler = std::function<void(const std::string& id)>;

/// Puts the icon in the tray, or changes the one that is there. False when it
/// cannot be shown. Headless records it and shows nothing.
bool setTray(const TrayConfig& config, TrayClickHandler onClick);

/// Removes the icon; false when there was none.
bool removeTray();

/// Whether a tray icon is currently active.
bool hasTray();

/// Whether this desktop has a tray to put an icon in.
bool isTrayAvailable();

/// A click, as if the user made it: queued for pumpTrayEvents.
void simulateTrayClick(const std::string& id);

/// Runs the handler for each click since the last call. Main thread.
void pumpTrayEvents();

/// One platform's tray. Clicks go to queueTrayClick, from any thread.
namespace tray_native {
bool available();
bool show(const TrayConfig& config);
void hide();
}  // namespace tray_native

void queueTrayClick(std::string id);

}  // namespace bro::platform::desktop
