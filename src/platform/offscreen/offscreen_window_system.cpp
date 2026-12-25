// The offscreen window system: windows that exist in this process alone.
// Every headless run uses it, so a page sees the same window, display and
// keyboard on any machine: one 1920x1080 display at 60 Hz, a scale of 1 and
// US-QWERTY, or the layout a test gives it. Style, limits and state are kept
// and read back; nothing is shown, focused or sent input. The services with no
// window behind them (the clipboard when asked for, power, URLs) are the
// native window system's.
//
// A window can have a Vulkan surface where the driver has
// VK_EXT_headless_surface, and the event loop waits and wakes, so a windowed
// run works here too (BRO_WINDOW_SYSTEM=offscreen on Linux).
#include "platform/backends.h"
#include "platform/displays.h"
#include "platform/event_loop.h"
#include "platform/keyboard.h"
#include "platform/window.h"
#include "util/log.h"

#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <optional>
#include <utility>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char*);

namespace bro::platform {

namespace {

constexpr uint32_t kDisplay = 1;
constexpr int kDisplayWidth = 1920, kDisplayHeight = 1080;

class OffscreenWindow final : public Window, private TextInput, private Cursor {
public:
    explicit OffscreenWindow(const WindowConfig& c)
        : m_id(nextId()), m_title(c.title), m_width(c.width), m_height(c.height), m_backend(c.backend),
          m_vsync(c.vsync), m_hidden(c.hidden), m_borderless(c.borderless), m_onTop(c.alwaysOnTop),
          m_transparent(c.transparent && c.backend == GraphicsBackend::Vulkan) {
        LOG_INFO("Created offscreen window \"%s\" (%ux%u)", m_title.c_str(), m_width, m_height);
    }

    uint32_t windowId() const override { return m_id; }
    GraphicsBackend backend() const override { return m_backend; }

    bool createVulkanSurface(VkInstance instance, VkSurfaceKHR* surface) override {
        auto create = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateHeadlessSurfaceEXT"));
        if (!create) {
            LOG_ERROR("Vulkan: an offscreen window needs VK_EXT_headless_surface, which this driver lacks");
            return false;
        }
        VkHeadlessSurfaceCreateInfoEXT info{};
        info.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
        return create(instance, &info, nullptr, surface) == VK_SUCCESS;
    }
    void setVSync(bool on) override { m_vsync = on; }
    bool vsyncPreference() const override { return m_vsync; }

    uint32_t getWidth() const override { return m_width; }
    uint32_t getHeight() const override { return m_height; }
    void setSize(uint32_t w, uint32_t h) override { m_width = w; m_height = h; }
    void getSize(int& w, int& h) const override { w = static_cast<int>(m_width); h = static_cast<int>(m_height); }
    void getSizeInPixels(int& w, int& h) const override { getSize(w, h); }
    float getPixelDensity() const override { return 1.0f; }
    float getDisplayScale() const override { return 1.0f; }
    void setWindowSize(uint32_t w, uint32_t h) override { setSize(w, h); }
    void setPosition(int x, int y) override { m_x = x; m_y = y; }
    void getPosition(int& x, int& y) const override { x = m_x; y = m_y; }
    void setMinimumSize(int w, int h) override { m_minW = std::max(0, w); m_minH = std::max(0, h); }
    void getMinimumSize(int& w, int& h) const override { w = m_minW; h = m_minH; }
    void setMaximumSize(int w, int h) override { m_maxW = std::max(0, w); m_maxH = std::max(0, h); }
    void getMaximumSize(int& w, int& h) const override { w = m_maxW; h = m_maxH; }

    void setTitle(const std::string& title) override { m_title = title; }
    std::string getTitle() const override { return m_title; }
    float getOpacity() const override { return m_opacity; }
    void setOpacity(float o) override { m_opacity = std::clamp(o, 0.0f, 1.0f); }
    void setResizable(bool) override {}
    void setBorderless(bool on) override { m_borderless = on; }
    bool isBorderless() const override { return m_borderless; }
    void setAlwaysOnTop(bool on) override { m_onTop = on; }
    bool isAlwaysOnTop() const override { return m_onTop; }
    void setFullscreen(bool on) override { m_fullscreen = on; }
    bool isFullscreen() const override { return m_fullscreen; }
    void minimize() override {}
    void maximize() override {}
    void restore() override {}
    bool isMinimized() const override { return false; }
    bool isMaximized() const override { return false; }
    bool isHidden() const override { return m_hidden; }
    void show() override { m_hidden = false; }
    void hide() override { m_hidden = true; }
    void sync() override {}
    void raise() override {}
    bool isFocused() const override { return false; }
    bool flash(bool) override { return true; }
    void setIcon(const std::string&) override {}
    bool setIconPixels(int w, int h, const uint8_t* rgba) override { return w > 0 && h > 0 && rgba; }

    bool isTransparent() const override { return m_transparent; }
    bool setClickThrough(bool on) override { m_clickThrough = on; return true; }
    bool isClickThrough() const override { return m_clickThrough; }

    uint32_t currentDisplay() const override { return kDisplay; }
    bool moveToDisplay(uint32_t id) override { return id == kDisplay; }

    TextInput& textInput() override { return *this; }
    Cursor& cursor() override { return *this; }
    NativeHandle nativeHandle() const override { return {}; }

private:
    static uint32_t nextId() {
        static uint32_t id = 0;
        return ++id;
    }
    void start() override {}
    void stop() override {}
    void setArea(int, int, int, int, int) override {}
    void setShape(CursorShape) override {}
    void setRelativeMode(bool) override {}
    void warp(float, float) override {}

    uint32_t m_id;
    std::string m_title;
    uint32_t m_width, m_height;
    int m_x = 0, m_y = 0, m_minW = 0, m_minH = 0, m_maxW = 0, m_maxH = 0;
    float m_opacity = 1.0f;
    GraphicsBackend m_backend;
    bool m_vsync, m_hidden, m_borderless, m_onTop, m_transparent;
    bool m_fullscreen = false, m_clickThrough = false;
};

class OffscreenEventLoop final : public EventLoop {
public:
    void pollEvents() override {}
    void setModalWindowEventHook(std::function<void()>) override {}
    bool canWaitEvents() const override { return true; }
    void waitEvents(double timeoutMs) override {
        std::unique_lock<std::mutex> lock(m_mu);
        const auto woken = [this] { return m_wake; };
        if (timeoutMs < 0.0) m_cv.wait(lock, woken);
        else m_cv.wait_for(lock, std::chrono::duration<double, std::milli>(timeoutMs), woken);
        m_wake = false;
    }
    void wake() override {
        {
            std::lock_guard<std::mutex> lock(m_mu);
            m_wake = true;
        }
        m_cv.notify_one();
    }

private:
    std::mutex m_mu;
    std::condition_variable m_cv;
    bool m_wake = false;
};

class OffscreenDisplays final : public Displays {
public:
    std::vector<DisplayInfo> list(const Window* window) override {
        DisplayInfo d;
        d.id = kDisplay;
        d.name = "Offscreen";
        d.width = d.workWidth = kDisplayWidth;
        d.height = d.workHeight = kDisplayHeight;
        d.refreshRate = 60.0f;
        d.isPrimary = true;
        d.isCurrent = window != nullptr;
        return {d};
    }
    std::vector<DisplayModeInfo> fullscreenModes(uint32_t id) override {
        if (id != kDisplay) return {};
        return {{kDisplayWidth, kDisplayHeight, 60.0f}, {1280, 720, 60.0f}};
    }
};

KeyLayout g_layout;  // setOffscreenKeyLayout

class OffscreenKeyboard final : public Keyboard {
public:
    KeyMods modState() override { return kmod::None; }
    Keycode eventKeycode(Scancode s) override { return layoutKeycode(s, kmod::None); }
    Keycode layoutKeycode(Scancode s, KeyMods mods) override {
        const auto key = g_layout.find(s);
        if (key == g_layout.end()) return defaultKeyFromScancode(s, mods);
        return keycodeOfTyped(s, mods, at(key->second, mods).character,
                              at(key->second, static_cast<KeyMods>(mods | kmod::LShift)).character);
    }
    std::optional<TypedKey> typedKey(Scancode s, KeyMods mods) override {
        const auto key = g_layout.find(s);
        if (key == g_layout.end()) return std::nullopt;
        const TypedKey typed = at(key->second, mods);
        return typed.character ? std::optional(typed) : std::nullopt;
    }
    Scancode scancodeFromKey(Keycode key, KeyMods* mods) override {
        return g_layout.empty() ? defaultScancodeFromKey(key, mods) : findKeyInLayout(*this, key, mods);
    }

private:
    static TypedKey at(const std::array<TypedKey, 4>& key, KeyMods mods) {
        // Caps Lock is Shift for a letter: a key whose two characters are the
        // two cases of one.
        const uint32_t small = key[0].character, capital = key[1].character;
        const bool letter = capital + 0x20 == small && ((small >= 'a' && small <= 'z') || small >= 0xE0);
        const bool shift = ((mods & kmod::Shift) != 0) != (letter && (mods & kmod::Caps));
        if ((mods & kmod::Mode) && key[shift ? 3 : 2].character) return key[shift ? 3 : 2];
        return key[shift ? 1 : 0];
    }
};

class OffscreenWindowSystem final : public WindowSystem {
public:
    const char* name() const override { return "offscreen"; }
    std::string driverName() const override { return "offscreen"; }
    std::unique_ptr<Window> createWindow(const WindowConfig& c) override {
        return std::make_unique<OffscreenWindow>(c);
    }
    std::unique_ptr<EventLoop> createEventLoop() override { return std::make_unique<OffscreenEventLoop>(); }
    void pumpEvents() override {}
    std::vector<std::string> vulkanInstanceExtensions() override {
        return {VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME};
    }
    Displays& displays() override { return m_displays; }
    Keyboard& keyboard() override { return m_keyboard; }
    Clipboard& clipboard() override { return nativeWindowSystem().clipboard(); }
    DialogBackend& dialogs() override { return nativeWindowSystem().dialogs(); }
    SystemInfo& systemInfo() override { return nativeWindowSystem().systemInfo(); }
    Gamepads& gamepads() override { return nativeWindowSystem().gamepads(); }

private:
    OffscreenDisplays m_displays;
    OffscreenKeyboard m_keyboard;
};

}  // namespace

void setOffscreenKeyLayout(KeyLayout layout) { g_layout = std::move(layout); }

WindowSystem& offscreenWindowSystem() {
    static OffscreenWindowSystem s;
    return s;
}

}  // namespace bro::platform
