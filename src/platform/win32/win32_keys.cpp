// The keyboard on Windows: scan codes to HID scancodes, the active layout's
// keycodes, the modifiers, and the keyboard grab.
#include "platform/evdev_keymap.h"
#include "platform/win32/win32_backend.h"
#include "util/log.h"

#include <array>
#include <atomic>
#include <future>
#include <thread>

namespace bro::platform::win32 {

namespace {

std::array<bool, sc::Count> g_down{};  // the keys the page was told are down

// Scan code set 1 as WM_KEYDOWN gives it. The main block is numbered as
// evdev numbers it (which took its codes from here).
Scancode scancodeOf(UINT code, bool extended) {
    if (extended) {
        switch (code) {
            case 0x10: return sc::MediaPreviousTrack;
            case 0x19: return sc::MediaNextTrack;
            case 0x1C: return sc::KpEnter;
            case 0x1D: return sc::RCtrl;
            case 0x20: return sc::Mute;
            case 0x22: return sc::MediaPlayPause;
            case 0x24: return sc::MediaStop;
            case 0x2E: return sc::VolumeDown;
            case 0x30: return sc::VolumeUp;
            case 0x32: return sc::AcHome;
            case 0x35: return sc::KpDivide;
            case 0x37: return sc::PrintScreen;
            case 0x38: return sc::RAlt;
            case 0x45: return sc::NumLockClear;
            case 0x46: return sc::Pause;  // Ctrl+Pause
            case 0x47: return sc::Home;
            case 0x48: return sc::Up;
            case 0x49: return sc::PageUp;
            case 0x4B: return sc::Left;
            case 0x4D: return sc::Right;
            case 0x4F: return sc::End;
            case 0x50: return sc::Down;
            case 0x51: return sc::PageDown;
            case 0x52: return sc::Insert;
            case 0x53: return sc::Delete;
            case 0x5B: return sc::LGui;
            case 0x5C: return sc::RGui;
            case 0x5D: return sc::Application;
            case 0x5E: return sc::Power;
            case 0x5F: return sc::Sleep;
            case 0x63: return sc::Wake;
            case 0x65: return sc::AcSearch;
            case 0x66: return sc::AcBookmarks;
            case 0x67: return sc::AcRefresh;
            case 0x68: return sc::AcStop;
            case 0x69: return sc::AcForward;
            case 0x6A: return sc::AcBack;
            case 0x6D: return sc::MediaSelect;
            default: return sc::Unknown;
        }
    }
    switch (code) {
        case 0x45: return sc::Pause;
        case 0x54: return sc::PrintScreen;  // Alt+PrintScreen
        case 0x56: return sc::NonUsBackslash;
        case 0x57: return sc::F11;
        case 0x58: return sc::F12;
        case 0x59: return sc::KpEquals;
        case 0x70: return sc::International2;
        case 0x71: return sc::Lang2;
        case 0x72: return sc::Lang1;
        case 0x73: return sc::International1;
        case 0x76: return sc::F24;
        case 0x79: return sc::International4;
        case 0x7B: return sc::International5;
        case 0x7D: return sc::International3;
        case 0x7E: return sc::KpComma;
        default: break;
    }
    if (code >= 0x64 && code <= 0x6E) return sc::F13 + static_cast<Scancode>(code - 0x64);
    if (code >= 1 && code <= 0x53) return evdevKeyToScancode(code);
    return sc::Unknown;
}

// The scan code of a key whose meaning the layout gives; 0 for any other.
UINT typingCodeOf(Scancode s) {
    switch (s) {
        case sc::NonUsHash:
        case sc::Backslash: return 0x2B;
        case sc::NonUsBackslash: return 0x56;
        case sc::International1: return 0x73;
        case sc::International3: return 0x7D;
        default: break;
    }
    return s >= sc::A && s < sc::CapsLock ? scancodeToEvdevKey(s) : 0;
}

// What a scan code types in `layout`, 0 for nothing; a dead key is the
// accent it stands for. The keyboard's own dead-key state is left alone.
uint32_t typed(HKL layout, UINT code, KeyMods mods, bool* dead = nullptr) {
    const UINT vk = MapVirtualKeyExW(code, MAPVK_VSC_TO_VK_EX, layout);
    if (!vk) return 0;
    BYTE state[256] = {};
    if (mods & kmod::Shift) state[VK_SHIFT] = 0x80;
    if (mods & kmod::Caps) state[VK_CAPITAL] = 0x01;
    if (mods & kmod::Mode) state[VK_CONTROL] = state[VK_MENU] = 0x80;
    wchar_t out[8] = {};
    constexpr UINT kKeepState = 1u << 2;
    const int n = ToUnicodeEx(vk, code, state, out, 8, kKeepState, layout);
    if (n == 0) return 0;
    if (dead) *dead = n < 0;
    if (n >= 2 && IS_HIGH_SURROGATE(out[0]) && IS_LOW_SURROGATE(out[1]))
        return 0x10000u + ((out[0] - 0xD800u) << 10) + (out[1] - 0xDC00u);
    return out[0];
}

HKL activeLayout() { return GetKeyboardLayout(0); }

// Whether right Alt is AltGr in this layout: some key types with it.
bool hasAltGr() {
    static HKL checked = nullptr;
    static bool answer = false;
    HKL layout = activeLayout();
    if (layout == checked) return answer;
    checked = layout;
    answer = false;
    for (Scancode s = sc::A; s <= sc::NonUsBackslash && !answer; ++s) {
        const UINT code = typingCodeOf(s);
        if (code && typed(layout, code, kmod::Mode) >= 0x20) answer = true;
    }
    return answer;
}

class Win32Keyboard final : public Keyboard {
public:
    KeyMods modState() override {
        bool ours = GetFocus() != nullptr;
        KeyMods m = kmod::None;
        auto held = [&](Scancode s, int vk) {
            return g_down[static_cast<size_t>(s)] || (ours && (GetKeyState(vk) & 0x8000));
        };
        const bool altGr = held(sc::RAlt, VK_RMENU) && hasAltGr();
        if (held(sc::LShift, VK_LSHIFT)) m |= kmod::LShift;
        if (held(sc::RShift, VK_RSHIFT)) m |= kmod::RShift;
        // AltGr is reported with a left Ctrl nobody pressed.
        if (altGr ? g_down[sc::LCtrl] : held(sc::LCtrl, VK_LCONTROL)) m |= kmod::LCtrl;
        if (held(sc::RCtrl, VK_RCONTROL)) m |= kmod::RCtrl;
        if (held(sc::LAlt, VK_LMENU)) m |= kmod::LAlt;
        if (altGr) m |= kmod::Mode;
        else if (held(sc::RAlt, VK_RMENU)) m |= kmod::RAlt;
        if (held(sc::LGui, VK_LWIN)) m |= kmod::LGui;
        if (held(sc::RGui, VK_RWIN)) m |= kmod::RGui;
        if (ours) {
            if (GetKeyState(VK_NUMLOCK) & 1) m |= kmod::Num;
            if (GetKeyState(VK_CAPITAL) & 1) m |= kmod::Caps;
            if (GetKeyState(VK_SCROLL) & 1) m |= kmod::Scroll;
        }
        return m;
    }

    Keycode eventKeycode(Scancode scancode) override {
        if (scancode == sc::RAlt && hasAltGr()) return kc::Mode;
        return layoutKeycode(scancode, kmod::None);
    }

    Keycode layoutKeycode(Scancode scancode, KeyMods mods) override {
        const UINT code = typingCodeOf(scancode);
        if (!code) return defaultKeyFromScancode(scancode, mods);
        HKL layout = activeLayout();
        return keycodeOfTyped(scancode, mods, typed(layout, code, mods),
                              typed(layout, code, static_cast<KeyMods>(mods | kmod::LShift)));
    }

    std::optional<TypedKey> typedKey(Scancode scancode, KeyMods mods) override {
        const UINT code = typingCodeOf(scancode);
        if (!code) return std::nullopt;
        // Ctrl and Alt together are AltGr's other spelling.
        const bool altGr = (mods & kmod::Mode) || ((mods & kmod::Ctrl) && (mods & kmod::Alt));
        const KeyMods level = mods & (kmod::Shift | kmod::Caps);
        HKL layout = activeLayout();
        TypedKey key;
        if (altGr) key.character = typed(layout, code, static_cast<KeyMods>(level | kmod::Mode), &key.dead);
        if (key.character < 0x20) key.character = typed(layout, code, level, &key.dead);
        if (key.character < 0x20 || key.character == 0x7F) return std::nullopt;
        return key;
    }

    Scancode scancodeFromKey(Keycode key, KeyMods* mods) override { return findKeyInLayout(*this, key, mods); }
};

void postKey(uint32_t windowId, Scancode s, bool down, bool repeat) {
    Event e{};
    e.kind = down ? Event::Kind::KeyDown : Event::Kind::KeyUp;
    e.window = windowId;
    e.a = keyboard().eventKeycode(s);
    e.b = s;
    e.mods = keyboard().modState();
    e.flag = repeat;
    post(std::move(e));
}

}  // namespace

Keyboard& keyboard() {
    static Win32Keyboard k;
    return k;
}


void keyMessage(uint32_t windowId, WPARAM wp, LPARAM lp) {
    // The IME took it (its text comes as a composition), or it is SendInput's
    // way to type a character no key has (WM_CHAR brings it).
    if (wp == VK_PROCESSKEY || wp == VK_PACKET) return;
    UINT code = (static_cast<UINT>(lp) >> 16) & 0xFF;
    bool extended = (lp & (1 << 24)) != 0;
    const bool up = (static_cast<ULONG>(lp) & (1u << 31)) != 0;
    if (!code) {
        // Injected by virtual key alone.
        const UINT full = MapVirtualKeyW(static_cast<UINT>(wp), MAPVK_VK_TO_VSC_EX);
        code = full & 0xFF;
        extended = (full & 0xFF00) != 0;
    }
    const Scancode s = scancodeOf(code, extended);
    if (s == sc::Unknown) return;
    bool& down = g_down[static_cast<size_t>(s)];
    if (up) {
        if (s == sc::PrintScreen && !down) {
            // Windows tells of its release alone.
            down = true;
            postKey(windowId, s, true, false);
        }
        if (!down) return;
        down = false;
        postKey(windowId, s, false, false);
        return;
    }
    if (s == sc::LCtrl && !down && hasAltGr()) {
        // The left Ctrl Windows puts in front of AltGr: same instant.
        MSG next{};
        if (PeekMessageW(&next, nullptr, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE) &&
            (next.message == WM_KEYDOWN || next.message == WM_SYSKEYDOWN) && next.wParam == VK_MENU &&
            (next.lParam & (1 << 24)) && next.time == static_cast<DWORD>(GetMessageTime()))
            return;
    }
    const bool repeat = down;
    down = true;
    postKey(windowId, s, true, repeat);
}

void releaseKeys(uint32_t windowId) {
    for (size_t s = 0; s < g_down.size(); ++s) {
        if (!g_down[s]) continue;
        g_down[s] = false;
        postKey(windowId, static_cast<Scancode>(s), false, false);
    }
}

// Two Shifts held, one released: no message. Win released into the shell's
// own hotkey: none either.
void releaseStaleKeys() {
    if (!g_down[sc::LShift] && !g_down[sc::RShift] && !g_down[sc::LGui] && !g_down[sc::RGui]) return;
    HWND focus = GetFocus();
    if (!focus || focus == grabWindow()) return;
    const uint32_t id = windowIdOf(focus);
    if (!id) return;
    const struct { Scancode s; int vk; } keys[] = {
        {sc::LShift, VK_LSHIFT}, {sc::RShift, VK_RSHIFT}, {sc::LGui, VK_LWIN}, {sc::RGui, VK_RWIN}};
    for (const auto& k : keys) {
        if (!g_down[static_cast<size_t>(k.s)] || (GetKeyState(k.vk) & 0x8000)) continue;
        g_down[static_cast<size_t>(k.s)] = false;
        postKey(id, k.s, false, false);
    }
}

// --- The grab ---
//
// The keys Windows acts on itself (Win, Alt+Tab, Alt+Esc, Ctrl+Esc) reach no
// window. A low-level hook on a thread of its own, there while a window has
// the grab, takes them when that window has the foreground and posts them to
// it as the keys they are.

namespace {

std::atomic<HWND> g_grab{nullptr};
std::thread g_grabThread;
DWORD g_grabThreadId = 0;

LRESULT CALLBACK grabProc(int code, WPARAM wp, LPARAM lp) {
    HWND hwnd = g_grab.load();
    if (code == HC_ACTION && hwnd && GetForegroundWindow() == hwnd) {
        const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
        const bool alt = (k->flags & LLKHF_ALTDOWN) != 0;
        const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool take = k->vkCode == VK_LWIN || k->vkCode == VK_RWIN || (k->vkCode == VK_TAB && alt) ||
                          (k->vkCode == VK_ESCAPE && (alt || ctrl));
        if (take) {
            const bool up = wp == WM_KEYUP || wp == WM_SYSKEYUP;
            LPARAM key = static_cast<LPARAM>((k->scanCode & 0xFF) << 16);
            if (k->flags & LLKHF_EXTENDED) key |= 1 << 24;
            if (up) key |= static_cast<LPARAM>(1u << 31);
            PostMessageW(hwnd, kMsgGrabbedKey, k->vkCode, key);
            // A release goes on to the system too, which may have seen the
            // press before the grab.
            if (!up) return 1;
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

}  // namespace

HWND grabWindow() { return g_grab.load(); }

void setGrabWindow(HWND hwnd) {
    g_grab.store(hwnd);
    if (hwnd && !g_grabThread.joinable()) {
        std::promise<DWORD> ready;
        auto started = ready.get_future();
        g_grabThread = std::thread([&ready] {
            MSG msg;
            PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // the queue, for WM_QUIT
            HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, grabProc, GetModuleHandleW(nullptr), 0);
            if (!hook) LOG_WARN("keyboard grab: SetWindowsHookEx failed (%lu)", GetLastError());
            ready.set_value(GetCurrentThreadId());
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            }
            if (hook) UnhookWindowsHookEx(hook);
        });
        g_grabThreadId = started.get();
    } else if (!hwnd && g_grabThread.joinable()) {
        PostThreadMessageW(g_grabThreadId, WM_QUIT, 0, 0);
        g_grabThread.join();
    }
}

}  // namespace bro::platform::win32
