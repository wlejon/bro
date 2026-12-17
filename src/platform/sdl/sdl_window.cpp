#include "platform/sdl/sdl_window.h"
#include "platform/sdl/sdl_runtime.h"
#include "platform/sdl/sdl_drag.h"
#include "platform/sdl/sdl_click_through.h"
#include "platform/desktop_platform.h"
#include "platform/window_fit.h"
#include "util/log.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include "broimage/decode.h"
#include <algorithm>
#include <cstdlib>
#include <stdexcept>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#include <dxgi1_2.h>
#include <cstring>
#endif

namespace bro::platform {

namespace {

// SDL window coordinates per CSS px for a window on a display of `scale`:
// on Windows, where they are physical pixels, the display scale (unless
// BRO_WINDOWS_DPI_SCALE=0, or the window stands in for the offscreen driver);
// elsewhere 1 (macOS gives points, and the pixel density does the rest).
float windowsContentScale(bool keepHidden, float scale) {
#if defined(_WIN32)
    static const bool off = [] {
        const char* v = std::getenv("BRO_WINDOWS_DPI_SCALE");
        return v && v[0] == '0';
    }();
    if (off || keepHidden || !(scale > 0.0f)) return 1.0f;
    return std::clamp(scale, 0.5f, 8.0f);
#else
    (void)keepHidden;
    (void)scale;
    return 1.0f;
#endif
}

#if defined(_WIN32)
// A window whose page scales with its display keeps its size in CSS px when
// it moves to a display of another scale, as a DPI-aware Windows app keeps
// its size in points: 1000x700 at 100% is 1500x1050 at 150%. SDL keeps the
// window's pixels instead (it answers WM_GETDPISCALEDSIZE with the same
// client size and applies that on WM_DPICHANGED), which leaves the page the
// scale's ratio less room. These two messages are answered here before SDL
// sees them: the system scales the window linearly, during a drag too, and
// the rect it suggests is the window's.
constexpr const wchar_t* kDpiProcProp = L"bro.dpi.proc";

LRESULT CALLBACK keepCssSizeProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    const auto prev = reinterpret_cast<WNDPROC>(GetPropW(hwnd, kDpiProcProp));
    switch (msg) {
        case WM_GETDPISCALEDSIZE:
            return FALSE;  // the system's linear scaling
        case WM_DPICHANGED: {
            const RECT* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(prev));
            RemovePropW(hwnd, kDpiProcProp);
            break;
        default:
            break;
    }
    return prev ? CallWindowProcW(prev, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

void keepCssSizeAcrossDisplays(HWND hwnd) {
    if (!hwnd || GetPropW(hwnd, kDpiProcProp)) return;
    const LONG_PTR prev = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
    SetPropW(hwnd, kDpiProcProp, reinterpret_cast<HANDLE>(prev));
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&keepCssSizeProc));
}
#endif

SDL_WindowFlags baseWindowFlags(GraphicsBackend backend) {
    SDL_WindowFlags flags = backend == GraphicsBackend::Vulkan ? SDL_WINDOW_VULKAN : 0;
#ifdef __APPLE__
    flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
#endif
    return flags;
}

// The app's identity for the desktop, before its first window maps: the
// Wayland app_id / X11 WM_CLASS through SDL's hint, the taskbar grouping id
// on Windows. Set once; a process is one app.
void applyAppId(const std::string& appId) {
    static bool applied = false;
    if (appId.empty() || applied) return;
    applied = true;
    SDL_SetHint(SDL_HINT_APP_ID, appId.c_str());
#if defined(_WIN32)
    const int n = MultiByteToWideChar(CP_UTF8, 0, appId.c_str(), -1, nullptr, 0);
    std::wstring wide(static_cast<size_t>(n > 0 ? n : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, appId.c_str(), -1, wide.data(), n);
    SetCurrentProcessExplicitAppUserModelID(wide.c_str());
#endif
}

} // namespace

SdlWindow::SdlWindow(const WindowConfig& cfg)
    : m_title(cfg.title), m_width(cfg.width), m_height(cfg.height), m_vsyncPref(cfg.vsync),
      m_alwaysOnTop(cfg.alwaysOnTop), m_borderless(cfg.borderless), m_backend(cfg.backend)
{
    applyAppId(cfg.appId);

    // SDL library lifetime is refcounted across all windows (SdlRuntime).
    if (!SdlRuntime::acquire()) {
        throw std::runtime_error(std::string("SDL_Init failed: ") + SDL_GetError());
    }

    SDL_WindowFlags flags = baseWindowFlags(m_backend);
    // Standing in for the offscreen driver (SdlRuntime::offscreenFallback):
    // a real window that is never shown, but otherwise the one asked for.
    m_keepHidden = SdlRuntime::offscreenFallback();
    if (cfg.hidden) {
        flags |= SDL_WINDOW_HIDDEN;
    } else if (cfg.resizable) {
        flags |= SDL_WINDOW_RESIZABLE;
    }
    if (m_keepHidden) flags |= SDL_WINDOW_HIDDEN;
    if (cfg.borderless) {
        SDL_SetHint("SDL_BORDERLESS_WINDOWED_STYLE", "0");
        SDL_SetHint("SDL_BORDERLESS_RESIZABLE_STYLE", "0");
        flags |= SDL_WINDOW_BORDERLESS;
    }
    if (cfg.alwaysOnTop) flags |= SDL_WINDOW_ALWAYS_ON_TOP;
    // Per-pixel alpha (Window::isTransparent): SDL makes the window one the
    // desktop composites with its alpha (DWM blur-behind with an empty blur
    // region on Windows, an ARGB visual on X11, a non-opaque NSWindow and
    // CAMetalLayer on macOS); the swapchain then presents premultiplied.
    // Vulkan only: the software present fills black under its frame.
    m_transparent = cfg.transparent && m_backend == GraphicsBackend::Vulkan;
    if (cfg.transparent && !m_transparent && !cfg.hidden)
        LOG_WARN("Transparent window: needs the GPU (Vulkan) presentation; this one is opaque");
    if (m_transparent) flags |= SDL_WINDOW_TRANSPARENT;

    // The size asked for is CSS px: in window coordinates at the scale of the
    // display it opens on (the primary; corrected below if it is another).
    m_cssScale = windowsContentScale(m_keepHidden, SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay()));
    m_window = SDL_CreateWindow(cfg.title.c_str(), toWindowUnits(cfg.width), toWindowUnits(cfg.height), flags);
    if (!m_window) {
        const std::string err = SDL_GetError();
        LOG_ERROR("Failed to create SDL window: %s", err.c_str());
        SdlRuntime::release();
        throw std::runtime_error("SDL_CreateWindow failed: " + err);
    }

#if defined(_WIN32)
    HWND hwnd = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(m_window),
                                             SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    if (hwnd && cfg.borderless) {
        LONG style = GetWindowLongW(hwnd, GWL_STYLE);
        style &= ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU);
        style |= WS_POPUP;
        SetWindowLongW(hwnd, GWL_STYLE, style);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    // Scaled with its display (not BRO_WINDOWS_DPI_SCALE=0, not the offscreen stand-in).
    if (hwnd && windowsContentScale(m_keepHidden, 2.0f) != 1.0f) keepCssSizeAcrossDisplays(hwnd);
#endif

    // Placement only for a visible window: where a hidden window "is" depends
    // on the desktop the process runs on, and headless tests must stay
    // desk-independent (the offscreen stand-in included).
    if (!cfg.hidden && !m_keepHidden) {
        bool useXY = cfg.x != WindowConfig::kPosUnset && cfg.y != WindowConfig::kPosUnset;
        int posX = cfg.x, posY = cfg.y;
        if (useXY && cfg.onScreenOnly) {
            useXY = false;
            const int cx = cfg.x + toWindowUnits(m_width) / 2, ty = cfg.y + 8;
            SDL_Rect on{};
            int count = 0;
            if (SDL_DisplayID* ids = SDL_GetDisplays(&count)) {
                for (int i = 0; i < count && !useXY; i++) {
                    SDL_Rect r{};
                    if (SDL_GetDisplayUsableBounds(ids[i], &r) &&
                        cx >= r.x && cx < r.x + r.w && ty >= r.y && ty < r.y + r.h) {
                        useXY = true;
                        on = r;
                    }
                }
                SDL_free(ids);
            }
            if (!useXY) LOG_INFO("Window: %d,%d is on no display now; placing it as usual", cfg.x, cfg.y);
            // A kept place shows the whole window, title bar ends included: a
            // size kept from a larger display (or a scale since changed) fits
            // the work area it opens on, and a window hanging off its edge
            // slides back onto it.
            if (useXY && !cfg.borderless) {
                FrameBorders b;
                SDL_GetWindowBordersSize(m_window, &b.top, &b.left, &b.bottom, &b.right);
                const int wantW = toWindowUnits(m_width), wantH = toWindowUnits(m_height);
                const ClientRect fit = fitOnWorkArea({on.x, on.y, on.w, on.h}, b, {posX, posY, wantW, wantH});
                if (fit.w != wantW || fit.h != wantH) {
                    LOG_INFO("Window: kept size %dx%d fits the display as %dx%d", wantW, wantH, fit.w, fit.h);
                    SDL_SetWindowSize(m_window, fit.w, fit.h);
                    m_width = static_cast<uint32_t>(std::lround(fit.w / m_cssScale));
                    m_height = static_cast<uint32_t>(std::lround(fit.h / m_cssScale));
                }
                posX = fit.x;
                posY = fit.y;
            }
        }
        // Clamp to the display's usable area so the whole window — title bar
        // and borders included — fits on screen, then center it.
        if (cfg.fitToWorkArea && !cfg.borderless && !useXY) {
            SDL_DisplayID disp = SDL_GetDisplayForWindow(m_window);
            SDL_Rect usable{};
            if (disp && SDL_GetDisplayUsableBounds(disp, &usable)) {
                int top = 0, left = 0, bottom = 0, right = 0;
                SDL_GetWindowBordersSize(m_window, &top, &left, &bottom, &right);
                // In window coordinates (the display's), m_width / m_height being CSS px.
                int maxW = usable.w - left - right;
                int maxH = usable.h - top - bottom;
                const int wantW = toWindowUnits(m_width), wantH = toWindowUnits(m_height);
                int clampedW = std::min<int>(wantW, std::max(1, maxW));
                int clampedH = std::min<int>(wantH, std::max(1, maxH));
                if (clampedW != wantW || clampedH != wantH) {
                    LOG_INFO("Clamped window from %dx%d to %dx%d to fit display %dx%d",
                             wantW, wantH, clampedW, clampedH, usable.w, usable.h);
                    SDL_SetWindowSize(m_window, clampedW, clampedH);
                    m_width = static_cast<uint32_t>(std::lround(clampedW / m_cssScale));
                    m_height = static_cast<uint32_t>(std::lround(clampedH / m_cssScale));
                }
                SDL_SetWindowPosition(m_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
            }
        }
        if (useXY) {
            SDL_SetWindowPosition(m_window, posX, posY);
        } else if (cfg.displayId != 0) {
            moveToDisplay(cfg.displayId);
        }
    }

    SDL_SetPointerProperty(SDL_GetWindowProperties(m_window), "bro.sdl_window", this);
    const float openedAt = m_cssScale;
    refreshDisplayScale();
    // Opened on a display of another scale (cfg.x / cfg.y, displayId): the CSS size at its scale.
    if (m_cssScale != openedAt) SDL_SetWindowSize(m_window, toWindowUnits(m_width), toWindowUnits(m_height));

    LOG_INFO("Created window \"%s\" (%ux%u) with %s, %.2f window units per CSS px",
             cfg.title.c_str(), cfg.width, cfg.height,
             m_backend == GraphicsBackend::Vulkan ? "Vulkan" : "software presentation", m_cssScale);
}

SdlWindow::~SdlWindow() {
    m_clickThrough.reset();  // its tracker thread watches this window
    for (SDL_Cursor*& c : m_cursors) {
        if (c) {
            SDL_DestroyCursor(c);
            c = nullptr;
        }
    }
    if (m_window) {
        SDL_SetPointerProperty(SDL_GetWindowProperties(m_window), "bro.sdl_window", nullptr);
        SDL_DestroyWindow(m_window);
        m_window = nullptr;
    }
    SdlRuntime::release();
}

SDL_Window* sdlWindowOf(const Window* window) {
    auto* w = dynamic_cast<const SdlWindow*>(window);
    return w ? w->sdlWindow() : nullptr;
}

void sdlRefreshWindowDisplayScale(uint32_t windowId) {
    if (SDL_Window* w = SDL_GetWindowFromID(windowId)) {
        auto* self = static_cast<SdlWindow*>(
            SDL_GetPointerProperty(SDL_GetWindowProperties(w), "bro.sdl_window", nullptr));
        if (self) self->refreshDisplayScale();
    }
}

uint32_t SdlWindow::windowId() const {
    return static_cast<uint32_t>(SDL_GetWindowID(m_window));
}

bool SdlWindow::startDrag(const DragSource& drag) {
    if (m_keepHidden || !m_window) return false;
    return sdlQueueDrag(m_window, windowId(), drag);
}

bool SdlWindow::createVulkanSurface(VkInstance instance, VkSurfaceKHR* surface) {
    if (!SDL_Vulkan_CreateSurface(m_window, instance, nullptr, surface)) {
        LOG_ERROR("SDL_Vulkan_CreateSurface failed: %s", SDL_GetError());
        return false;
    }
    return true;
}

bool SdlWindow::displayAdapterLuid(uint8_t luid[8]) const {
#if defined(_WIN32)
    HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(m_window),
                                                         SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!hwnd) return false;
    HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) return false;
    bool found = false;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT a = 0; !found && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
        IDXGIOutput* output = nullptr;
        for (UINT o = 0; !found && adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
            DXGI_OUTPUT_DESC od{};
            if (SUCCEEDED(output->GetDesc(&od)) && od.Monitor == monitor) {
                DXGI_ADAPTER_DESC1 ad{};
                if (SUCCEEDED(adapter->GetDesc1(&ad))) {
                    static_assert(sizeof(ad.AdapterLuid) == 8);
                    std::memcpy(luid, &ad.AdapterLuid, 8);
                    found = true;
                }
            }
            output->Release();
        }
        adapter->Release();
    }
    factory->Release();
    return found;
#else
    (void)luid;
    return false;
#endif
}

void SdlWindow::getSize(int& w, int& h) const {
    w = h = 0;
    SDL_GetWindowSize(m_window, &w, &h);
    w = toCss(w);
    h = toCss(h);
}

void SdlWindow::getSizeInPixels(int& w, int& h) const {
    w = h = 0;
    SDL_GetWindowSizeInPixels(m_window, &w, &h);
}

float SdlWindow::getPixelDensity() const {
    // Drawable pixels per CSS px: SDL's per window coordinate, times the window coordinates per CSS px.
    float density = SDL_GetWindowPixelDensity(m_window);
    return (density > 0.0f ? density : 1.0f) * m_cssScale;
}

void SdlWindow::refreshDisplayScale() {
    float scale = m_window ? SDL_GetWindowDisplayScale(m_window) : 0.0f;
    if (scale <= 0.0f && m_window) {
        SDL_DisplayID disp = SDL_GetDisplayForWindow(m_window);
        if (disp) scale = SDL_GetDisplayContentScale(disp);
    }
    m_displayScale = scale > 0.0f ? scale : 1.0f;
    m_cssScale = windowsContentScale(m_keepHidden, m_displayScale);
    if (m_window) SDL_SetFloatProperty(SDL_GetWindowProperties(m_window), "bro.css_scale", m_cssScale);
}

float sdlCssScale(SDL_Window* window) {
    return window ? SDL_GetFloatProperty(SDL_GetWindowProperties(window), "bro.css_scale", 1.0f) : 1.0f;
}

float sdlCssScaleOf(uint32_t windowId) {
    return sdlCssScale(SDL_GetWindowFromID(static_cast<SDL_WindowID>(windowId)));
}

float SdlWindow::getDisplayScale() const {
    return m_displayScale > 0.0f ? m_displayScale : 1.0f;
}

void SdlWindow::raise() {
    if (!SDL_RaiseWindow(m_window)) {
        LOG_INFO("SDL_RaiseWindow failed: %s", SDL_GetError());
    }
}

void SdlWindow::setTitle(const std::string& title) {
    m_title = title;
    SDL_SetWindowTitle(m_window, title.c_str());
}

std::string SdlWindow::getTitle() const {
    if (const char* t = SDL_GetWindowTitle(m_window)) return std::string(t);
    return m_title;
}

// The requested opacity is the window's opacity: a video driver without
// per-window opacity (the dummy driver headless Linux runs on) ignores the
// request, and reading SDL back would report 1.0 for a value never refused.
float SdlWindow::getOpacity() const {
    return m_opacity;
}

void SdlWindow::setOpacity(float opacity) {
    m_opacity = std::max(0.0f, std::min(1.0f, opacity));
    SDL_SetWindowOpacity(m_window, m_opacity);
    if (m_clickThrough) m_clickThrough->restyle();
}

bool SdlWindow::setClickThrough(bool on) {
    if (on == m_clickThroughOn) return true;
    if (on && !m_clickThrough) {
        if (m_keepHidden || desktop::isHeadless()) {
            // Never shown, so nothing beneath to pass input to: the flag
            // reads back and the region is still kept.
            m_clickThroughOn = true;
            return true;
        }
        m_clickThrough = SdlClickThrough::create(m_window);
        if (!m_clickThrough) return false;
        if (m_clickThrough->wantsRegion()) m_clickThrough->setRegion(m_inputRegion);
        else m_clickThrough->setTest(m_inputTest);
    }
    m_clickThroughOn = on;
    if (m_clickThrough) m_clickThrough->setEnabled(on);
    return true;
}

bool SdlWindow::wantsInputRegion() const {
    return m_clickThrough && m_clickThrough->wantsRegion();
}

void SdlWindow::setInputRegion(const std::vector<WindowRect>& rects) {
    if (rects == m_inputRegion) return;
    m_inputRegion = rects;
    if (m_clickThrough && m_clickThrough->wantsRegion()) m_clickThrough->setRegion(m_inputRegion);
}

void SdlWindow::setInputTest(std::function<bool(float x, float y)> takesInput) {
    m_inputTest = std::move(takesInput);
    if (m_clickThrough && !m_clickThrough->wantsRegion()) m_clickThrough->setTest(m_inputTest);
}

void SdlWindow::refreshInputTest() {
    if (m_clickThrough && m_clickThroughOn) m_clickThrough->refresh();
}

void SdlWindow::applyClickThrough() {
    if (m_clickThrough) m_clickThrough->apply();
}

void sdlApplyClickThrough() {
    int count = 0;
    SDL_Window** windows = SDL_GetWindows(&count);
    if (!windows) return;
    for (int i = 0; i < count; ++i) {
        auto* self = static_cast<SdlWindow*>(
            SDL_GetPointerProperty(SDL_GetWindowProperties(windows[i]), "bro.sdl_window", nullptr));
        if (self && self->isClickThrough()) self->applyClickThrough();
    }
    SDL_free(windows);
}

bool SdlWindow::isFocused() const {
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

bool SdlWindow::flash(bool on) {
    m_flashing = on;
    if (desktop::isHeadless()) return true;
    return SDL_FlashWindow(m_window, on ? SDL_FLASH_UNTIL_FOCUSED : SDL_FLASH_CANCEL);
}

void SdlWindow::setFullscreen(bool fullscreen) {
    m_fullscreen = fullscreen;
    if (!SDL_SetWindowFullscreen(m_window, fullscreen)) {
        LOG_ERROR("Failed to set fullscreen: %s", SDL_GetError());
    }
}

void SdlWindow::setResizable(bool resizable) {
    if (!SDL_SetWindowResizable(m_window, resizable)) {
        LOG_ERROR("Failed to set resizable: %s", SDL_GetError());
    }
}

void SdlWindow::setWindowSize(uint32_t width, uint32_t height) {
    if (!SDL_SetWindowSize(m_window, toWindowUnits(width), toWindowUnits(height))) {
        LOG_ERROR("Failed to set window size: %s", SDL_GetError());
    }
    m_width = width;
    m_height = height;
}

void SdlWindow::setBorderless(bool borderless) {
    m_borderless = borderless;
    if (!SDL_SetWindowBordered(m_window, !borderless)) {
        LOG_ERROR("Failed to set borderless: %s", SDL_GetError());
    }
}

bool SdlWindow::isBorderless() const {
    return m_borderless;
}

void SdlWindow::setAlwaysOnTop(bool onTop) {
    m_alwaysOnTop = onTop;
    if (!SDL_SetWindowAlwaysOnTop(m_window, onTop)) {
        LOG_ERROR("Failed to set always-on-top: %s", SDL_GetError());
    }
}

bool SdlWindow::isAlwaysOnTop() const {
    return m_alwaysOnTop;
}

void SdlWindow::setMinimumSize(int w, int h) {
    if (!SDL_SetWindowMinimumSize(m_window, toWindowUnits(std::max(0, w)), toWindowUnits(std::max(0, h)))) {
        LOG_ERROR("Failed to set minimum size: %s", SDL_GetError());
    }
}

void SdlWindow::getMinimumSize(int& w, int& h) const {
    w = h = 0;
    SDL_GetWindowMinimumSize(m_window, &w, &h);
    w = toCss(w);
    h = toCss(h);
}

void SdlWindow::setMaximumSize(int w, int h) {
    if (!SDL_SetWindowMaximumSize(m_window, toWindowUnits(std::max(0, w)), toWindowUnits(std::max(0, h)))) {
        LOG_ERROR("Failed to set maximum size: %s", SDL_GetError());
    }
}

void SdlWindow::getMaximumSize(int& w, int& h) const {
    w = h = 0;
    SDL_GetWindowMaximumSize(m_window, &w, &h);
    w = toCss(w);
    h = toCss(h);
}

void SdlWindow::setPosition(int x, int y) {
    if (!SDL_SetWindowPosition(m_window, x, y)) {
        LOG_ERROR("Failed to set window position: %s", SDL_GetError());
    }
    refreshDisplayScale();
}

void SdlWindow::getPosition(int& x, int& y) const {
    x = y = 0;
    SDL_GetWindowPosition(m_window, &x, &y);
}

void SdlWindow::minimize() {
    if (!SDL_MinimizeWindow(m_window)) {
        LOG_ERROR("Failed to minimize window: %s", SDL_GetError());
    }
}

void SdlWindow::maximize() {
    if (!SDL_MaximizeWindow(m_window)) {
        LOG_ERROR("Failed to maximize window: %s", SDL_GetError());
    }
}

void SdlWindow::restore() {
    if (!SDL_RestoreWindow(m_window)) {
        LOG_ERROR("Failed to restore window: %s", SDL_GetError());
    }
}

bool SdlWindow::isMinimized() const {
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_MINIMIZED) != 0;
}

bool SdlWindow::isMaximized() const {
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_MAXIMIZED) != 0;
}

bool SdlWindow::isHidden() const {
    // The offscreen stand-in is the window the offscreen driver would have
    // shown: it presents as a shown one does.
    if (m_keepHidden) return false;
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_HIDDEN) != 0;
}

void SdlWindow::show() {
    if (!m_keepHidden) SDL_ShowWindow(m_window);
}
void SdlWindow::hide() { SDL_HideWindow(m_window); }
void SdlWindow::sync() { SDL_SyncWindow(m_window); }

bool SdlWindow::isFullscreen() const {
    return (SDL_GetWindowFlags(m_window) & SDL_WINDOW_FULLSCREEN) != 0 || m_fullscreen;
}

uint32_t SdlWindow::currentDisplay() const {
    return static_cast<uint32_t>(SDL_GetDisplayForWindow(m_window));
}

bool SdlWindow::moveToDisplay(uint32_t displayId) {
    // Validate the id against the attached displays — SDL_GetDisplayUsableBounds
    // on a stale id would just error, but a clear false return lets JS callers
    // detect a display that was unplugged since getDisplays().
    SDL_Rect usable{};
    if (!SDL_GetDisplayUsableBounds(static_cast<SDL_DisplayID>(displayId), &usable)) {
        LOG_INFO("moveToDisplay(%u): %s", displayId, SDL_GetError());
        return false;
    }

    int w = 0, h = 0;
    SDL_GetWindowSize(m_window, &w, &h);
    int x = usable.x + std::max(0, (usable.w - w) / 2);
    int y = usable.y + std::max(0, (usable.h - h) / 2);
    if (!SDL_SetWindowPosition(m_window, x, y)) {
        LOG_ERROR("Failed to move window to display %u: %s", displayId, SDL_GetError());
        return false;
    }
    refreshDisplayScale();
    return true;
}

void SdlWindow::setIcon(const std::string& pngPath) {
    broimage::Image img;
    std::string err;
    if (!broimage::decode_file(pngPath, img, &err)) {
        LOG_INFO("Window icon: could not load '%s' (%s)", pngPath.c_str(), err.c_str());
        return;
    }
    setIconPixels(img.width, img.height, img.pixels.data());
}

bool SdlWindow::setIconPixels(int width, int height, const uint8_t* rgba) {
    if (!m_window || width <= 0 || height <= 0 || !rgba) return false;
    SDL_Surface* surf = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_RGBA32,
                                              const_cast<uint8_t*>(rgba), width * 4);
    if (!surf) {
        LOG_ERROR("Window icon: SDL_CreateSurfaceFrom failed: %s", SDL_GetError());
        return false;
    }
    const bool ok = SDL_SetWindowIcon(m_window, surf);
    // Not an error: some video drivers (offscreen, a Wayland compositor
    // without xdg-toplevel-icon) have no window icons.
    if (!ok) LOG_INFO("Window icon: not set (%s)", SDL_GetError());
    SDL_DestroySurface(surf);
    return ok;
}

NativeHandle SdlWindow::nativeHandle() const {
    NativeHandle h;
    const SDL_PropertiesID props = SDL_GetWindowProperties(m_window);
#if defined(_WIN32)
    h.hwnd = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    if (h.hwnd) h.kind = NativeHandle::Kind::Win32;
#elif defined(__APPLE__)
    h.cocoaWindow = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
    if (h.cocoaWindow) h.kind = NativeHandle::Kind::Cocoa;
#else
    h.waylandSurface = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    if (h.waylandSurface) {
        h.kind = NativeHandle::Kind::Wayland;
        h.waylandDisplay = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
    } else {
        h.x11Display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
        h.x11Window = static_cast<uint64_t>(SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
        if (h.x11Display) h.kind = NativeHandle::Kind::X11;
    }
#endif
    return h;
}

// --- TextInput ---

void SdlWindow::start() { SDL_StartTextInput(m_window); }
void SdlWindow::stop() { SDL_StopTextInput(m_window); }

void SdlWindow::setArea(int x, int y, int w, int h, int cursor) {
    SDL_Rect rect{toWindowUnits(x), toWindowUnits(y), toWindowUnits(w), toWindowUnits(h)};
    SDL_SetTextInputArea(m_window, &rect, toWindowUnits(cursor));
}

// --- Cursor ---

void SdlWindow::setShape(CursorShape shape) {
    if (shape == m_cursorShape) return;

    if (shape == CursorShape::None) {
        SDL_HideCursor();
        m_cursorShape = shape;
        return;
    }
    if (m_cursorShape == CursorShape::None) {
        SDL_ShowCursor();
    }

    SDL_SystemCursor id = SDL_SYSTEM_CURSOR_DEFAULT;
    switch (shape) {
        case CursorShape::Default:    id = SDL_SYSTEM_CURSOR_DEFAULT;     break;
        case CursorShape::Pointer:    id = SDL_SYSTEM_CURSOR_POINTER;     break;
        case CursorShape::Text:       id = SDL_SYSTEM_CURSOR_TEXT;        break;
        case CursorShape::Move:       id = SDL_SYSTEM_CURSOR_MOVE;        break;
        case CursorShape::Crosshair:  id = SDL_SYSTEM_CURSOR_CROSSHAIR;   break;
        case CursorShape::Wait:       id = SDL_SYSTEM_CURSOR_WAIT;        break;
        case CursorShape::Progress:   id = SDL_SYSTEM_CURSOR_PROGRESS;    break;
        case CursorShape::NotAllowed: id = SDL_SYSTEM_CURSOR_NOT_ALLOWED; break;
        case CursorShape::ResizeEW:   id = SDL_SYSTEM_CURSOR_EW_RESIZE;   break;
        case CursorShape::ResizeNS:   id = SDL_SYSTEM_CURSOR_NS_RESIZE;   break;
        case CursorShape::ResizeNESW: id = SDL_SYSTEM_CURSOR_NESW_RESIZE; break;
        case CursorShape::ResizeNWSE: id = SDL_SYSTEM_CURSOR_NWSE_RESIZE; break;
        case CursorShape::None:
        case CursorShape::Count_:     break;  // handled above / unreachable
    }

    SDL_Cursor*& cached = m_cursors[static_cast<int>(shape)];
    if (!cached) {
        cached = SDL_CreateSystemCursor(id);
        if (!cached) {
            // Driver refused the shape (minimal wayland compositor, etc.) —
            // record the state so we don't hammer SDL, keep whatever cursor
            // the OS currently shows.
            LOG_INFO("SDL_CreateSystemCursor(%d) failed: %s",
                     static_cast<int>(id), SDL_GetError());
            m_cursorShape = shape;
            return;
        }
    }
    SDL_SetCursor(cached);
    m_cursorShape = shape;
}

void SdlWindow::setRelativeMode(bool enabled) {
    SDL_SetWindowRelativeMouseMode(m_window, enabled);
}

void SdlWindow::setKeyboardGrab(bool on) {
    SDL_SetWindowKeyboardGrab(m_window, on);
}

void SdlWindow::warp(float x, float y) {
    SDL_WarpMouseInWindow(m_window, x * m_cssScale, y * m_cssScale);
}

} // namespace bro::platform
