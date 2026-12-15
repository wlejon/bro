#include "platform/desktop_bell.h"
#include "platform/desktop_platform.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif !defined(__APPLE__)
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace bro::platform::desktop {

#if defined(__APPLE__)
void platformBellMac();
#endif

namespace {
std::atomic<uint32_t> s_beepCount{0};

#if !defined(_WIN32) && !defined(__APPLE__)
std::string findInPath(const char* prog) {
    const char* pathEnv = std::getenv("PATH");
    if (!pathEnv || !*pathEnv) return {};
    std::string dirs(pathEnv);
    size_t start = 0;
    while (start <= dirs.size()) {
        size_t colon = dirs.find(':', start);
        std::string dir = (colon == std::string::npos) ? dirs.substr(start) : dirs.substr(start, colon - start);
        if (dir.empty()) dir = ".";
        std::string full = dir + "/" + prog;
        if (::access(full.c_str(), X_OK) == 0) return full;
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return {};
}

bool spawnDetachedBell(const std::string& exe) {
    pid_t pid = ::fork();
    if (pid < 0) return false;
    if (pid == 0) {
        // Double-fork so the immediate child exits right away and init reaps the player.
        pid_t grand = ::fork();
        if (grand == 0) {
            int devnull = ::open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                ::dup2(devnull, STDIN_FILENO);
                ::dup2(devnull, STDOUT_FILENO);
                ::dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) ::close(devnull);
            }
            char arg0[] = "canberra-gtk-play";
            char arg1[] = "-i";
            char arg2[] = "bell";
            char* argv[] = {arg0, arg1, arg2, nullptr};
            ::execv(exe.c_str(), argv);
            ::_exit(127);
        }
        ::_exit(0);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    return true;
}
#endif
}

bool beep() {
    s_beepCount.fetch_add(1, std::memory_order_relaxed);

    if (isHeadless()) {
        return true;
    }

#ifdef _WIN32
    return MessageBeep(MB_OK) != FALSE;
#elif defined(__APPLE__)
    platformBellMac();
    return true;
#else
    bool played = false;
    // Try terminal bell if attached to a TTY
    if (isatty(fileno(stderr))) {
        fputc('\a', stderr);
        fflush(stderr);
        played = true;
    } else if (isatty(fileno(stdout))) {
        fputc('\a', stdout);
        fflush(stdout);
        played = true;
    }

    // Try canberra sound event asynchronously if installed (no shell invocation).
    static std::once_flag s_probeOnce;
    static std::string s_canberraPath;
    std::call_once(s_probeOnce, [] { s_canberraPath = findInPath("canberra-gtk-play"); });
    if (!s_canberraPath.empty() && spawnDetachedBell(s_canberraPath)) {
        played = true;
    }

    return played || true;
#endif
}

uint32_t getHeadlessBeepCount() {
    return s_beepCount.load(std::memory_order_relaxed);
}

void resetHeadlessBeepCount() {
    s_beepCount.store(0, std::memory_order_relaxed);
}

} // namespace bro::platform::desktop
