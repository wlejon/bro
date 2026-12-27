// The Win32 backend's window: creation, geometry, style and state. Its
// messages are in win32_messages.cpp, text entry in win32_ime.cpp.
#include "platform/win32/win32_window.h"

#include "platform/desktop_platform.h"
#include "platform/relaunch_command.h"
#include "platform/window_fit.h"
#include "util/log.h"

#include "broimage/decode.h"

#include <dwmapi.h>
#include <dxgi1_2.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <vulkan/vulkan_core.h>
// After windows.h and the core header: the Win32 surface.
#include <vulkan/vulkan_win32.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char*);

namespace bro::platform {

namespace {

uint32_t g_nextId = 1;
std::vector<Win32Window*> g_windows;

// BRO_WINDOWS_DPI_SCALE=0: CSS px are physical pixels on every display.
bool dpiScalingOff() {
    static const bool off = [] {
        const char* v = std::getenv("BRO_WINDOWS_DPI_SCALE");
        return v && v[0] == '0';
    }();
    return off;
}

float cssScaleFor(bool scaled, float displayScale) {
    return scaled ? std::clamp(displayScale, 0.5f, 8.0f) : 1.0f;
}

// The taskbar's grouping id. A process is one app: set once.
void applyAppId(const std::string& appId) {
    static bool applied = false;
    if (appId.empty() || applied) return;
    applied = true;
    SetCurrentProcessExplicitAppUserModelID(desktop::utf8ToWide(appId).c_str());
}

// What a button pinned from this window starts. The system reads the command
// only from a window that names its id too.
void applyRelaunchCommand(HWND hwnd, const std::string& appId) {
    const RelaunchCommand& c = relaunchCommand();
    if (c.executable.empty() || appId.empty()) return;
    IPropertyStore* store = nullptr;
    if (FAILED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store)))) return;
    auto set = [&](const PROPERTYKEY& key, const std::string& value) {
        PROPVARIANT v;
        if (FAILED(InitPropVariantFromString(desktop::utf8ToWide(value).c_str(), &v))) return;
        store->SetValue(key, v);
        PropVariantClear(&v);
    };
    set(PKEY_AppUserModel_RelaunchCommand, '"' + c.executable + '"');
    set(PKEY_AppUserModel_RelaunchDisplayNameResource, c.name);
    set(PKEY_AppUserModel_RelaunchIconResource, c.executable + ",0");
    set(PKEY_AppUserModel_ID, appId);
    store->Release();
}

RECT frameRect(DWORD style, UINT dpi) {
    RECT r{0, 0, 0, 0};
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    return r;
}

}  // namespace

namespace win32 {

HICON makeIcon(int w, int h, const uint8_t* rgba, int size) {
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof bi;
    bi.bV5Width = size;
    bi.bV5Height = -size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(nullptr, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!color || !bits) {
        if (color) DeleteObject(color);
        return nullptr;
    }
    auto* out = static_cast<uint8_t*>(bits);
    for (int y = 0; y < size; ++y) {
        const int y0 = y * h / size, y1 = std::max(y0 + 1, (y + 1) * h / size);
        for (int x = 0; x < size; ++x) {
            const int x0 = x * w / size, x1 = std::max(x0 + 1, (x + 1) * w / size);
            uint64_t sum[3] = {}, alpha = 0;
            for (int sy = y0; sy < y1; ++sy) {
                for (int sx = x0; sx < x1; ++sx) {
                    const uint8_t* p = rgba + (static_cast<size_t>(sy) * w + sx) * 4;
                    for (int c = 0; c < 3; ++c) sum[c] += static_cast<uint64_t>(p[c]) * p[3];
                    alpha += p[3];
                }
            }
            const uint64_t n = static_cast<uint64_t>(y1 - y0) * (x1 - x0);
            uint8_t* o = out + (static_cast<size_t>(y) * size + x) * 4;
            for (int c = 0; c < 3; ++c) o[2 - c] = alpha ? static_cast<uint8_t>(sum[c] / alpha) : 0;
            o[3] = static_cast<uint8_t>(alpha / n);
        }
    }
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO info{};
    info.fIcon = TRUE;
    info.hbmColor = color;
    info.hbmMask = mask;
    HICON icon = CreateIconIndirect(&info);
    DeleteObject(color);
    if (mask) DeleteObject(mask);
    return icon;
}

const std::vector<Win32Window*>& allWindows() { return g_windows; }

Win32Window* windowOf(HWND hwnd) {
    return hwnd ? reinterpret_cast<Win32Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)) : nullptr;
}

uint32_t windowIdOf(HWND hwnd) {
    const Win32Window* w = windowOf(hwnd);
    return w ? w->windowId() : 0;
}

}  // namespace win32

Win32Window::Win32Window(const WindowConfig& cfg)
    : m_title(cfg.title), m_width(cfg.width), m_height(cfg.height), m_backend(cfg.backend),
      m_vsyncPref(cfg.vsync), m_alwaysOnTop(cfg.alwaysOnTop), m_borderless(cfg.borderless), m_resizable(cfg.resizable) {
    applyAppId(cfg.appId);
    if (!win32::setupWindows()) throw std::runtime_error("the Win32 window class could not be registered");
    m_id = g_nextId++;
    // A window that is never shown stays desk-independent: no display scale,
    // no placement.
    m_keepHidden = win32::keepHidden();
    m_scaled = !dpiScalingOff() && !m_keepHidden;
    m_transparent = cfg.transparent && m_backend == GraphicsBackend::Vulkan;
    if (cfg.transparent && !m_transparent && !cfg.hidden)
        LOG_WARN("Transparent window: needs the GPU (Vulkan) presentation; this one is opaque");

    place(cfg, m_scaled);
    g_windows.push_back(this);

    if (m_transparent) {
        // DWM composites the window with its alpha; the empty region keeps
        // it from blurring what is behind.
        DWM_BLURBEHIND bb{};
        bb.dwFlags = DWM_BB_ENABLE | DWM_BB_BLURREGION;
        bb.fEnable = TRUE;
        bb.hRgnBlur = CreateRectRgn(0, 0, -1, -1);
        DwmEnableBlurBehindWindow(m_hwnd, &bb);
        DeleteObject(bb.hRgnBlur);
    }
    applyTheme();
    ImmAssociateContextEx(m_hwnd, nullptr, 0);  // no IME until text input starts
    win32::registerDropTarget(m_hwnd);
    applyRelaunchCommand(m_hwnd, cfg.appId);
    m_creating = false;
    if (!cfg.hidden) show();

    LOG_INFO("Created window \"%s\" (%ux%u) with %s, %.2f window units per CSS px", cfg.title.c_str(), m_width,
             m_height, m_backend == GraphicsBackend::Vulkan ? "Vulkan" : "software presentation", m_cssScale);
}

// Create the window where the config asks: the size in CSS px of the display
// it opens on, inside that display's work area.
void Win32Window::place(const WindowConfig& cfg, bool scaled) {
    const bool visible = !cfg.hidden && !m_keepHidden;
    bool useXY = visible && cfg.x != WindowConfig::kPosUnset && cfg.y != WindowConfig::kPosUnset;
    HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    auto scaleOf = [&](HMONITOR m) { return cssScaleFor(scaled, win32::monitorScale(m)); };
    auto workOf = [](HMONITOR m) {
        MONITORINFO mi{};
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(m, &mi);
        return WorkArea{mi.rcWork.left, mi.rcWork.top, mi.rcWork.right - mi.rcWork.left,
                        mi.rcWork.bottom - mi.rcWork.top};
    };
    if (useXY) {
        HMONITOR at = MonitorFromPoint(POINT{cfg.x, cfg.y}, MONITOR_DEFAULTTONEAREST);
        if (cfg.onScreenOnly) {
            // The display that shows the title bar's middle, if one does.
            const POINT mid{cfg.x + static_cast<int>(std::lround(m_width * scaleOf(at))) / 2, cfg.y + 8};
            at = MonitorFromPoint(mid, MONITOR_DEFAULTTONULL);
            const WorkArea a = at ? workOf(at) : WorkArea{};
            if (!at || mid.x < a.x || mid.x >= a.x + a.w || mid.y < a.y || mid.y >= a.y + a.h) {
                LOG_INFO("Window: %d,%d is on no display now; placing it as usual", cfg.x, cfg.y);
                useXY = false;
            }
        }
        if (useXY) monitor = at;
    } else if (visible && cfg.displayId) {
        if (HMONITOR m = win32::monitorOf(cfg.displayId)) monitor = m;
    }

    m_displayScale = win32::monitorScale(monitor);
    m_cssScale = cssScaleFor(scaled, m_displayScale);
    const RECT f = frameRect(style(), static_cast<UINT>(std::lround(m_displayScale * 96.0f)));
    const FrameBorders borders{-f.top, -f.left, f.bottom, f.right};
    const WorkArea work = workOf(monitor);
    ClientRect r{cfg.x, cfg.y, toPx(static_cast<float>(m_width)), toPx(static_cast<float>(m_height))};
    const ClientRect asked = r;
    bool placed = useXY;
    if (useXY) {
        if (cfg.onScreenOnly && !cfg.borderless) r = fitOnWorkArea(work, borders, r);
    } else if (visible && ((cfg.fitToWorkArea && !cfg.borderless) || cfg.displayId)) {
        if (cfg.fitToWorkArea) {
            r.w = std::clamp(r.w, 1, std::max(1, work.w + static_cast<int>(f.left - f.right)));
            r.h = std::clamp(r.h, 1, std::max(1, work.h + static_cast<int>(f.top - f.bottom)));
        }
        r.x = work.x + std::max<int>(0, (work.w - (r.w + f.right - f.left)) / 2) - f.left;
        r.y = work.y + std::max<int>(0, (work.h - (r.h + f.bottom - f.top)) / 2) - f.top;
        placed = true;
    }
    if (r.w != asked.w || r.h != asked.h) {
        LOG_INFO("Window: %dx%d fits the display as %dx%d", asked.w, asked.h, r.w, r.h);
        m_width = static_cast<uint32_t>(toCss(r.w));
        m_height = static_cast<uint32_t>(toCss(r.h));
    }

    const std::wstring title = desktop::utf8ToWide(m_title);
    const int outerW = r.w + f.right - f.left, outerH = r.h + f.bottom - f.top;
    CreateWindowExW(m_alwaysOnTop ? WS_EX_TOPMOST : 0, win32::windowClassName(), title.c_str(), style(),
                    placed ? r.x + f.left : CW_USEDEFAULT, placed ? r.y + f.top : CW_USEDEFAULT, outerW, outerH,
                    nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!m_hwnd) {
        const DWORD err = GetLastError();
        LOG_ERROR("CreateWindowEx failed (%lu)", err);
        throw std::runtime_error("CreateWindowEx failed (" + std::to_string(err) + ")");
    }
    // Where Windows chose the place it may be a display of another scale.
    refreshScale();
    setClientSizePx(toPx(static_cast<float>(m_width)), toPx(static_cast<float>(m_height)));
    RECT client{};
    GetClientRect(m_hwnd, &client);
    m_clientW = client.right;
    m_clientH = client.bottom;
}

Win32Window::~Win32Window() {
    win32::cancelPendingDrag(this);
    m_clickThrough.reset();
    if (win32::grabWindow() == m_hwnd) win32::setGrabWindow(nullptr);
    if (m_relativeApplied) {
        m_relative = false;
        applyRelative();
    }
    if (m_fullscreen) SetThreadExecutionState(ES_CONTINUOUS);
    setKeepAwake(false);
    g_windows.erase(std::remove(g_windows.begin(), g_windows.end(), this), g_windows.end());
    if (m_hwnd) {
        RevokeDragDrop(m_hwnd);
        SetWindowLongPtrW(m_hwnd, GWLP_USERDATA, 0);
        DestroyWindow(m_hwnd);
    }
    if (m_iconBig) DestroyIcon(m_iconBig);
    if (m_iconSmall) DestroyIcon(m_iconSmall);
}

// --- Presentation ---

bool Win32Window::createVulkanSurface(VkInstance instance, VkSurfaceKHR* surface) {
    auto create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(
        vkGetInstanceProcAddr(instance, "vkCreateWin32SurfaceKHR"));
    if (!create) {
        LOG_ERROR("Vulkan: the instance has no VK_KHR_win32_surface");
        return false;
    }
    VkWin32SurfaceCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    info.hinstance = GetModuleHandleW(nullptr);
    info.hwnd = m_hwnd;
    const VkResult r = create(instance, &info, nullptr, surface);
    if (r != VK_SUCCESS) LOG_ERROR("vkCreateWin32SurfaceKHR failed (%d)", static_cast<int>(r));
    return r == VK_SUCCESS;
}

bool Win32Window::displayAdapterLuid(uint8_t luid[8]) const {
    HMONITOR monitor = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST);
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
}

bool Win32Window::startDrag(const DragSource& drag) {
    return !m_keepHidden && win32::queueDrag(this, drag);
}

// --- Geometry ---

DWORD Win32Window::style() const {
    DWORD s = WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    if (m_fullscreen || m_borderless) return s | WS_POPUP;
    s |= WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    if (m_resizable) s |= WS_THICKFRAME | WS_MAXIMIZEBOX;
    return s;
}

RECT Win32Window::frameAt(UINT dpi) const { return frameRect(style(), dpi); }
RECT Win32Window::frame() const { return frameAt(GetDpiForWindow(m_hwnd)); }

void Win32Window::setClientSizePx(int w, int h) {
    // The limits are the app's, applied here: Windows' own minimum (a title
    // bar's buttons, ~137px) is for edges the user drags.
    w = std::max({w, 1, toPx(static_cast<float>(m_minW))});
    h = std::max({h, 1, toPx(static_cast<float>(m_minH))});
    if (m_maxW) w = std::min(w, toPx(static_cast<float>(m_maxW)));
    if (m_maxH) h = std::min(h, toPx(static_cast<float>(m_maxH)));
    const RECT f = frame();
    m_exactSize = true;
    SetWindowPos(m_hwnd, nullptr, 0, 0, w + f.right - f.left, h + f.bottom - f.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    m_exactSize = false;
}

// The style changed: the client area stays where it is.
void Win32Window::restyle() {
    if (!m_hwnd || m_fullscreen) return;
    RECT client{};
    POINT origin{};
    GetClientRect(m_hwnd, &client);
    ClientToScreen(m_hwnd, &origin);
    const LONG_PTR kept = GetWindowLongPtrW(m_hwnd, GWL_STYLE) & (WS_VISIBLE | WS_MINIMIZE | WS_MAXIMIZE | WS_DISABLED);
    SetWindowLongPtrW(m_hwnd, GWL_STYLE, static_cast<LONG_PTR>(style()) | kept);
    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
    if (kept & (WS_MINIMIZE | WS_MAXIMIZE)) flags |= SWP_NOMOVE | SWP_NOSIZE;
    const RECT f = frame();
    m_exactSize = true;
    SetWindowPos(m_hwnd, nullptr, origin.x + f.left, origin.y + f.top, client.right + f.right - f.left,
                 client.bottom + f.bottom - f.top, flags);
    m_exactSize = false;
}

void Win32Window::refreshScale() {
    const UINT dpi = GetDpiForWindow(m_hwnd);
    m_displayScale = dpi ? static_cast<float>(dpi) / 96.0f : 1.0f;
    m_cssScale = cssScaleFor(m_scaled, m_displayScale);
}

void Win32Window::getSize(int& w, int& h) const {
    w = toCss(m_clientW);
    h = toCss(m_clientH);
}

void Win32Window::getSizeInPixels(int& w, int& h) const {
    w = m_clientW;
    h = m_clientH;
}

void Win32Window::setWindowSize(uint32_t width, uint32_t height) {
    m_width = width;
    m_height = height;
    const int w = toPx(static_cast<float>(width)), h = toPx(static_cast<float>(height));
    if (m_fullscreen || IsZoomed(m_hwnd) || IsIconic(m_hwnd)) {
        // The size it has once it is a plain window again.
        WINDOWPLACEMENT now{};
        now.length = sizeof now;
        if (!m_fullscreen) GetWindowPlacement(m_hwnd, &now);
        WINDOWPLACEMENT& p = m_fullscreen ? m_beforeFullscreen : now;
        const bool wasFullscreen = m_fullscreen;
        m_fullscreen = false;
        const RECT f = frame();
        m_fullscreen = wasFullscreen;
        p.rcNormalPosition.right = p.rcNormalPosition.left + w + f.right - f.left;
        p.rcNormalPosition.bottom = p.rcNormalPosition.top + h + f.bottom - f.top;
        if (!m_fullscreen) SetWindowPlacement(m_hwnd, &p);
        return;
    }
    setClientSizePx(w, h);
}

void Win32Window::setPosition(int x, int y) {
    const RECT f = frame();
    SetWindowPos(m_hwnd, nullptr, x + f.left, y + f.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void Win32Window::getPosition(int& x, int& y) const {
    POINT p{};
    ClientToScreen(m_hwnd, &p);
    x = p.x;
    y = p.y;
}

void Win32Window::setMinimumSize(int w, int h) {
    m_minW = std::max(0, w);
    m_minH = std::max(0, h);
    if (!m_fullscreen && !IsZoomed(m_hwnd) && (m_clientW < toPx(float(m_minW)) || m_clientH < toPx(float(m_minH))))
        setClientSizePx(std::max(m_clientW, toPx(float(m_minW))), std::max(m_clientH, toPx(float(m_minH))));
}

void Win32Window::setMaximumSize(int w, int h) {
    m_maxW = std::max(0, w);
    m_maxH = std::max(0, h);
    if (m_fullscreen || IsZoomed(m_hwnd)) return;
    const int cw = m_maxW ? std::min(m_clientW, toPx(float(m_maxW))) : m_clientW;
    const int ch = m_maxH ? std::min(m_clientH, toPx(float(m_maxH))) : m_clientH;
    if (cw != m_clientW || ch != m_clientH) setClientSizePx(cw, ch);
}

uint32_t Win32Window::currentDisplay() const {
    return win32::displayIdOf(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST));
}

bool Win32Window::moveToDisplay(uint32_t displayId) {
    HMONITOR monitor = win32::monitorOf(displayId);
    if (!monitor) {
        LOG_INFO("moveToDisplay(%u): no such display", displayId);
        return false;
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(monitor, &mi);
    // Twice: the first move takes the display's scale, and so its size.
    for (int i = 0; i < 2; ++i) {
        RECT r{};
        GetWindowRect(m_hwnd, &r);
        const LONG x = mi.rcWork.left + std::max<LONG>(0, (mi.rcWork.right - mi.rcWork.left - (r.right - r.left)) / 2);
        const LONG y = mi.rcWork.top + std::max<LONG>(0, (mi.rcWork.bottom - mi.rcWork.top - (r.bottom - r.top)) / 2);
        SetWindowPos(m_hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    return true;
}

// --- Style and state ---

void Win32Window::setTitle(const std::string& title) {
    m_title = title;
    SetWindowTextW(m_hwnd, desktop::utf8ToWide(title).c_str());
}

void Win32Window::applyOpacity() {
    const LONG_PTR ex = GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE);
    if (m_opacity < 1.0f) {
        SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
        SetLayeredWindowAttributes(m_hwnd, 0, static_cast<BYTE>(std::lround(m_opacity * 255.0f)), LWA_ALPHA);
    } else if (ex & WS_EX_LAYERED) {
        SetLayeredWindowAttributes(m_hwnd, 0, 255, LWA_ALPHA);
        SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, ex & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
    }
}

void Win32Window::setOpacity(float opacity) {
    m_opacity = std::clamp(opacity, 0.0f, 1.0f);
    applyOpacity();
    if (m_clickThrough) m_clickThrough->restyle();
}

// The title bar follows the system's light / dark setting.
void Win32Window::applyTheme() {
    const BOOL dark = win32::systemDark();
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
}

void Win32Window::setResizable(bool resizable) {
    m_resizable = resizable;
    restyle();
}

void Win32Window::setBorderless(bool borderless) {
    m_borderless = borderless;
    restyle();
}

void Win32Window::setAlwaysOnTop(bool onTop) {
    m_alwaysOnTop = onTop;
    SetWindowPos(m_hwnd, onTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// Borderless over the whole display. While a window is fullscreen the
// display stays awake.
void Win32Window::setFullscreen(bool fullscreen) {
    if (fullscreen == m_fullscreen) return;
    if (fullscreen) {
        m_beforeFullscreen.length = sizeof m_beforeFullscreen;
        GetWindowPlacement(m_hwnd, &m_beforeFullscreen);
        MONITORINFO mi{};
        mi.cbSize = sizeof mi;
        GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        m_fullscreen = true;
        const LONG_PTR kept = GetWindowLongPtrW(m_hwnd, GWL_STYLE) & WS_VISIBLE;
        SetWindowLongPtrW(m_hwnd, GWL_STYLE, static_cast<LONG_PTR>(style()) | kept);
        SetWindowPos(m_hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOACTIVATE);
        if (!m_keepHidden && IsWindowVisible(m_hwnd))
            SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);
        return;
    }
    SetThreadExecutionState(ES_CONTINUOUS);
    m_fullscreen = false;
    const bool visible = IsWindowVisible(m_hwnd) != 0;
    SetWindowLongPtrW(m_hwnd, GWL_STYLE, static_cast<LONG_PTR>(style()) | (visible ? WS_VISIBLE : 0));
    // SetWindowPlacement shows a window; a hidden one is only moved.
    if (!visible) m_beforeFullscreen.showCmd = SW_HIDE;
    else if (m_beforeFullscreen.showCmd == SW_SHOWMINIMIZED) m_beforeFullscreen.showCmd = SW_SHOWNORMAL;
    SetWindowPlacement(m_hwnd, &m_beforeFullscreen);
    SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

// A power request of its own: fullscreen's thread state neither gives nor
// takes it.
bool Win32Window::setKeepAwake(bool on) {
    if (on == (m_awake != nullptr)) return true;
    if (!on) {
        PowerClearRequest(m_awake, PowerRequestDisplayRequired);
        CloseHandle(m_awake);
        m_awake = nullptr;
        return true;
    }
    wchar_t why[] = L"The app keeps the display on";
    REASON_CONTEXT reason{};
    reason.Version = POWER_REQUEST_CONTEXT_VERSION;
    reason.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    reason.Reason.SimpleReasonString = why;
    HANDLE request = PowerCreateRequest(&reason);
    if (!request || request == INVALID_HANDLE_VALUE) return false;
    if (!PowerSetRequest(request, PowerRequestDisplayRequired)) {
        CloseHandle(request);
        return false;
    }
    m_awake = request;
    return true;
}

void Win32Window::minimize() {
    m_showCommand = SW_SHOWMINIMIZED;
    if (IsWindowVisible(m_hwnd)) ShowWindow(m_hwnd, SW_MINIMIZE);
}

void Win32Window::maximize() {
    m_showCommand = SW_SHOWMAXIMIZED;
    if (IsWindowVisible(m_hwnd)) ShowWindow(m_hwnd, SW_MAXIMIZE);
}

void Win32Window::restore() {
    m_showCommand = SW_SHOW;
    if (IsWindowVisible(m_hwnd)) ShowWindow(m_hwnd, SW_RESTORE);
}

// A window kept hidden stands in for a shown one: it presents as that would.
bool Win32Window::isHidden() const { return !m_keepHidden && !IsWindowVisible(m_hwnd); }

void Win32Window::show() {
    if (m_keepHidden) return;
    // Minimized it takes the keyboard from nobody.
    ShowWindow(m_hwnd, m_showCommand == SW_SHOWMINIMIZED ? SW_SHOWMINNOACTIVE : m_showCommand);
    m_showCommand = SW_SHOW;
}

void Win32Window::hide() { ShowWindow(m_hwnd, SW_HIDE); }

void Win32Window::raise() {
    if (m_keepHidden) return;
    BringWindowToTop(m_hwnd);
    // Refused (the taskbar button flashes) unless this process may take the
    // foreground: it has it, or the user just started or signalled it.
    if (!SetForegroundWindow(m_hwnd)) LOG_INFO("Window: Windows did not give it the foreground");
}

bool Win32Window::flash(bool on) {
    if (m_keepHidden || desktop::isHeadless()) return true;
    FLASHWINFO fi{};
    fi.cbSize = sizeof fi;
    fi.hwnd = m_hwnd;
    fi.dwFlags = on ? FLASHW_TRAY | FLASHW_TIMERNOFG : FLASHW_STOP;
    FlashWindowEx(&fi);
    return true;
}

void Win32Window::setIcon(const std::string& pngPath) {
    broimage::Image img;
    std::string err;
    if (!broimage::decode_file(pngPath, img, &err)) {
        LOG_INFO("Window icon: could not load '%s' (%s)", pngPath.c_str(), err.c_str());
        return;
    }
    setIconPixels(img.width, img.height, img.pixels.data());
}

bool Win32Window::setIconPixels(int width, int height, const uint8_t* rgba) {
    if (width <= 0 || height <= 0 || !rgba) return false;
    const UINT dpi = GetDpiForWindow(m_hwnd);
    // The taskbar draws the big one larger than SM_CXICON on a scaled display.
    HICON big = win32::makeIcon(width, height, rgba, GetSystemMetricsForDpi(SM_CXICON, dpi) * 3 / 2);
    HICON little = win32::makeIcon(width, height, rgba, GetSystemMetricsForDpi(SM_CXSMICON, dpi));
    if (!big || !little) {
        if (big) DestroyIcon(big);
        if (little) DestroyIcon(little);
        return false;
    }
    SendMessageW(m_hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big));
    SendMessageW(m_hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(little));
    if (m_iconBig) DestroyIcon(m_iconBig);
    if (m_iconSmall) DestroyIcon(m_iconSmall);
    m_iconBig = big;
    m_iconSmall = little;
    return true;
}

// --- Click-through ---

bool Win32Window::setClickThrough(bool on) {
    if (on == m_clickThroughOn) return true;
    // Never shown, so nothing beneath to pass input to: the flag reads back.
    if (on && !m_clickThrough && !m_keepHidden && !desktop::isHeadless()) {
        m_clickThrough = Win32ClickThrough::create(*this);
        m_clickThrough->setTest(m_inputTest);
    }
    m_clickThroughOn = on;
    if (m_clickThrough) m_clickThrough->setEnabled(on);
    return true;
}

void Win32Window::setInputTest(std::function<bool(float, float)> takesInput) {
    m_inputTest = std::move(takesInput);
    if (m_clickThrough) m_clickThrough->setTest(m_inputTest);
}

void Win32Window::refreshInputTest() {
    if (m_clickThrough && m_clickThroughOn) m_clickThrough->refresh();
}

void Win32Window::setKeyboardGrab(bool on) {
    if (m_keepHidden) return;
    if (on) win32::setGrabWindow(m_hwnd);
    else if (win32::grabWindow() == m_hwnd) win32::setGrabWindow(nullptr);
}

NativeHandle Win32Window::nativeHandle() const {
    NativeHandle h;
    h.kind = NativeHandle::Kind::Win32;
    h.hwnd = m_hwnd;
    return h;
}

}  // namespace bro::platform
