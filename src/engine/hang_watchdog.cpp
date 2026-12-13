// The hang watchdog (hang_watchdog.h).

#include "engine/hang_watchdog.h"

#include "render/gpu_breadcrumbs.h"
#include "render/vulkan_context.h"
#include "util/crash_handler.h"
#include "util/log.h"
#include "util/page_pump.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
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
#include <unistd.h>
#endif

namespace bro::engine {

namespace {

std::mutex g_mu;
std::condition_variable g_cv;
bool g_stop = false;
std::thread g_thread;
std::function<render::VulkanContext*()> g_context;   // set before the thread starts
HangLimits g_limits;
std::atomic<uint64_t> g_reports{0};

bool deviceUp(const std::function<render::VulkanContext*()>& context) {
    render::VulkanContext* vk = context ? context() : nullptr;
    return vk && vk->device() != VK_NULL_HANDLE;
}

// What the GPU had done: its tickets, device loss, and the pass a hung GPU
// was in. Lock-free reads only.
std::string gpuState(const std::function<render::VulkanContext*()>& context) {
    if (!deviceUp(context)) return "no GPU device is up";
    render::VulkanContext* vk = context();
    render::VulkanQueue& q = vk->queue();
    char line[200];
    std::snprintf(line, sizeof line, "the GPU has finished ticket %llu of %llu issued%s",
                  static_cast<unsigned long long>(q.completedTicket()),
                  static_cast<unsigned long long>(q.issuedTicketNoLock()),
                  q.isDeviceLost() ? ", and the device is lost" : "");
    std::string out = line;
    if (const std::string where = render::gpuBreadcrumbsWhere(); !where.empty()) out += "; " + where;
    return out;
}

bool debuggerAttached() {
#ifdef _WIN32
    return IsDebuggerPresent() != 0;
#else
    return false;
#endif
}

// What a stall is, said once. On a thread of its own: a page thread hung
// holding the log's lock would hold this up, and must not hold up the exit.
void report(double ms, const std::function<render::VulkanContext*()>& context) {
    LOG_ERROR("hang: the page thread has not let the window's messages in for %.1f s", ms / 1000.0);
    LOG_ERROR("hang: %s", gpuState(context).c_str());
    util::dumpThreadBacktrace(util::pageThreadNativeId(), "the page thread, hung");
    if (util::writeProcessDump()) LOG_ERROR("hang: a minidump of every thread is written beside the log");
    if (g_limits.exitMs > 0 && deviceUp(context))
        LOG_ERROR("hang: the process exits if the page thread is still stopped at %.0f s", g_limits.exitMs / 1000.0);
}

void run() {
    bool reported = false;
    std::unique_lock<std::mutex> lock(g_mu);
    while (!g_cv.wait_for(lock, std::chrono::milliseconds(250), [] { return g_stop; })) {
        if (util::pagePumpCount() == 0) continue;   // (the page thread has not started)
        const double ms = util::msSinceLastPagePump();
        if (util::pageThreadInOsPump() || ms < g_limits.reportMs) {
            if (reported) {
                LOG_WARN("hang: the page thread is back");
                reported = false;
            }
            continue;
        }
        if (!reported) {
            reported = true;
            g_reports.fetch_add(1, std::memory_order_relaxed);
            std::thread([ms, context = g_context] { report(ms, context); }).detach();
        }
        // A page thread still bringing its GPU device up is waiting on the
        // driver and the OS, not hung for good: macOS CI saw vkCreateDevice
        // wait over 20 s on Metal's shader cache lock while another bro
        // started beside it. Reported, but not ended.
        if (g_limits.exitMs > 0 && ms >= g_limits.exitMs && !debuggerAttached() && deviceUp(g_context)) {
            std::fprintf(stderr, "hang: the page thread has been stopped %.1f s; exiting\n", ms / 1000.0);
            std::fflush(stderr);
#ifdef _WIN32
            TerminateProcess(GetCurrentProcess(), 3);
#else
            _exit(3);
#endif
        }
    }
}

}  // namespace

uint64_t hangReportCount() { return g_reports.load(std::memory_order_relaxed); }

void startHangWatchdog(std::function<render::VulkanContext*()> context, HangLimits limits) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_thread.joinable()) return;
    g_stop = false;
    g_context = std::move(context);
    g_limits = limits;
    g_thread = std::thread(run);
}

void stopHangWatchdog() {
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (!g_thread.joinable()) return;
        g_stop = true;
    }
    g_cv.notify_all();
    g_thread.join();
    std::lock_guard<std::mutex> lock(g_mu);
    g_context = nullptr;
}

}  // namespace bro::engine
