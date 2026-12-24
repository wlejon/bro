// The Windows tray icon. It has a thread and a hidden window of its own: while
// a menu is open TrackPopupMenu runs its own message loop, which on the main
// thread would stop the app drawing.
#include "platform/desktop_platform.h"
#include "platform/desktop_tray.h"
#include "platform/win32/win32_backend.h"
#include "util/log.h"

#include "broimage/decode.h"

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>

#include <future>
#include <memory>
#include <mutex>
#include <thread>

namespace bro::platform::desktop::tray_native {

namespace {

constexpr UINT kIconId = 0xB8;
constexpr UINT kIconMessage = WM_APP + 1;  // the icon's own, from the shell
constexpr UINT kUpdate = WM_APP + 2;       // the config changed
constexpr wchar_t kClass[] = L"bro.tray";

std::mutex g_mutex;
TrayConfig g_config;     // guarded
HWND g_window = nullptr;  // main thread's; set once the thread's window exists
std::thread& g_thread = *new std::thread;  // never destroyed: hide() joins it, and a process that just ends must not

// The tray thread's.
HICON g_icon = nullptr;
bool g_added = false;
UINT g_taskbarCreated = 0;

TrayConfig config() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_config;
}

HICON loadIcon(const std::string& path) {
    if (path.empty()) return nullptr;
    broimage::Image img;
    std::string err;
    if (!broimage::decode_file(path, img, &err)) {
        LOG_WARN("bro.window.setTray: could not load the icon '%s' (%s)", path.c_str(), err.c_str());
        return nullptr;
    }
    return win32::makeIcon(img.width, img.height, img.pixels.data(),
                           GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem()));
}

bool showIcon(HWND hwnd) {
    const TrayConfig c = config();
    HICON own = loadIcon(c.icon);
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = kIconId;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP | NIF_MESSAGE;
    nid.uCallbackMessage = kIconMessage;
    nid.hIcon = own ? own : LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
    if (!nid.hIcon) nid.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    copyWide(nid.szTip, ARRAYSIZE(nid.szTip), utf8ToWide(c.tooltip));
    const bool shown = Shell_NotifyIconW(g_added ? NIM_MODIFY : NIM_ADD, &nid) != FALSE;
    if (shown && !g_added) {
        g_added = true;
        nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid);
    }
    if (g_icon) DestroyIcon(g_icon);
    g_icon = own;
    return shown;
}

void removeIcon(HWND hwnd) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = kIconId;
    if (g_added) Shell_NotifyIconW(NIM_DELETE, &nid);
    g_added = false;
    if (g_icon) DestroyIcon(g_icon);
    g_icon = nullptr;
}

// Commands are 1 and up, their ids in `ids` in order. The caller destroys the
// menu, and its submenus with it.
HMENU buildMenu(const std::vector<TrayMenuItem>& items, std::vector<std::string>& ids) {
    HMENU menu = CreatePopupMenu();
    for (const TrayMenuItem& item : items) {
        if (item.separator) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            continue;
        }
        const UINT flags = MF_STRING | (item.checked ? MF_CHECKED : 0u) | (item.enabled ? 0u : MF_GRAYED);
        // '&' marks a letter to underline in a menu's text; two are one.
        std::wstring label;
        for (wchar_t c : utf8ToWide(item.label)) label.append(c == L'&' ? 2 : 1, c);
        if (!item.items.empty()) {
            AppendMenuW(menu, flags | MF_POPUP, reinterpret_cast<UINT_PTR>(buildMenu(item.items, ids)), label.c_str());
        } else {
            ids.push_back(item.id);
            AppendMenuW(menu, flags, ids.size(), label.c_str());
        }
    }
    return menu;
}

void openMenu(HWND hwnd, int x, int y) {
    const TrayConfig c = config();
    if (c.menu.empty()) return;
    std::vector<std::string> ids;
    HMENU menu = buildMenu(c.menu, ids);
    // Without the foreground a click elsewhere does not close the menu.
    SetForegroundWindow(hwnd);
    const UINT side = GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
    const int chosen = TrackPopupMenuEx(menu, side | TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, x, y, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (chosen > 0 && static_cast<size_t>(chosen) <= ids.size()) queueTrayClick(ids[chosen - 1]);
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case kUpdate: return showIcon(hwnd) ? 1 : 0;
        case kIconMessage:
            if (LOWORD(l) == NIN_SELECT || LOWORD(l) == NIN_KEYSELECT) queueTrayClick({});
            else if (LOWORD(l) == WM_CONTEXTMENU) openMenu(hwnd, GET_X_LPARAM(w), GET_Y_LPARAM(w));
            return 0;
        case WM_CLOSE: DestroyWindow(hwnd); return 0;
        case WM_DESTROY:
            removeIcon(hwnd);
            PostQuitMessage(0);
            return 0;
        default: break;
    }
    // Explorer started again, with an empty tray.
    if (g_taskbarCreated && msg == g_taskbarCreated) {
        g_added = false;
        showIcon(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

void run(std::promise<HWND> ready) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = windowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);  // fails when an earlier tray registered it, which serves
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    // A top-level window (never shown): a message-only one hears no broadcast
    // and cannot be the foreground.
    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    ready.set_value(hwnd);
    if (!hwnd) return;
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

}  // namespace

bool available() { return true; }

bool show(const TrayConfig& c) {
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_config = c;
    }
    if (!g_window) {
        std::promise<HWND> ready;
        std::future<HWND> window = ready.get_future();
        g_thread = std::thread(run, std::move(ready));
        g_window = window.get();
        if (!g_window) {
            g_thread.join();
            return false;
        }
    }
    if (SendMessageW(g_window, kUpdate, 0, 0)) return true;
    hide();
    return false;
}

void hide() {
    if (!g_window) return;
    PostMessageW(g_window, WM_CLOSE, 0, 0);
    g_window = nullptr;
    g_thread.join();
}

}  // namespace bro::platform::desktop::tray_native
