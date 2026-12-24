#include "platform/desktop_tray.h"
#include "platform/desktop_platform.h"
#include "util/main_loop_wake.h"

#include <mutex>
#include <utility>

namespace bro::platform::desktop {

namespace {

// Main thread.
bool s_hasTray = false;
TrayClickHandler s_onClick;

std::mutex s_clickMutex;
std::vector<std::string> s_clicks;

}  // namespace

bool isTrayAvailable() { return isHeadless() || tray_native::available(); }

bool setTray(const TrayConfig& config, TrayClickHandler onClick) {
    if (!isHeadless() && !tray_native::show(config)) return false;
    s_onClick = std::move(onClick);
    s_hasTray = true;
    return true;
}

bool removeTray() {
    if (!s_hasTray) return false;
    if (!isHeadless()) tray_native::hide();
    s_hasTray = false;
    s_onClick = nullptr;
    std::lock_guard<std::mutex> lock(s_clickMutex);
    s_clicks.clear();
    return true;
}

bool hasTray() { return s_hasTray; }

void queueTrayClick(std::string id) {
    {
        std::lock_guard<std::mutex> lock(s_clickMutex);
        s_clicks.push_back(std::move(id));
    }
    // A windowed loop asleep for want of work takes it now.
    util::wakeMainLoop();
}

void simulateTrayClick(const std::string& id) { queueTrayClick(id); }

void pumpTrayEvents() {
    std::vector<std::string> clicks;
    {
        std::lock_guard<std::mutex> lock(s_clickMutex);
        clicks.swap(s_clicks);
    }
    for (const std::string& id : clicks) {
        // Copied: the handler may set another tray, or remove this one.
        const TrayClickHandler handler = s_onClick;
        if (handler) handler(id);
    }
}

#if !defined(_WIN32) && !defined(__APPLE__) && !(defined(__linux__) && BRO_HAVE_BRODBUS)
namespace tray_native {
bool available() { return false; }
bool show(const TrayConfig&) { return false; }
void hide() {}
}  // namespace tray_native
#endif

}  // namespace bro::platform::desktop
