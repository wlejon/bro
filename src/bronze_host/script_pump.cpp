// The script watchdog (script_pump.h).

#include "bronze_host/script_pump.h"

#include "util/page_pump.h"

#include "embed/embed.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>

namespace bro::bronze_host {

namespace {

namespace embed = bronze::embed;

std::mutex g_mutex;
std::condition_variable g_cv;
std::thread g_thread;
bool g_stop = false;

void onInterrupt(void*) { util::pumpPageThread(util::PumpReason::Interrupt); }

void watch(embed::HostInterrupt* target) {
    std::unique_lock<std::mutex> lock(g_mutex);
    while (!g_stop) {
        // Booting, or with the splash drawn from the pump; else, with the
        // first frame up, between frames that pump.
        const int interval = util::longestPumpGap().running || util::eagerPagePump() ? util::kPumpIntervalMs
                                                                                     : util::kStallPumpIntervalMs;
        if (util::msSinceLastPagePump() >= interval) embed::requestHostInterrupt(target);
        g_cv.wait_for(lock, std::chrono::milliseconds(interval / 2));
    }
}

// process.exit() leaves without the engine's shutdown, and exit() then
// destroys g_thread: a thread still joinable there calls std::terminate.
// Registered after g_thread is built, this runs before its destructor.
void joinAtExit() {
    if (!g_thread.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_stop = true;
    }
    g_cv.notify_all();
    g_thread.join();
}

}  // namespace

void startScriptPumpWatchdog() {
    if (g_thread.joinable()) return;
    static const bool atExit = (std::atexit(joinAtExit), true);
    (void)atExit;
    embed::HostInterrupt* target = embed::registerHostInterrupt(&onInterrupt, nullptr);
    g_stop = false;
    g_thread = std::thread(watch, target);
}

void stopScriptPumpWatchdog() {
    if (!g_thread.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_stop = true;
    }
    g_cv.notify_all();
    g_thread.join();
    embed::unregisterHostInterrupt();
}

}  // namespace bro::bronze_host
