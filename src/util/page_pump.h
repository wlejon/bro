#pragma once

/// Keeping the page thread answering while it is busy.
///
/// The page thread runs the page's scripts, its frames and the window's
/// event loop. A window system calls a window that stops taking its messages
/// for a few seconds hung ("not responding" on Windows), so a long stretch of
/// work on that thread — a script's top level calling natives that compile
/// kernels, build pipelines or wait on the GPU — has to let the OS in.
///
/// The engine installs a pump (setPagePump): it lets the OS process the
/// window's messages without dispatching them to the page (they stay queued
/// for the next frame's poll), and draws the splash while it is up, or else,
/// while the page boots, the page's markup as it stands. It never runs page
/// script: no timers, no rAF, no input dispatch. Two things call it:
///
///   - waitPumping / runPumping: a native that blocks (a compile, a pipeline
///     build, a GPU wait) does its work on another thread, or waits, and
///     pumps whenever kPumpIntervalMs have passed since the last pump. The
///     same code runs headless, where the pump only notes that it ran; off
///     the page thread or with no pump installed the work runs inline.
///   - the script watchdog (bronze_host/script_pump.h): a stretch of script
///     longer than kPumpIntervalMs without a pump (kStallPumpIntervalMs once
///     the first frame is up and the splash gone) is interrupted at its next
///     loop backedge or call to pump (PumpReason::Interrupt).
///
/// Every place the page thread let the OS in notes it (notePagePump), which
/// gives the boot's longest gap between pumps, the stretch a window system
/// judges (longestPumpGap, logged beside "first frame").

#include <chrono>
#include <cstdint>
#include <future>
#include <type_traits>
#include <utility>

namespace bro::util {

enum class PumpReason : unsigned char {
    Wait,       // a native waiting on CPU work (a compile): may draw
    GpuWait,    // a native waiting on the GPU: the OS's messages only (it
                // holds frame resources a frame would recycle)
    Interrupt,  // between two steps of a script: the OS's messages, and the
                // splash while it is up (drawn within the frame slot held)
    InFrame,    // inside a frame's GPU recording (a scene pass building a
                // pipeline): as Interrupt, never a boot frame of the page
};

using PagePump = void (*)(PumpReason reason, void* ctx);

/// How long the page thread goes between pumps while it waits or runs script.
constexpr int kPumpIntervalMs = 16;
/// How long a stretch of script goes before it is interrupted to pump once
/// frames run, each of which pumps of itself.
constexpr int kStallPumpIntervalMs = 250;

/// While something is drawn from the pump (the splash), a stretch of script
/// is interrupted every kPumpIntervalMs, frames running or not.
void setEagerPagePump(bool eager);
bool eagerPagePump();

/// Held by a native a script called while it waits on the GPU for its own
/// work (a kernel's dispatch or read), not inside the engine's frame
/// machinery: its waits pump as an Interrupt (the splash may be drawn), and
/// pump every kPumpIntervalMs across many short waits too.
class ScriptGpuWait {
public:
    ScriptGpuWait();
    ~ScriptGpuWait();
    ScriptGpuWait(const ScriptGpuWait&) = delete;
    ScriptGpuWait& operator=(const ScriptGpuWait&) = delete;
};
bool inScriptGpuWait();

/// The calling thread is the page thread (the engine's, once at startup).
void setPageThread();
bool onPageThread();
/// The page thread's OS id (Windows: its thread id; elsewhere its
/// pthread_t), 0 before setPageThread. For the hang watchdog's stack.
uint64_t pageThreadNativeId();

/// The page thread is inside the OS's event pump (platform::pumpEvents),
/// where the OS may run a modal loop (a window dragged or resized) for as
/// long as the user holds it: read from any thread (the hang watchdog).
void setPageThreadInOsPump(bool in);
bool pageThreadInOsPump();

/// The engine's pump; null to remove.
void setPagePump(PagePump pump, void* ctx = nullptr);
/// Remove the pump only if it belongs to `ctx`.
void clearPagePump(void* ctx);
/// Run the pump now, on the page thread (a no-op elsewhere, with none
/// installed, or from inside a pump). Notes the pump.
void pumpPageThread(PumpReason reason);
/// The page thread is inside the pump (a modal loop the OS runs from it
/// must not run a frame).
bool inPagePump();
/// Whether waits on this thread pump: the page thread with a pump installed.
bool pumpsWhileWaiting();

/// A point where the page thread let the OS process its messages; `why`
/// names it in the boot trace (util/boot_trace.h).
void notePagePump(const char* why = "os");
/// Milliseconds since the last noted pump.
double msSinceLastPagePump();
/// How many pumps have been noted.
uint64_t pagePumpCount();

/// The gap watch: from start (the window is up) to stop (the first frame).
struct PumpGap {
    double longestMs = 0.0;  // the longest stretch with no pump
    double endedAtMs = 0.0;  // when it ended, ms since the watch started
    bool running = false;
};
void startPumpWatch();
void stopPumpWatch();
PumpGap longestPumpGap();

/// Wait for `ready(timeoutMs)` (true once the awaited work is done; it may
/// block up to timeoutMs), pumping the page thread each kPumpIntervalMs
/// since the last pump.
template <class Ready>
void waitPumpingUntil(Ready&& ready, PumpReason reason = PumpReason::Wait) {
    if (!pumpsWhileWaiting()) {
        while (!ready(-1)) {
        }
        return;
    }
    // Paced by the last pump, not by this wait: a run of short waits (one
    // pipeline build after another, each done inside the interval) would
    // otherwise never pump at all.
    for (;;) {
        const double since = msSinceLastPagePump();
        if (since >= kPumpIntervalMs) {
            pumpPageThread(reason);
            continue;
        }
        if (ready(kPumpIntervalMs - static_cast<int>(since))) return;
    }
}

template <class Future>
void waitPumpingFor(Future& f, PumpReason reason = PumpReason::Wait) {
    waitPumpingUntil(
        [&](int ms) {
            if (ms < 0) {
                f.wait();
                return true;
            }
            return f.wait_for(std::chrono::milliseconds(ms)) == std::future_status::ready;
        },
        reason);
}

/// `f.get()`, pumping the page thread while it is not ready. A caller in the
/// middle of recording GPU work passes PumpReason::GpuWait (nothing drawn).
template <class T>
T waitPumping(std::future<T>& f, PumpReason reason = PumpReason::Wait) {
    waitPumpingFor(f, reason);
    return f.get();
}
template <class T>
decltype(auto) waitPumping(const std::shared_future<T>& f, PumpReason reason = PumpReason::Wait) {
    waitPumpingFor(f, reason);
    return f.get();
}

/// `fn()`, run on another thread while the page thread pumps; inline where
/// waits do not pump. Exceptions reach the caller. `fn` must not need the
/// page thread (script, its thread-locals) to finish.
template <class Fn>
auto runPumping(Fn&& fn, PumpReason reason = PumpReason::Wait) -> std::invoke_result_t<Fn&> {
    if (!pumpsWhileWaiting() || inPagePump()) return fn();
    auto f = std::async(std::launch::async, [&fn]() -> std::invoke_result_t<Fn&> { return fn(); });
    return waitPumping(f, reason);
}

}  // namespace bro::util
