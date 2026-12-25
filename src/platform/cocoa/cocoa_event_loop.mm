// The Cocoa event loop: AppKit's events pumped to the windows (which fill the
// event queue), and the queue handed to the engine.
#include "platform/cocoa/cocoa_window.h"
#include "platform/event_loop.h"
#include "util/interrupt.h"
#include "util/page_pump.h"

#include <algorithm>
#include <atomic>

namespace bro::platform::cocoa {

namespace {

constexpr short kWakeSubtype = 0x6272;
/// How long AppKit keeps a pump before it is in a loop of its own.
constexpr double kModalAfterS = 0.020;
constexpr double kModalTickS = 1.0 / 60.0;

std::deque<Event> g_queue;
std::atomic<bool> g_waiting{false};

class CocoaEventLoop;
CocoaEventLoop* g_loop = nullptr;

struct InOsPump {
    InOsPump() { util::setPageThreadInOsPump(true); }
    ~InOsPump() { util::setPageThreadInOsPump(false); }
};

// AppKit runs an event loop of its own, inside the dispatch of one event, for
// as long as the user holds a window's edge, has a menu open or carries a
// drag. This timer, in every run-loop mode those use, ticks once a poll has
// been going for longer than any plain one. Outside a poll it never fires.
class ModalTimer {
public:
    explicit ModalTimer(void (*tick)()) {
        CFRunLoopTimerContext context{};
        context.info = reinterpret_cast<void*>(tick);
        m_timer = CFRunLoopTimerCreate(nullptr, never(), kModalTickS, 0, 0,
                                       [](CFRunLoopTimerRef, void* info) { reinterpret_cast<void (*)()>(info)(); }, &context);
        CFRunLoopAddTimer(CFRunLoopGetMain(), m_timer, kCFRunLoopCommonModes);
    }
    ~ModalTimer() {
        CFRunLoopTimerInvalidate(m_timer);
        CFRelease(m_timer);
    }
    ModalTimer(const ModalTimer&) = delete;
    ModalTimer& operator=(const ModalTimer&) = delete;
    void arm() { CFRunLoopTimerSetNextFireDate(m_timer, CFAbsoluteTimeGetCurrent() + kModalAfterS); }
    void disarm() { CFRunLoopTimerSetNextFireDate(m_timer, never()); }

private:
    static CFAbsoluteTime never() { return CFAbsoluteTimeGetCurrent() + 1.0e10; }
    CFRunLoopTimerRef m_timer;
};

class CocoaEventLoop final : public EventLoop {
public:
    CocoaEventLoop() : m_modalTimer(&cocoa::modalTick) {
        setupApplication();
        g_loop = this;
    }
    ~CocoaEventLoop() override {
        if (g_loop == this) g_loop = nullptr;
    }

    void pollEvents() override {
        {
            InOsPump in;
            m_polling = true;
            m_modalTimer.arm();
            pumpMessages();
            m_modalTimer.disarm();
            m_polling = false;
        }
        pollGamepads(*this);
        while (!g_queue.empty()) {
            const Event e = std::move(g_queue.front());
            g_queue.pop_front();
            dispatch(e);
        }
    }

    void setModalWindowEventHook(std::function<void()> hook) override { m_modalHook = std::move(hook); }
    void modalTick() {
        if (!m_polling || m_inTick || !m_modalHook) return;
        m_inTick = true;
        m_modalHook();
        m_inTick = false;
    }

    void dispatch(const Event& e);

    bool canWaitEvents() const override { return true; }

    void waitEvents(double timeoutMs) override {
        if (g_queue.empty() && !m_wakePending.exchange(false, std::memory_order_acq_rel)) {
            InOsPump in;
            waitForMessage(timeoutMs);
        }
        m_wakePending.store(false, std::memory_order_release);
    }

    void wake() override {
        if (!m_wakePending.exchange(true, std::memory_order_acq_rel)) wakeWait();
    }

private:
    ModalTimer m_modalTimer;
    std::function<void()> m_modalHook;
    bool m_polling = false, m_inTick = false;
    std::atomic<bool> m_wakePending{false};
};

void CocoaEventLoop::dispatch(const Event& e) {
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
        case Event::Kind::PointerSamples: if (onPointerSamples) onPointerSamples(w, 0, e.samples); break;
        case Event::Kind::PointerLeft: if (onPointerLeft) onPointerLeft(w); break;
        case Event::Kind::Wheel: if (onWheel) onWheel(w, e.x, e.y, e.dx, e.dy); break;
        case Event::Kind::KeyDown: if (onKeyDown) onKeyDown(w, e.a, e.b, e.mods, e.repeat); break;
        case Event::Kind::KeyUp: if (onKeyUp) onKeyUp(w, e.a, e.b, e.mods, false); break;
        case Event::Kind::Text: {
            // Asked here, not when the key came: the click that focused the
            // field may have been ahead of it in this queue.
            const CocoaWindow* window = windowById(w);
            if (onTextInput && window && window->takesText()) onTextInput(w, e.text);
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
        case Event::Kind::Occluded: if (onOccluded) onOccluded(w); break;
        case Event::Kind::Exposed: if (onExposed) onExposed(w); break;
        case Event::Kind::ScaleChanged: if (onDisplayScaleChanged) onDisplayScaleChanged(w); break;
        case Event::Kind::ThemeChanged: if (onSystemThemeChanged) onSystemThemeChanged(); break;
    }
}

bool isPointerEvent(const Event& e) {
    return e.kind == Event::Kind::MouseMove || e.kind == Event::Kind::MouseDown || e.kind == Event::Kind::MouseUp;
}

bool isWake(NSEvent* e) { return e.type == NSEventTypeApplicationDefined && e.subtype == kWakeSubtype; }

void deliver(NSEvent* e) {
    if (isWake(e)) return;
    const NSEventType type = e.type;
    if (type == NSEventTypeKeyDown || type == NSEventTypeKeyUp || type == NSEventTypeFlagsChanged) {
        CocoaWindow* window = windowOf(e.window);
        if (window && !window->nswindow().attachedSheet) {
            keyEvent(*window, e);
            // The view answers no key itself: AppKit has only its menus'
            // shortcuts left to look for.
            if (!menusTakeKey(*window, e)) return;
        }
    }
    [NSApp sendEvent:e];
}

}  // namespace

void post(Event e) {
    // Only the newest size counts: an edge drag queues one per step while its
    // frames, which run at the window's size as it is, go on inside the poll.
    if (e.kind == Event::Kind::Resize)
        std::erase_if(g_queue, [&](const Event& q) { return q.kind == e.kind && q.window == e.window; });
    g_queue.push_back(std::move(e));
    if (g_waiting.load(std::memory_order_relaxed)) wakeWait();
}

void dropQueuedPointerEvents() { std::erase_if(g_queue, isPointerEvent); }

void modalTick() {
    if (g_loop) g_loop->modalTick();
}

void wakeWait() {
    @autoreleasepool {
        [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                            location:NSZeroPoint
                                       modifierFlags:0
                                           timestamp:0
                                        windowNumber:0
                                             context:nil
                                             subtype:kWakeSubtype
                                               data1:0
                                               data2:0]
                 atStart:NO];
    }
}

void pumpMessages() {
    if (!NSApp) return;
    @autoreleasepool {
        // Up to what is waiting now: input that keeps coming is the next frame's.
        const NSTimeInterval start = NSProcessInfo.processInfo.systemUptime;
        while (NSEvent* e = [NSApp nextEventMatchingMask:NSEventMaskAny
                                               untilDate:NSDate.distantPast
                                                  inMode:NSDefaultRunLoopMode
                                                 dequeue:YES]) {
            deliver(e);
            if (e.timestamp > start) break;
        }
    }
}

void waitForMessage(double timeoutMs) {
    if (!NSApp) return;
    @autoreleasepool {
        NSDate* until = timeoutMs < 0.0 ? NSDate.distantFuture : [NSDate dateWithTimeIntervalSinceNow:timeoutMs / 1000.0];
        g_waiting.store(true, std::memory_order_relaxed);
        [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:NO];
        g_waiting.store(false, std::memory_order_relaxed);
    }
}

std::unique_ptr<EventLoop> createEventLoop() { return std::make_unique<CocoaEventLoop>(); }

}  // namespace bro::platform::cocoa
