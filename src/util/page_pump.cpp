// Keeping the page thread answering while it is busy (page_pump.h).

#include "util/page_pump.h"
#include "util/boot_trace.h"

#include <atomic>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace bro::util {

namespace {

using Clock = std::chrono::steady_clock;

std::atomic<std::thread::id> g_pageThread{};
std::atomic<uint64_t> g_pageThreadNative{0};
std::atomic<bool> g_inOsPump{false};
std::atomic<PagePump> g_pump{nullptr};
std::atomic<void*> g_pumpCtx{nullptr};
thread_local bool t_inPump = false;

double nowMs() {
    return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
}

// The last pump, read by the script watchdog's thread.
std::atomic<double> g_lastPumpMs{0.0};
std::atomic<uint64_t> g_pumpCount{0};

std::mutex g_watchMutex;
PumpGap g_gap;
double g_watchStartMs = 0.0;

}  // namespace

void setPageThread() {
    g_pageThread.store(std::this_thread::get_id(), std::memory_order_relaxed);
#ifdef _WIN32
    g_pageThreadNative.store(GetCurrentThreadId(), std::memory_order_relaxed);
#else
    // pthread_t is an integer on Linux and a pointer on macOS.
    g_pageThreadNative.store((uint64_t)(uintptr_t)pthread_self(), std::memory_order_relaxed);
#endif
}

uint64_t pageThreadNativeId() { return g_pageThreadNative.load(std::memory_order_relaxed); }

void setPageThreadInOsPump(bool in) {
    if (!onPageThread()) return;
    // Coming out, the OS has just had the thread: a pump (noted before the
    // flag drops, so the watchdog never sees the stretch it spent there).
    if (!in) notePagePump();
    g_inOsPump.store(in, std::memory_order_relaxed);
}

bool pageThreadInOsPump() { return g_inOsPump.load(std::memory_order_relaxed); }

bool onPageThread() { return g_pageThread.load(std::memory_order_relaxed) == std::this_thread::get_id(); }

void setPagePump(PagePump pump, void* ctx) {
    if (pump) {
        g_pumpCtx.store(ctx, std::memory_order_relaxed);
        g_pump.store(pump, std::memory_order_release);
    } else {
        g_pump.store(nullptr, std::memory_order_release);
        g_pumpCtx.store(nullptr, std::memory_order_relaxed);
    }
}

void clearPagePump(void* ctx) {
    if (g_pumpCtx.load(std::memory_order_acquire) != ctx) return;
    g_pump.store(nullptr, std::memory_order_release);
    g_pumpCtx.store(nullptr, std::memory_order_relaxed);
}

namespace {
std::atomic<bool> g_eager{false};
}
void setEagerPagePump(bool eager) { g_eager.store(eager, std::memory_order_relaxed); }
bool eagerPagePump() { return g_eager.load(std::memory_order_relaxed); }

namespace {
thread_local int t_scriptGpuWaits = 0;
}
ScriptGpuWait::ScriptGpuWait() { ++t_scriptGpuWaits; }
ScriptGpuWait::~ScriptGpuWait() { --t_scriptGpuWaits; }
bool inScriptGpuWait() { return t_scriptGpuWaits > 0; }

bool inPagePump() { return t_inPump; }
bool pumpsWhileWaiting() { return g_pump.load(std::memory_order_acquire) != nullptr && onPageThread() && !t_inPump; }

void pumpPageThread(PumpReason reason) {
    if (t_inPump || !onPageThread()) return;
    PagePump pump = g_pump.load(std::memory_order_acquire);
    if (!pump) return;
    void* ctx = g_pumpCtx.load(std::memory_order_relaxed);
    struct Guard {
        bool& f;
        ~Guard() { f = false; }
    } guard{t_inPump};
    t_inPump = true;
    pump(reason, ctx);
    notePagePump(reason == PumpReason::Wait      ? "wait"
                 : reason == PumpReason::GpuWait ? "gpu wait"
                 : reason == PumpReason::InFrame ? "in frame"
                                                 : "interrupt");
}

namespace {

void noteGap(double last, double now) {
    std::lock_guard<std::mutex> lock(g_watchMutex);
    if (!g_gap.running) return;
    const double from = last > g_watchStartMs ? last : g_watchStartMs;
    if (now - from > g_gap.longestMs) {
        g_gap.longestMs = now - from;
        g_gap.endedAtMs = now - g_watchStartMs;
    }
}

}  // namespace

void notePagePump(const char* why) {
    if (!onPageThread()) return;
    const double now = nowMs();
    g_pumpCount.fetch_add(1, std::memory_order_relaxed);
    noteGap(g_lastPumpMs.exchange(now, std::memory_order_relaxed), now);
    bootPump(why);
}

uint64_t pagePumpCount() { return g_pumpCount.load(std::memory_order_relaxed); }

double msSinceLastPagePump() { return nowMs() - g_lastPumpMs.load(std::memory_order_relaxed); }

void startPumpWatch() {
    std::lock_guard<std::mutex> lock(g_watchMutex);
    if (g_gap.running) return;
    g_gap = PumpGap{};
    g_gap.running = true;
    g_watchStartMs = nowMs();
}

void stopPumpWatch() {
    // The stretch up to this point counts (from whichever thread presented).
    noteGap(g_lastPumpMs.load(std::memory_order_relaxed), nowMs());
    std::lock_guard<std::mutex> lock(g_watchMutex);
    g_gap.running = false;
}

PumpGap longestPumpGap() {
    std::lock_guard<std::mutex> lock(g_watchMutex);
    return g_gap;
}

}  // namespace bro::util
