// The Win32 window procedure: messages into events (win32::post), and the
// pointer: buttons, wheel, touch, relative mode and the cursor.
#include "platform/desktop_badge.h"
#include "platform/desktop_hotkeys.h"
#include "platform/win32/win32_window.h"
#include "util/log.h"

#include <windowsx.h>
#include <dbt.h>

#include <algorithm>
#include <vector>

namespace bro::platform {

namespace {

constexpr UINT_PTR kModalTimer = 0x62726F;
uint64_t g_nextFinger = 1;

using Kind = win32::Event::Kind;

win32::Event event(Kind kind, uint32_t window) {
    win32::Event e{};
    e.kind = kind;
    e.window = window;
    return e;
}

unsigned heldInMessage(WPARAM keys) {
    unsigned held = 0;
    if (keys & MK_LBUTTON) held |= 1u << 1;
    if (keys & MK_MBUTTON) held |= 1u << 2;
    if (keys & MK_RBUTTON) held |= 1u << 3;
    if (keys & MK_XBUTTON1) held |= 1u << 4;
    if (keys & MK_XBUTTON2) held |= 1u << 5;
    return held;
}

// When a pen or finger reported: finer than the message's tick, where Windows
// says.
double reportMs(const POINTER_INFO& p) {
    static const double perMs = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart) / 1000.0;
    }();
    return p.PerformanceCount ? static_cast<double>(p.PerformanceCount) / perMs : static_cast<double>(p.dwTime);
}

// Whether the mouse message in hand is one Windows made from a pen.
bool fromPen() {
    return (static_cast<DWORD>(GetMessageExtraInfo()) & 0xFFFFFF80u) == 0xFF515700u;
}

HCURSOR systemCursor(CursorShape shape) {
    LPSTR id = IDC_ARROW;  // an integer, whichever string type it wears
    switch (shape) {
        case CursorShape::Pointer:    id = IDC_HAND; break;
        case CursorShape::Text:       id = IDC_IBEAM; break;
        case CursorShape::Move:       id = IDC_SIZEALL; break;
        case CursorShape::Crosshair:  id = IDC_CROSS; break;
        case CursorShape::Wait:       id = IDC_WAIT; break;
        case CursorShape::Progress:   id = IDC_APPSTARTING; break;
        case CursorShape::NotAllowed: id = IDC_NO; break;
        case CursorShape::ResizeEW:   id = IDC_SIZEWE; break;
        case CursorShape::ResizeNS:   id = IDC_SIZENS; break;
        case CursorShape::ResizeNESW: id = IDC_SIZENESW; break;
        case CursorShape::ResizeNWSE: id = IDC_SIZENWSE; break;
        case CursorShape::None:       return nullptr;
        default: break;
    }
    return LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(id));  // shared: never destroyed
}

}  // namespace

LRESULT CALLBACK win32::windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* self = static_cast<Win32Window*>(reinterpret_cast<const CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    Win32Window* self = windowOf(hwnd);
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCCREATE) return self->handle(msg, reinterpret_cast<WPARAM>(hwnd), lp);
    return self->handle(msg, wp, lp);
}

LRESULT Win32Window::handle(UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        m_hwnd = reinterpret_cast<HWND>(wp);
        return DefWindowProcW(m_hwnd, msg, 0, lp);
    }
    LRESULT result = 0;
    static const UINT buttonMade = RegisterWindowMessageW(L"TaskbarButtonCreated");
    if (msg == buttonMade) desktop::badgeNewButton(m_hwnd);
    if (imeMessage(msg, wp, lp, result)) return result;

    switch (msg) {
        // --- The window ---
        case WM_CLOSE:
            win32::post(event(Kind::CloseRequested, m_id));
            // The last window's close is the app's quit.
            if (win32::allWindows().size() == 1) win32::post(event(Kind::Quit, m_id));
            return 0;

        case WM_SIZE:
            sized(wp);
            return 0;

        case WM_WINDOWPOSCHANGING:
            if (m_exactSize) return 0;
            break;

        case WM_WINDOWPOSCHANGED: {
            // WM_SIZE and WM_MOVE come out of DefWindowProc.
            const LRESULT r = DefWindowProcW(m_hwnd, msg, wp, lp);
            if (m_relativeApplied) applyRelative();
            return r;
        }

        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            if (m_fullscreen) {
                mm->ptMaxTrackSize = {32767, 32767};
                return 0;
            }
            const RECT f = frame();
            const LONG fw = f.right - f.left, fh = f.bottom - f.top;
            mm->ptMinTrackSize = {fw + std::max(1, toPx(float(m_minW))), fh + std::max(1, toPx(float(m_minH)))};
            mm->ptMaxTrackSize = {m_maxW ? fw + toPx(float(m_maxW)) : 32767, m_maxH ? fh + toPx(float(m_maxH)) : 32767};
            if (m_borderless) {
                // A maximized borderless window leaves the taskbar visible.
                MONITORINFO mi{};
                mi.cbSize = sizeof mi;
                if (GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
                    mm->ptMaxPosition = {mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top};
                    mm->ptMaxSize = {mi.rcWork.right - mi.rcWork.left, mi.rcWork.bottom - mi.rcWork.top};
                }
            }
            return 0;
        }

        case WM_GETDPISCALEDSIZE: {
            // The size to have at another display's scale: the same in CSS px.
            // Windows' own answer scales the frame too, a pixel or two off.
            if (!m_scaled || m_fullscreen || IsZoomed(m_hwnd) || IsIconic(m_hwnd)) break;
            const UINT dpi = static_cast<UINT>(wp);
            const float to = static_cast<float>(dpi) / static_cast<float>(GetDpiForWindow(m_hwnd));
            const RECT f = frameAt(dpi);
            auto* size = reinterpret_cast<SIZE*>(lp);
            size->cx = static_cast<LONG>(std::lround(m_clientW * to)) + f.right - f.left;
            size->cy = static_cast<LONG>(std::lround(m_clientH * to)) + f.bottom - f.top;
            return TRUE;
        }

        case WM_DPICHANGED: {
            // To a display of another scale, at the size asked for above.
            const float before = m_cssScale;
            refreshScale();
            if (!m_creating) {
                if (m_scaled && !m_fullscreen) {
                    const RECT* r = reinterpret_cast<const RECT*>(lp);
                    SetWindowPos(m_hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                }
                win32::post(event(Kind::ScaleChanged, m_id));
                if (m_cssScale != before) {
                    win32::Event e = event(Kind::Resize, m_id);
                    e.x = static_cast<float>(toCss(m_clientW));
                    e.y = static_cast<float>(toCss(m_clientH));
                    win32::post(std::move(e));
                }
            }
            return 0;
        }

        case WM_DISPLAYCHANGE:
            if (!m_creating) win32::post(event(Kind::ScaleChanged, m_id));
            break;

        case WM_ERASEBKGND:
            // Black once, for the moment before the first frame.
            if (!m_erased) {
                m_erased = true;
                RECT r{};
                GetClientRect(m_hwnd, &r);
                FillRect(reinterpret_cast<HDC>(wp), &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            }
            return 1;

        case WM_PAINT:
            ValidateRect(m_hwnd, nullptr);
            if (!m_creating) win32::post(event(Kind::Exposed, m_id));
            return 0;

        case WM_SETTINGCHANGE:
            if (lp && lstrcmpiW(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet") == 0) {
                applyTheme();
                if (win32::allWindows().front() == this) win32::post(event(Kind::ThemeChanged, m_id));
            }
            break;

        case WM_DEVICECHANGE:
            if (wp == DBT_DEVNODES_CHANGED) win32::gamepadDevicesChanged();
            break;

        case WM_ENTERSIZEMOVE:
        case WM_ENTERMENULOOP:
            modalLoop(true);
            return 0;
        case WM_EXITSIZEMOVE:
        case WM_EXITMENULOOP:
            modalLoop(false);
            return 0;
        case WM_TIMER:
            if (wp == kModalTimer) {
                win32::modalTick();
                return 0;
            }
            break;

        case WM_SYSCOMMAND:
            // Alt and F10 are the page's: there is no menu bar to open.
            if ((wp & 0xFFF0) == SC_KEYMENU) return 0;
            if (m_fullscreen && ((wp & 0xFFF0) == SC_SCREENSAVE || (wp & 0xFFF0) == SC_MONITORPOWER)) return 0;
            break;

        case WM_HOTKEY:
            desktop::simulateGlobalHotkeyId(static_cast<uint32_t>(wp));
            return 0;

        // --- Keys ---
        case WM_SETFOCUS: focusChanged(true); return 0;
        case WM_KILLFOCUS: focusChanged(false); return 0;

        case WM_SYSKEYDOWN:
            if (wp == VK_F4 && win32::grabWindow() != m_hwnd) break;  // Alt+F4: WM_CLOSE
            [[fallthrough]];
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP:
        case win32::kMsgGrabbedKey:
            win32::keyMessage(m_id, wp, lp);
            return 0;
        case WM_CHAR:
            charMessage(static_cast<wchar_t>(wp));
            return 0;
        case WM_SYSCHAR:  // Alt with a character: DefWindowProc would beep
        case WM_DEADCHAR:
        case WM_SYSDEADCHAR:
            return 0;

        // --- The pointer ---
        case WM_MOUSEMOVE: mouseMoved(lp, wp); return 0;
        case WM_MOUSELEAVE:
            m_pointerIn = false;
            win32::post(event(Kind::PointerLeft, m_id));
            return 0;
        case WM_LBUTTONDOWN: mouseButton(1, true, lp); return 0;
        case WM_LBUTTONUP: mouseButton(1, false, lp); return 0;
        case WM_MBUTTONDOWN: mouseButton(2, true, lp); return 0;
        case WM_MBUTTONUP: mouseButton(2, false, lp); return 0;
        case WM_RBUTTONDOWN: if (!m_penBarrel) mouseButton(3, true, lp); return 0;
        case WM_RBUTTONUP: if (!m_penBarrel) mouseButton(3, false, lp); return 0;
        case WM_XBUTTONDOWN: mouseButton(GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? 4 : 5, true, lp); return TRUE;
        case WM_XBUTTONUP: mouseButton(GET_XBUTTON_WPARAM(wp) == XBUTTON1 ? 4 : 5, false, lp); return TRUE;
        case WM_CAPTURECHANGED:
            // Another window took the pointer: a release may have gone to it.
            if (reinterpret_cast<HWND>(lp) != m_hwnd && m_buttons) {
                WPARAM held = 0;
                const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
                if (GetAsyncKeyState(swapped ? VK_RBUTTON : VK_LBUTTON) & 0x8000) held |= MK_LBUTTON;
                if (GetAsyncKeyState(swapped ? VK_LBUTTON : VK_RBUTTON) & 0x8000) held |= MK_RBUTTON;
                if (GetAsyncKeyState(VK_MBUTTON) & 0x8000) held |= MK_MBUTTON;
                if (GetAsyncKeyState(VK_XBUTTON1) & 0x8000) held |= MK_XBUTTON1;
                if (GetAsyncKeyState(VK_XBUTTON2) & 0x8000) held |= MK_XBUTTON2;
                releaseMissedButtons(held);
            }
            return 0;
        case WM_MOUSEWHEEL: wheel(0, GET_WHEEL_DELTA_WPARAM(wp) / float(WHEEL_DELTA), lp); return 0;
        case WM_MOUSEHWHEEL: wheel(GET_WHEEL_DELTA_WPARAM(wp) / float(WHEEL_DELTA), 0, lp); return 0;
        case WM_INPUT:
            if (m_relativeApplied) rawMotion(reinterpret_cast<HRAWINPUT>(lp));
            break;  // DefWindowProc frees the input
        case WM_POINTERDOWN:
        case WM_POINTERUPDATE:
        case WM_POINTERUP:
        case WM_POINTERCAPTURECHANGED:
            // Touch, taken here, is not also turned into mouse messages. A
            // pen stays a mouse.
            if (pointerMessage(msg, wp)) return 0;
            break;
        case WM_SETCURSOR:
            if (LOWORD(lp) != HTCLIENT) break;
            applyCursor();
            return TRUE;
        default:
            break;
    }
    return DefWindowProcW(m_hwnd, msg, wp, lp);
}

// --- The window ---

void Win32Window::sized(WPARAM how) {
    if (how == SIZE_MAXHIDE || how == SIZE_MAXSHOW) return;
    const Show now = how == SIZE_MINIMIZED ? Show::Minimized : how == SIZE_MAXIMIZED ? Show::Maximized : Show::Normal;
    if (now != m_shown) {
        m_shown = now;
        if (!m_creating)
            win32::post(event(now == Show::Minimized ? Kind::Minimized
                              : now == Show::Maximized ? Kind::Maximized : Kind::Restored, m_id));
    }
    if (now == Show::Minimized) return;  // it keeps the size it comes back at
    RECT r{};
    GetClientRect(m_hwnd, &r);
    if (r.right == m_clientW && r.bottom == m_clientH) return;
    m_clientW = r.right;
    m_clientH = r.bottom;
    if (m_creating) return;
    win32::Event e = event(Kind::Resize, m_id);
    e.x = static_cast<float>(toCss(m_clientW));
    e.y = static_cast<float>(toCss(m_clientH));
    win32::post(std::move(e));
    // An edge being dragged: draw at this size now, not a timer tick later.
    if (m_modalDepth > 0) win32::modalTick();
}

// Windows runs its own message loop while the user holds the title bar, an
// edge or the system menu, and pollEvents does not return until it ends.
void Win32Window::modalLoop(bool entered) {
    if (entered) {
        if (m_modalDepth++ == 0) SetTimer(m_hwnd, kModalTimer, USER_TIMER_MINIMUM, nullptr);
    } else if (m_modalDepth > 0 && --m_modalDepth == 0) {
        KillTimer(m_hwnd, kModalTimer);
    }
}

void Win32Window::focusChanged(bool focused) {
    if (focused == m_focused) return;
    if (!focused) win32::releaseKeys(m_id);
    m_focused = focused;
    applyRelative();
    if (focused) placeIme();
    win32::post(event(focused ? Kind::FocusGained : Kind::FocusLost, m_id));
}

// --- The pointer ---

void Win32Window::mouseMoved(LPARAM lp, WPARAM keys) {
    const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    const bool pen = fromPen();
    if (!m_pointerIn) {
        m_pointerIn = true;
        m_reported = static_cast<DWORD>(GetMessageTime());  // what came before was elsewhere
        TRACKMOUSEEVENT t{};
        t.cbSize = sizeof t;
        t.dwFlags = TME_LEAVE;
        t.hwndTrack = m_hwnd;
        TrackMouseEvent(&t);
    } else if (p.x == m_pointer.x && p.y == m_pointer.y && !(pen && m_buttons)) {
        // Windows repeats the last move when windows change. A pen held still
        // may be pressing harder.
        return;
    }
    if (m_buttons & ~heldInMessage(keys)) releaseMissedButtons(keys);
    if (m_relativeApplied) return;  // rawMotion reports it
    if (!pen) mouseReports(p);
    win32::Event e = event(Kind::MouseMove, m_id);
    e.x = css(p.x);
    e.y = css(p.y);
    if (m_pointer.x != -1 || m_pointer.y != -1) {
        e.dx = css(p.x - m_pointer.x);
        e.dy = css(p.y - m_pointer.y);
    }
    m_pointer = p;
    win32::post(std::move(e));
}

// The window holds the pointer from the first press to the last release, so
// a drag is followed out of it.
void Win32Window::mouseButton(int button, bool down, LPARAM lp) {
    const unsigned bit = 1u << button;
    if (!down && !(m_buttons & bit)) return;  // pressed elsewhere, or already released
    // The barrel button goes up ahead of the tip.
    if (m_penBarrel && !down && button == 1) penBarrel(false, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
    if (m_pen && down && !m_penBarrel && !fromPen()) mouseReports({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
    m_buttons = down ? m_buttons | bit : m_buttons & ~bit;
    win32::Event e = event(down ? Kind::MouseDown : Kind::MouseUp, m_id);
    e.a = button;
    e.x = css(m_relativeApplied ? m_pointer.x : GET_X_LPARAM(lp));
    e.y = css(m_relativeApplied ? m_pointer.y : GET_Y_LPARAM(lp));
    win32::post(std::move(e));
    if (down && m_buttons == bit) SetCapture(m_hwnd);
    else if (!m_buttons && GetCapture() == m_hwnd) ReleaseCapture();
}

void Win32Window::releaseMissedButtons(WPARAM keys) {
    unsigned held = heldInMessage(keys);
    if (m_penBarrel) held |= 1u << 3;  // no message says it is held; the tip takes it along
    for (int b = 1; b <= 5; ++b) {
        if ((m_buttons & (1u << b)) && !(held & (1u << b)))
            mouseButton(b, false, MAKELPARAM(m_pointer.x, m_pointer.y));
    }
}

void Win32Window::forgetButtons() {
    m_buttons = 0;
    m_penBarrel = false;
    if (GetCapture() == m_hwnd) ReleaseCapture();
}

void Win32Window::wheel(float dx, float dy, LPARAM lp) {
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    ScreenToClient(m_hwnd, &p);
    if (m_relativeApplied) p = m_pointer;
    win32::Event e = event(Kind::Wheel, m_id);
    e.x = css(p.x);
    e.y = css(p.y);
    e.dx = dx;
    e.dy = dy;
    win32::post(std::move(e));
}

void Win32Window::rawMotion(HRAWINPUT input) {
    RAWINPUT raw{};
    UINT size = sizeof raw;
    if (GetRawInputData(input, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1)) return;
    if (raw.header.dwType != RIM_TYPEMOUSE) return;
    const RAWMOUSE& m = raw.data.mouse;
    LONG dx = m.lLastX, dy = m.lLastY;
    if (m.usFlags & MOUSE_MOVE_ABSOLUTE) {
        // Remote desktop, a virtual machine, a tablet: 0..65535 over the
        // display or the whole desktop.
        const bool all = (m.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
        const POINT at{MulDiv(m.lLastX, GetSystemMetrics(all ? SM_CXVIRTUALSCREEN : SM_CXSCREEN), 65535),
                       MulDiv(m.lLastY, GetSystemMetrics(all ? SM_CYVIRTUALSCREEN : SM_CYSCREEN), 65535)};
        const bool first = m_lastAbsolute.x < 0;
        dx = first ? 0 : at.x - m_lastAbsolute.x;
        dy = first ? 0 : at.y - m_lastAbsolute.y;
        m_lastAbsolute = at;
    }
    if (!dx && !dy) return;
    // A mouse that reports 8000 times a second is one move a frame.
    auto& queue = win32::eventQueue();
    if (!queue.empty() && queue.back().kind == Kind::MouseMove && queue.back().flag && queue.back().window == m_id) {
        queue.back().dx += css(dx);
        queue.back().dy += css(dy);
        return;
    }
    win32::Event e = event(Kind::MouseMove, m_id);
    e.flag = true;
    e.x = css(m_pointer.x);
    e.y = css(m_pointer.y);
    e.dx = css(dx);
    e.dy = css(dy);
    win32::post(std::move(e));
}

bool Win32Window::pointerMessage(UINT msg, WPARAM wp) {
    const UINT32 id = GET_POINTERID_WPARAM(wp);
    POINTER_INPUT_TYPE type = PT_POINTER;
    if (!GetPointerType(id, &type)) return false;
    if (type == PT_PEN && msg != WM_POINTERCAPTURECHANGED) penReports(id);
    if (type != PT_TOUCH) return false;
    auto it = m_touches.find(id);
    if (msg == WM_POINTERCAPTURECHANGED) {
        if (it == m_touches.end()) return true;
        win32::Event e = event(Kind::FingerCancel, m_id);
        e.finger = it->second;
        m_touches.erase(it);
        win32::post(std::move(e));
        return true;
    }
    POINTER_TOUCH_INFO info{};
    if (!GetPointerTouchInfo(id, &info)) return false;
    POINT p = info.pointerInfo.ptPixelLocation;
    ScreenToClient(m_hwnd, &p);
    Kind kind = Kind::FingerMove;
    if (msg == WM_POINTERDOWN) {
        kind = Kind::FingerDown;
        it = m_touches.insert_or_assign(id, g_nextFinger++).first;
    } else if (it == m_touches.end()) {
        return true;  // hovering, or down on the frame
    } else if (info.pointerInfo.pointerFlags & POINTER_FLAG_CANCELED) {
        kind = Kind::FingerCancel;
    } else if (msg == WM_POINTERUP) {
        kind = Kind::FingerUp;
    }
    win32::Event e = event(kind, m_id);
    e.finger = it->second;
    e.x = css(p.x);
    e.y = css(p.y);
    e.pressure = (info.touchMask & TOUCH_MASK_PRESSURE) ? info.pressure / 1024.0f : 1.0f;
    if (kind == Kind::FingerUp || kind == Kind::FingerCancel) m_touches.erase(it);
    UINT32 count = std::max<UINT32>(1, info.pointerInfo.historyCount);
    if (kind == Kind::FingerMove) {
        std::vector<POINTER_TOUCH_INFO> history(count, info);
        if (count == 1 || GetPointerTouchInfoHistory(id, &count, history.data())) {
            win32::Event reports = event(Kind::PointerSamples, m_id);
            reports.finger = e.finger;
            for (size_t i = std::min<size_t>(count, history.size()); i-- > 0;) {  // newest first
                POINT at = history[i].pointerInfo.ptPixelLocation;
                ScreenToClient(m_hwnd, &at);
                PointerSample s;
                s.device = PointerSample::Device::Touch;
                s.time = reportMs(history[i].pointerInfo);
                s.x = css(at.x);
                s.y = css(at.y);
                s.pressure = (history[i].touchMask & TOUCH_MASK_PRESSURE) ? history[i].pressure / 1024.0f : 1.0f;
                reports.samples.push_back(s);
            }
            win32::post(std::move(reports));
        }
    }
    win32::post(std::move(e));
    return true;
}

// What the pen reported since its last message, ahead of the mouse message
// DefWindowProc makes of it.
void Win32Window::penReports(UINT32 pointerId) {
    POINTER_PEN_INFO now{};
    if (!GetPointerPenInfo(pointerId, &now)) return;
    UINT32 count = std::max<UINT32>(1, now.pointerInfo.historyCount);
    std::vector<POINTER_PEN_INFO> history(count);
    if (count == 1 || !GetPointerPenInfoHistory(pointerId, &count, history.data())) {
        history.assign(1, now);
        count = 1;
    }
    win32::Event e = event(Kind::PointerSamples, m_id);
    for (size_t i = std::min<size_t>(count, history.size()); i-- > 0;) {  // newest first
        const POINTER_PEN_INFO& pen = history[i];
        POINT at = pen.pointerInfo.ptPixelLocation;
        ScreenToClient(m_hwnd, &at);
        PointerSample s;
        s.device = PointerSample::Device::Pen;
        s.time = reportMs(pen.pointerInfo);
        s.eraser = (pen.penFlags & (PEN_FLAG_INVERTED | PEN_FLAG_ERASER)) != 0;
        s.x = css(at.x);
        s.y = css(at.y);
        // A pen that does not measure pressure reads as a held button does.
        if (pen.penMask & PEN_MASK_PRESSURE) s.pressure = pen.pressure / 1024.0f;
        if (pen.penMask & PEN_MASK_TILT_X) s.tiltX = static_cast<float>(pen.tiltX);
        if (pen.penMask & PEN_MASK_TILT_Y) s.tiltY = static_cast<float>(pen.tiltY);
        if (pen.penMask & PEN_MASK_ROTATION) s.twist = static_cast<float>(pen.rotation % 360);
        e.samples.push_back(s);
    }
    m_pen = true;
    win32::post(std::move(e));
    // Windows makes a mouse press of the tip alone, the right button's when the
    // barrel button is held as it lands, and nothing of the barrel after that.
    const bool barrel = (now.penFlags & PEN_FLAG_BARREL) != 0;
    if ((m_buttons & (1u << 1)) && barrel != m_penBarrel) {
        POINT at = now.pointerInfo.ptPixelLocation;
        ScreenToClient(m_hwnd, &at);
        penBarrel(barrel, at);
    }
}

void Win32Window::penBarrel(bool down, POINT p) {
    if (down == m_penBarrel) return;
    m_penBarrel = true;  // while the press is made, too: mouseButton asks
    mouseButton(3, down, MAKELPARAM(p.x, p.y));
    m_penBarrel = down;
}

// The mouse's positions since the last move told, which Windows merges into
// one message, and that it is a mouse again after a pen.
void Win32Window::mouseReports(POINT p) {
    const DWORD since = m_reported;
    m_reported = static_cast<DWORD>(GetMessageTime());
    POINT screen = p;
    ClientToScreen(m_hwnd, &screen);
    MOUSEMOVEPOINT at{};
    at.x = screen.x & 0xFFFF;
    at.y = screen.y & 0xFFFF;
    at.time = m_reported;
    MOUSEMOVEPOINT points[64];
    const int count = GetMouseMovePointsEx(sizeof(MOUSEMOVEPOINT), &at, points, 64, GMMP_USE_DISPLAY_POINTS);
    win32::Event e = event(Kind::PointerSamples, m_id);
    for (int i = 0; i < count; ++i) {  // newest first; -1 when this move is not known
        if (static_cast<LONG>(points[i].time - since) <= 0) break;
        // 16 bits of a signed coordinate: a display left of or above the first.
        POINT q{static_cast<short>(points[i].x), static_cast<short>(points[i].y)};
        ScreenToClient(m_hwnd, &q);
        PointerSample s;
        s.time = static_cast<double>(points[i].time);
        s.x = css(q.x);
        s.y = css(q.y);
        e.samples.push_back(s);
    }
    if (e.samples.size() < 2) {
        e.samples.assign(1, PointerSample{});
        e.samples[0].time = static_cast<double>(m_reported);
        e.samples[0].x = css(p.x);
        e.samples[0].y = css(p.y);
    }
    m_pen = false;
    std::reverse(e.samples.begin(), e.samples.end());
    win32::post(std::move(e));
}

// --- The cursor ---

void Win32Window::applyCursor() { SetCursor(m_relativeApplied ? nullptr : systemCursor(m_cursorShape)); }

void Win32Window::setShape(CursorShape shape) {
    if (shape == m_cursorShape) return;
    m_cursorShape = shape;
    if (m_pointerIn || m_buttons) applyCursor();
}

void Win32Window::setRelativeMode(bool enabled) {
    m_relative = enabled;
    applyRelative();
}

// Relative mode, while the window has the keyboard: motion comes from the
// device (raw input: no acceleration, no edge of the screen), and the cursor
// is hidden and held where it was, so it is still there afterwards.
void Win32Window::applyRelative() {
    const bool on = m_relative && m_focused;
    if (on) {
        RECT client{};
        GetClientRect(m_hwnd, &client);
        POINT p{};
        GetCursorPos(&p);
        ScreenToClient(m_hwnd, &p);
        if (!PtInRect(&client, p)) p = {client.right / 2, client.bottom / 2};
        if (!m_relativeApplied) {
            m_pointer = p;
            m_lastAbsolute = {-1, -1};
        }
        POINT at = m_pointer;
        ClientToScreen(m_hwnd, &at);
        const RECT hold{at.x, at.y, at.x + 1, at.y + 1};
        ClipCursor(&hold);
    }
    if (on == m_relativeApplied) return;
    m_relativeApplied = on;
    RAWINPUTDEVICE device{};
    device.usUsagePage = 0x01;
    device.usUsage = 0x02;  // a mouse
    device.dwFlags = on ? 0 : RIDEV_REMOVE;
    device.hwndTarget = on ? m_hwnd : nullptr;
    if (!RegisterRawInputDevices(&device, 1, sizeof device))
        LOG_WARN("pointer lock: RegisterRawInputDevices failed (%lu)", GetLastError());
    if (!on) ClipCursor(nullptr);
    if (m_pointerIn || on) applyCursor();
}

void Win32Window::warp(float x, float y) {
    if (m_keepHidden) return;
    POINT p{toPx(x), toPx(y)};
    ClientToScreen(m_hwnd, &p);
    SetCursorPos(p.x, p.y);
}

}  // namespace bro::platform
