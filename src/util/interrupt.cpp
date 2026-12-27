#include "util/interrupt.h"
#include "util/log.h"
#include "util/main_loop_wake.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace bro::util {

namespace {
std::atomic<bool> g_interrupted{false};
std::atomic<bool> g_shutdown{false};  // an Engine's end, not the user's word
std::atomic<bool> g_handlerInstalled{false};

#ifdef _WIN32
BOOL WINAPI consoleHandler(DWORD type) {
    switch (type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
            ::bro::util::requestInterrupt();
            return TRUE;
        default:
            return FALSE;
    }
}
#else
void sigintHandler(int /*sig*/) {
    // Strictly async-signal-safe: never acquire mutexes, post an event,
    // or format through stdio/localtime_r inside a POSIX signal handler.
    if (g_interrupted.exchange(true, std::memory_order_relaxed) || g_shutdown.load(std::memory_order_relaxed)) {
        static constexpr char kMsg[] = "Second interrupt received — forcing exit.\n";
        (void)!::write(STDERR_FILENO, kMsg, sizeof(kMsg) - 1);
        _exit(130);
    }
}
#endif
} // namespace

bool interrupted() {
    return g_interrupted.load(std::memory_order_relaxed) || g_shutdown.load(std::memory_order_relaxed);
}

void requestInterrupt() {
    if (g_interrupted.exchange(true) || g_shutdown.load(std::memory_order_relaxed)) {
        LOG_ERROR("Second interrupt received — forcing exit.");
        std::_Exit(130);
    }
    wakeMainLoop();
    LOG_INFO("Interrupt requested — stopping.");
}

void beginShutdown() {
    g_shutdown.store(true, std::memory_order_relaxed);
    wakeMainLoop();
}

void endShutdown() { g_shutdown.store(false, std::memory_order_relaxed); }

void leaveProcess(int code) {
    std::fflush(stdout);
    std::fflush(stderr);
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
#endif
    std::_Exit(code);
}

void installSignalHandler() {
    if (g_handlerInstalled.exchange(true))
        return;

#ifdef _WIN32
    SetConsoleCtrlHandler(consoleHandler, TRUE);
#else
    struct sigaction sa{};
    sa.sa_handler = sigintHandler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; // no SA_RESTART — let syscalls return EINTR
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
#endif
}

} // namespace bro::util
