// The Win32 event loop: Windows' messages pumped into the event queue
// (win32_messages.cpp fills it), and the queue handed to the engine.
#include "platform/desktop_platform.h"
#include "platform/event_loop.h"
#include "platform/win32/win32_window.h"
#include "util/interrupt.h"
#include "util/log.h"
#include "util/page_pump.h"

#include <ole2.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>

namespace bro::platform::win32 {

namespace {

std::deque<Event> g_queue;
bool g_keepHidden = false;

class Win32EventLoop;
Win32EventLoop* g_loop = nullptr;

struct InOsPump {
    InOsPump() { util::setPageThreadInOsPump(true); }
    ~InOsPump() { util::setPageThreadInOsPump(false); }
};

class Win32EventLoop final : public EventLoop {
public:
    Win32EventLoop()
        : m_wake(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
          m_timer(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)) {
        g_loop = this;
    }
    ~Win32EventLoop() override {
        if (g_loop == this) g_loop = nullptr;
        CloseHandle(m_wake);
        if (m_timer) CloseHandle(m_timer);
    }

    void pollEvents() override {
        runPendingDrag();  // one begun by input that did not come through here
        // A click-through window whose pointer crossed what takes input.
        for (Win32Window* w : allWindows()) w->applyClickThrough();
        {
            InOsPump in;
            pumpMessages();
        }
        pollGamepads(*this);
        while (!g_queue.empty()) {
            const Event e = std::move(g_queue.front());
            g_queue.pop_front();
            dispatch(e);
            // A handler that began a drag: it starts now, outside the
            // dispatch, and what it did is on the queue when it ends.
            runPendingDrag();
        }
    }

    void setModalWindowEventHook(std::function<void()> hook) override { m_modalHook = std::move(hook); }
    void modalTick() {
        if (m_modalHook) m_modalHook();
    }

    void dispatch(const Event& e);

    bool canWaitEvents() const override { return true; }

    // Waits on the message queue, wake() and a high-resolution timer at
    // once: to the fraction of a millisecond asked for.
    void waitEvents(double timeoutMs) override {
        if (!g_queue.empty()) return;
        InOsPump in;
        double left = timeoutMs < 0.0 ? 1.0e9 : timeoutMs;
        const bool pads = gamepadsNeedPolling();
        while (left > 0.0) {
            const double step = pads ? std::min(left, 4.0) : left;
            HANDLE handles[2] = {m_wake, m_timer};
            DWORD count = 1, ms = INFINITE;
            if (m_timer) {
                LARGE_INTEGER due{};
                due.QuadPart = -static_cast<LONGLONG>(step * 1.0e4);  // 100 ns
                SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE);
                count = 2;
            } else {
                ms = static_cast<DWORD>(std::max(1.0, step));
            }
            const DWORD r = MsgWaitForMultipleObjectsEx(count, handles, ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (r == WAIT_FAILED) {
                LOG_ERROR("event wait failed (%lu)", GetLastError());
                Sleep(1);
                break;
            }
            const bool timedOut = r == WAIT_TIMEOUT || (m_timer && r == WAIT_OBJECT_0 + 1);
            if (!timedOut || (pads && gamepadMoved())) break;
            left -= step;
        }
        if (m_timer) CancelWaitableTimer(m_timer);
        m_wakePending.store(false, std::memory_order_release);
    }

    void wake() override {
        if (!m_wakePending.exchange(true, std::memory_order_acq_rel)) SetEvent(m_wake);
    }

private:
    HANDLE m_wake;   // auto-reset: ends the wait under way, or the next one
    HANDLE m_timer;  // null before Windows 10 1803
    std::atomic<bool> m_wakePending{false};
    std::function<void()> m_modalHook;
};

void Win32EventLoop::dispatch(const Event& e) {
    const uint32_t w = e.window;
    switch (e.kind) {
        case Event::Kind::Quit:
            // A page with work to save may refuse (its beforeunload).
            if (onQuitRequested && !onQuitRequested()) break;
            // Like Ctrl+C: script stops at once, and a second one hard-exits.
            util::requestInterrupt();
            m_quit = true;
            if (onQuit) onQuit();
            break;
        case Event::Kind::CloseRequested: if (onCloseRequested) onCloseRequested(w); break;
        case Event::Kind::Resize:
            if (onResize) onResize(w, static_cast<uint32_t>(e.x), static_cast<uint32_t>(e.y));
            break;
        case Event::Kind::MouseDown: if (onMouseDown) onMouseDown(w, e.x, e.y, static_cast<uint8_t>(e.a)); break;
        case Event::Kind::MouseUp: if (onMouseUp) onMouseUp(w, e.x, e.y, static_cast<uint8_t>(e.a)); break;
        case Event::Kind::MouseMove: if (onMouseMove) onMouseMove(w, e.x, e.y, e.dx, e.dy); break;
        case Event::Kind::PointerLeft: if (onPointerLeft) onPointerLeft(w); break;
        case Event::Kind::Wheel: if (onWheel) onWheel(w, e.x, e.y, e.dx, e.dy); break;
        case Event::Kind::KeyDown: if (onKeyDown) onKeyDown(w, e.a, e.b, e.mods, e.flag); break;
        case Event::Kind::KeyUp: if (onKeyUp) onKeyUp(w, e.a, e.b, e.mods, false); break;
        case Event::Kind::Text: {
            // Asked here, not when the key came: the click that focused the
            // field may have been ahead of it in this queue.
            Win32Window* window = nullptr;
            for (Win32Window* each : allWindows())
                if (each->windowId() == w) window = each;
            if (onTextInput && (!e.flag || (window && window->takesText()))) onTextInput(w, e.text);
            break;
        }
        case Event::Kind::Editing: if (onTextEditing) onTextEditing(w, e.text, e.a, e.b); break;
        case Event::Kind::DropFiles: if (onDropFile) onDropFile(w, e.paths, e.x, e.y); break;
        case Event::Kind::DropText: if (onDropText) onDropText(w, e.text, e.x, e.y); break;
        case Event::Kind::OwnDragMotion: if (onOwnDragMotion) onOwnDragMotion(w, e.x, e.y); break;
        case Event::Kind::OwnDragLeave: if (onOwnDragLeave) onOwnDragLeave(w); break;
        case Event::Kind::OwnDragDrop: if (onOwnDragDrop) onOwnDragDrop(w, e.x, e.y); break;
        case Event::Kind::OwnDragEnd: if (onOwnDragEnd) onOwnDragEnd(e.text); break;
        case Event::Kind::FocusGained: if (onFocusGained) onFocusGained(w); break;
        case Event::Kind::FocusLost: if (onFocusLost) onFocusLost(w); break;
        case Event::Kind::Minimized: if (onMinimized) onMinimized(w); break;
        case Event::Kind::Maximized: if (onMaximized) onMaximized(w); break;
        case Event::Kind::Restored: if (onRestored) onRestored(w); break;
        case Event::Kind::Exposed: if (onExposed) onExposed(w); break;
        case Event::Kind::ScaleChanged: if (onDisplayScaleChanged) onDisplayScaleChanged(w); break;
        case Event::Kind::ThemeChanged: if (onSystemThemeChanged) onSystemThemeChanged(); break;
        case Event::Kind::FingerDown: if (onFingerDown) onFingerDown(w, e.finger, e.x, e.y, e.pressure); break;
        case Event::Kind::FingerMove: if (onFingerMove) onFingerMove(w, e.finger, e.x, e.y, e.pressure); break;
        case Event::Kind::FingerUp: if (onFingerUp) onFingerUp(w, e.finger, e.x, e.y); break;
        case Event::Kind::FingerCancel: if (onFingerCancel) onFingerCancel(w, e.finger, e.x, e.y); break;
        case Event::Kind::PointerSamples: if (onPointerSamples) onPointerSamples(w, e.finger, e.samples); break;
    }
}

bool isPointerEvent(const Event& e) {
    return e.kind == Event::Kind::MouseMove || e.kind == Event::Kind::MouseDown || e.kind == Event::Kind::MouseUp;
}

}  // namespace

void post(Event e) {
    // Only the newest size counts: an edge drag queues one per step while its
    // frames, which run at the window's size as it is, go on inside the poll.
    if (e.kind == Event::Kind::Resize)
        std::erase_if(g_queue, [&](const Event& q) { return q.kind == e.kind && q.window == e.window; });
    g_queue.push_back(std::move(e));
}
std::deque<Event>& eventQueue() { return g_queue; }

void dropQueuedPointerEvents() {
    g_queue.erase(std::remove_if(g_queue.begin(), g_queue.end(), isPointerEvent), g_queue.end());
}

void dispatchNow(const Event& e) {
    if (g_loop) g_loop->dispatch(e);
}

void modalTick() {
    if (g_loop) g_loop->modalTick();
}

void pumpMessages() {
    // Up to what is waiting now: input that keeps coming is the next frame's.
    const DWORD start = GetTickCount();
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            Event e{};
            e.kind = Event::Kind::Quit;
            post(std::move(e));
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (static_cast<LONG>(msg.time - start) > 0) break;
    }
    releaseStaleKeys();
}

std::unique_ptr<EventLoop> createEventLoop() { return std::make_unique<Win32EventLoop>(); }

// --- Setup ---

void setupProcess() {
    static const bool done = [] {
        util::installSignalHandler();
        // Refused when the program's manifest chose already.
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        timeBeginPeriod(1);  // sleeps and waits to the millisecond
        return true;
    }();
    (void)done;
}

const wchar_t* windowClassName() { return L"bro_window"; }

bool setupWindows() {
    static const bool ok = [] {
        setupProcess();
        const HRESULT ole = OleInitialize(nullptr);
        if (FAILED(ole)) LOG_WARN("OleInitialize failed (0x%08lx): no drag and drop", static_cast<unsigned long>(ole));
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = windowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        // The executable's own icon until the app's is set.
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
        wc.lpszClassName = windowClassName();
        if (!RegisterClassExW(&wc)) {
            LOG_ERROR("RegisterClassEx failed (%lu)", GetLastError());
            return false;
        }
        return true;
    }();
    return ok;
}

void setKeepHidden(bool on) { g_keepHidden = on; }
bool keepHidden() { return g_keepHidden; }

}  // namespace bro::platform::win32
