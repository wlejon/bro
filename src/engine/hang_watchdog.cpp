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
#include <cstdlib>
#include <fstream>
#include <memory>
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
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>
#else
#include <unistd.h>
#endif

namespace bro::engine {

namespace {

std::mutex g_mu;
std::condition_variable g_cv;
bool g_stop = false;
std::thread g_thread;
std::thread g_reportThread;
std::shared_ptr<std::atomic<bool>> g_alive;
std::function<render::VulkanContext*()> g_context;   // set before the thread starts
HangLimits g_limits;
std::atomic<uint64_t> g_reports{0};

// What the GPU had done: its tickets, device loss, and the pass a hung GPU
// was in. Lock-free reads only.
std::string gpuState(const std::function<render::VulkanContext*()>& context,
                     const std::shared_ptr<std::atomic<bool>>& alive) {
    if (!alive || !alive->load(std::memory_order_acquire)) return "engine shutting down";
    render::VulkanContext* vk = context ? context() : nullptr;
    if (!vk || vk->device() == VK_NULL_HANDLE) return "no GPU device is up";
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
#elif defined(__linux__)
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("TracerPid:", 0) == 0) {
            return std::strtol(line.c_str() + 10, nullptr, 10) != 0;
        }
    }
    return false;
#elif defined(__APPLE__)
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid()};
    struct kinfo_proc info{};
    size_t size = sizeof(info);
    if (sysctl(mib, 4, &info, &size, nullptr, 0) == 0) {
        return (info.kp_proc.p_flag & P_TRACED) != 0;
    }
    return false;
#else
    return false;
#endif
}

// What a stall is, said once. On a thread of its own: a page thread hung
// holding the log's lock would hold this up, and must not hold up the exit.
void report(double ms, const std::function<render::VulkanContext*()>& context,
            const std::shared_ptr<std::atomic<bool>>& alive, HangLimits limits) {
    LOG_ERROR("hang: the page thread has not let the window's messages in for %.1f s", ms / 1000.0);
    LOG_ERROR("hang: %s", gpuState(context, alive).c_str());
    util::dumpThreadBacktrace(util::pageThreadNativeId(), "the page thread, hung");
    if (util::writeProcessDump()) LOG_ERROR("hang: a minidump of every thread is written beside the log");
    if (limits.exitMs > 0 && render::DriverStartupWait::active())
        LOG_ERROR("hang: the page thread is waiting on the driver's start-up work, which does not end the process");
    else if (limits.exitMs > 0)
        LOG_ERROR("hang: the process exits if the page thread is still stopped at %.0f s", limits.exitMs / 1000.0);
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
            std::thread oldReport = std::move(g_reportThread);
            auto ctxCopy = g_context;
            auto aliveCopy = g_alive;
            const HangLimits limitsCopy = g_limits;
            lock.unlock();
            if (oldReport.joinable()) oldReport.join();
            lock.lock();
            if (!g_stop) {
                g_reportThread = std::thread([ms, ctxCopy = std::move(ctxCopy), aliveCopy = std::move(aliveCopy),
                                              limitsCopy] { report(ms, ctxCopy, aliveCopy, limitsCopy); });
            }
        }
        // A page thread waiting on the driver's start-up work is not hung
        // for good (render::DriverStartupWait): reported, but not ended.
        if (g_limits.exitMs > 0 && ms >= g_limits.exitMs && !debuggerAttached() &&
            !render::DriverStartupWait::active()) {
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
    // process.exit() skips the engine's stopHangWatchdog, and exit() then
    // destroys the threads: one still joinable there calls std::terminate.
    // Registered after they are built, this runs before their destructors.
    static const bool atExit = (std::atexit([] { stopHangWatchdog(); }), true);
    (void)atExit;
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_thread.joinable()) return;
    g_stop = false;
    g_alive = std::make_shared<std::atomic<bool>>(true);
    g_context = std::move(context);
    g_limits = limits;
    g_thread = std::thread(run);
}

void stopHangWatchdog() {
    std::thread reportToJoin;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (!g_thread.joinable()) return;
        g_stop = true;
        if (g_alive) g_alive->store(false, std::memory_order_release);
    }
    g_cv.notify_all();
    g_thread.join();
    {
        std::lock_guard<std::mutex> lock(g_mu);
        reportToJoin = std::move(g_reportThread);
    }
    if (reportToJoin.joinable()) reportToJoin.join();
    std::lock_guard<std::mutex> lock(g_mu);
    g_context = nullptr;
    g_alive.reset();
}

}  // namespace bro::engine
