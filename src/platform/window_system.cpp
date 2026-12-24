#include "platform/window_system.h"

#include "platform/backends.h"
#include "platform/clipboard.h"
#include "platform/desktop_platform.h"
#include "platform/displays.h"
#include "platform/event_loop.h"
#include "platform/gamepads.h"
#include "platform/keyboard.h"
#include "platform/system_info.h"
#include "platform/window.h"
#include "util/log.h"
#include "util/page_pump.h"
#if defined(_WIN32)
#include "platform/win32/win32_backend.h"
#endif

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>

namespace bro::platform {

namespace {
WindowSystem* g_active = nullptr;
}  // namespace

#if !BRO_HAVE_WAYLAND_BACKEND
WindowSystem* waylandWindowSystem(std::string* why) {
    if (why) *why = "this build has no Wayland window system (browl, xkbcommon)";
    return nullptr;
}
#endif

bool selectWindowSystem(WindowSystemKind kind) {
    WindowSystem* next = nullptr;
    bool ok = true;
    switch (kind) {
        case WindowSystemKind::Native: next = &nativeWindowSystem(); break;
        case WindowSystemKind::Offscreen:
            next = &offscreenWindowSystem();
#if defined(_WIN32)
            // Screen capture sees physical pixels, and waits are to the ms.
            win32::setupProcess();
#endif
            break;
        case WindowSystemKind::Drm:
#if defined(_WIN32) || defined(__APPLE__)
            LOG_WARN("Window system: DRM is Linux's");
            next = &nativeWindowSystem();
            ok = false;
#else
            next = &drmWindowSystem();
#endif
            break;
        case WindowSystemKind::Wayland: {
            std::string why;
            next = waylandWindowSystem(&why);
            if (!next) {
                LOG_INFO("Wayland window system unavailable (%s); using %s", why.c_str(), nativeWindowSystem().name());
                next = &nativeWindowSystem();
                ok = false;
            }
            break;
        }
    }
    if (g_active != next) LOG_INFO("Window system: %s", next->name());
    g_active = next;
    return ok;
}

void selectDesktopWindowSystem() {
    const char* force = std::getenv("BRO_WINDOW_SYSTEM");
    const std::string forced = force ? force : "";
    if (forced == "offscreen") {
#if defined(_WIN32)
        win32::setKeepHidden(true);
        selectWindowSystem(WindowSystemKind::Native);
#else
        selectWindowSystem(WindowSystemKind::Offscreen);
#endif
        return;
    }
#if defined(__linux__)
    const char* wl = std::getenv("WAYLAND_DISPLAY");
    if (forced == "wayland" || (forced.empty() && wl && *wl)) {
        selectWindowSystem(WindowSystemKind::Wayland);
        return;
    }
#endif
    if (!forced.empty() && forced != "wayland" && forced != "native")
        LOG_WARN("BRO_WINDOW_SYSTEM=%s: unknown (native, wayland, offscreen)", forced.c_str());
    selectWindowSystem(WindowSystemKind::Native);
}

const std::string& launchActivationToken() {
    static const std::string token = [] {
        std::string t;
        if (const char* env = std::getenv("XDG_ACTIVATION_TOKEN")) t = env;
#ifndef _WIN32
        unsetenv("XDG_ACTIVATION_TOKEN");
#endif
        return t;
    }();
    return token;
}

WindowSystem& windowSystem() {
    if (!g_active) g_active = &nativeWindowSystem();
    return *g_active;
}

void pumpEvents() {
    util::setPageThreadInOsPump(true);
    windowSystem().pumpEvents();
    util::setPageThreadInOsPump(false);
    util::notePagePump();
}

std::unique_ptr<Window> createWindow(const WindowConfig& config) {
    return windowSystem().createWindow(config);
}

Displays& displays() { return windowSystem().displays(); }
Keyboard& keyboard() { return windowSystem().keyboard(); }
// Headless is a test harness: its copies and pastes stay in the process, so
// a test is deterministic and never eats (or reads) the developer's clipboard.
Clipboard& clipboard() {
    if (desktop::isHeadless()) {
        static const bool system = [] {
            const char* e = std::getenv("BRO_HEADLESS_SYSTEM_CLIPBOARD");
            return e && std::strcmp(e, "1") == 0;
        }();
        if (!system) return localClipboard();
    }
    return windowSystem().clipboard();
}
SystemInfo& systemInfo() { return windowSystem().systemInfo(); }
Gamepads& gamepads() { return windowSystem().gamepads(); }

Scancode findKeyInLayout(Keyboard& layout, Keycode key, KeyMods* mods) {
    if (mods) *mods = kmod::None;
    if ((key & (kScancodeMask | kExtendedMask)) || key == kc::Unknown) return defaultScancodeFromKey(key, mods);
    for (KeyMods m : {kmod::None, kmod::LShift}) {
        auto types = [&](Scancode s) {
            if (layout.layoutKeycode(s, m) != key) return false;
            if (mods) *mods = m;
            return true;
        };
        for (Scancode s = sc::A; s < sc::CapsLock; ++s)
            if (types(s)) return s;
        for (Scancode s : {sc::NonUsBackslash, sc::International1, sc::International3})
            if (types(s)) return s;
    }
    return defaultScancodeFromKey(key, mods);
}

bool setClipboardText(const std::string& text) { return clipboard().setText(text); }
std::string getClipboardText(bool* ok) { return clipboard().getText(ok); }

// --- Window: the parts every backend shares ---

float Window::getDevicePixelRatio() const {
#if defined(__APPLE__) || defined(_WIN32)
    return getPixelDensity();
#else
    return getDisplayScale();
#endif
}

std::vector<DisplayInfo> Window::getDisplays() const { return displays().list(this); }

std::vector<DisplayModeInfo> Window::getDisplayModes() const {
    const uint32_t id = currentDisplay();
    if (!id) return {};
    return displays().fullscreenModes(id);
}

// --- EventLoop: the frame loop around a backend's pollEvents ---

void EventLoop::updateTiming() {
    const uint64_t now = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    if (m_lastFrameTime == 0) {
        m_lastFrameTime = now;
        m_deltaTime = 0.0f;
        return;
    }
    m_deltaTime = static_cast<float>(static_cast<double>(now - m_lastFrameTime) / 1e9);
    m_lastFrameTime = now;
}

void EventLoop::run(std::function<void(float deltaTime)> perFrame) {
    m_quit = false;
    m_lastFrameTime = 0;

    LOG_INFO("Event loop started");

    while (!m_quit) {
        updateTiming();
        pollEvents();

        if (!m_quit && perFrame) {
            perFrame(m_deltaTime);
        }
    }

    LOG_INFO("Event loop ended");
}

}  // namespace bro::platform
