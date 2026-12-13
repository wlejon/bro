#pragma once

// The hang watchdog: a window whose page thread stops for good is reported
// and then ended, instead of left frozen for the user to kill.
//
// A thread of its own reads how long the page thread has gone without
// letting the OS in (util::msSinceLastPagePump; every frame, idle wait and
// pumping native notes one). Time the page thread spends inside the OS's own
// event pump does not count (util::pageThreadInOsPump: a window dragged or
// resized is the OS's modal loop, for as long as the user holds it).
//
//   - Past kReportMs, once per stall: an error in the log saying how long,
//     what the GPU had done (the probe: its tickets, device loss, the pass a
//     hung GPU was in, render/gpu_breadcrumbs.h), the page thread's stack,
//     and a minidump of the process at the crash dump path (kept with the
//     log by the next launch: util/crash_reports.h).
//   - Past kExitMs, the process exits (code 3), unless a debugger is
//     attached (a breakpoint stops the page thread too) or the page thread
//     is waiting on the driver's start-up work (render::DriverStartupWait:
//     device creation, the pipeline cache's load).
//   - A stall that ends is logged as over.
//
// Windowed runs only: headless and server runs have their callers' timeouts
// (a headless test starts it itself: __host.startHangWatchdog).

#include <cstdint>
#include <functional>

namespace bro::render {
class VulkanContext;
}

namespace bro::engine {

constexpr int kHangReportMs = 5000;
constexpr int kHangExitMs = 20000;

struct HangLimits {
    int reportMs = kHangReportMs;
    int exitMs = kHangExitMs;   // 0: never exit (a headless test of the report)
};

/// Start the watchdog. `context` gives the engine's GPU context (null: none
/// yet), called from the watchdog's threads; what they read of it takes no
/// lock a hung thread could hold. Idempotent.
void startHangWatchdog(std::function<render::VulkanContext*()> context, HangLimits limits = {});
/// Stop it and wait for its thread.
void stopHangWatchdog();

/// How many stalls the watchdog has reported in this process.
uint64_t hangReportCount();

}  // namespace bro::engine
