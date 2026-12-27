#include "platform/desktop_badge.h"

#include "platform/desktop_platform.h"

#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#endif

namespace bro::platform::desktop {

namespace {

Badge g_badge;

#ifdef _WIN32

ITaskbarList3* taskbar() {
    static ITaskbarList3* const list = [] {
        (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ITaskbarList3* t = nullptr;
        if (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&t)))) return t;
        if (SUCCEEDED(t->HrInit())) return t;
        t->Release();
        t = nullptr;
        return t;
    }();
    return list;
}

// A red disc with the count in white, at the size the taskbar draws overlays.
// The disc's edge is worked out here (GDI's has no alpha); the digits are
// GDI's, their grey levels taken as coverage.
HICON drawBadge(const std::wstring& text) {
    const int size = std::max(16, GetSystemMetrics(SM_CXSMICON));
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP color = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (!color) {
        if (dc) DeleteDC(dc);
        return nullptr;
    }
    const HGDIOBJ oldBitmap = SelectObject(dc, color);
    const int glyph = text.size() > 2 ? size * 9 / 16 : text.size() == 2 ? size * 11 / 16 : size * 13 / 16;
    HFONT font = CreateFontW(-glyph, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    const HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT all{0, 0, size, size};
    DrawTextW(dc, text.c_str(), -1, &all, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_NOCLIP);
    GdiFlush();

    auto* pixels = static_cast<uint32_t*>(bits);
    const float radius = size * 0.5f;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            uint32_t& p = pixels[y * size + x];
            const float ink = static_cast<float>(p & 0xFF) / 255.0f;
            const float dx = x + 0.5f - radius, dy = y + 0.5f - radius;
            const float disc = std::clamp(radius - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.0f, 1.0f);
            const auto mix = [ink](float ground) {
                return static_cast<uint32_t>(std::lround(ground + (255.0f - ground) * ink));
            };
            p = static_cast<uint32_t>(std::lround(disc * 255.0f)) << 24 | mix(200.0f) << 16 | mix(30.0f) << 8 | mix(40.0f);
        }
    }
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBitmap);
    DeleteObject(font);
    DeleteDC(dc);

    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO icon{};
    icon.fIcon = TRUE;
    icon.hbmMask = mask;
    icon.hbmColor = color;
    HICON made = CreateIconIndirect(&icon);
    DeleteObject(mask);
    DeleteObject(color);
    return made;
}

bool showOverlay(HWND hwnd, const Badge& badge) {
    ITaskbarList3* list = hwnd ? taskbar() : nullptr;
    if (!list) return false;
    if (!badge.shown) return SUCCEEDED(list->SetOverlayIcon(hwnd, nullptr, L""));
    const std::wstring text = !badge.count ? L"" : *badge.count > 99 ? L"99+" : std::to_wstring(*badge.count);
    const std::wstring spoken = badge.count ? std::to_wstring(*badge.count) : L"New";
    HICON icon = drawBadge(text);
    if (!icon) return false;
    const bool ok = SUCCEEDED(list->SetOverlayIcon(hwnd, icon, spoken.c_str()));
    DestroyIcon(icon);  // the taskbar keeps a copy
    return ok;
}

#endif

}  // namespace

bool hasBadges() {
#if defined(_WIN32) || defined(__APPLE__)
    return true;
#else
    return isHeadless();
#endif
}

bool setBadge(const Window* window, const Badge& badge) {
    if (badge == g_badge) return true;
    if (isHeadless()) {
        g_badge = badge;
        return true;
    }
#ifdef _WIN32
    // (A hidden window has no button; badgeNewButton gives it to the one it gets.)
    HWND hwnd = hwndOf(window);
    if (hwnd && IsWindowVisible(hwnd) && !showOverlay(hwnd, badge)) return false;
#elif defined(__APPLE__)
    (void)window;
    showDockBadge(badge);
#else
    (void)window;
    return false;
#endif
    g_badge = badge;
    return true;
}

#ifdef _WIN32
void badgeNewButton(void* hwnd) {
    if (g_badge.shown) (void)showOverlay(static_cast<HWND>(hwnd), g_badge);
}
#endif

Badge currentBadge() { return g_badge; }

}  // namespace bro::platform::desktop
