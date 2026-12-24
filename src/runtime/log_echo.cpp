#include "runtime/log_echo.h"

#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include "platform/desktop_platform.h"
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace bro::runtime {
namespace {

struct Echo {
    std::mutex mu;
#ifdef _WIN32
    HANDLE from = INVALID_HANDLE_VALUE, to = INVALID_HANDLE_VALUE;
    bool ready() const { return from != INVALID_HANDLE_VALUE && to != INVALID_HANDLE_VALUE; }
    int read(char* into, int most) {
        DWORD n = 0;
        return ReadFile(from, into, DWORD(most), &n, nullptr) ? int(n) : 0;
    }
    bool write(const char* text, int count) {
        for (DWORD n = 0; count > 0; text += n, count -= int(n))
            if (!WriteFile(to, text, DWORD(count), &n, nullptr) || !n) return false;
        return true;
    }
    void drop() { CloseHandle(to), to = INVALID_HANDLE_VALUE; }
#else
    int from = -1, to = -1;
    bool ready() const { return from >= 0 && to >= 0; }
    int read(char* into, int most) { return int(::read(from, into, size_t(most))); }
    bool write(const char* text, int count) {
        // A reader that has gone away is not to end the app.
        sigset_t pipe, before;
        sigemptyset(&pipe);
        sigaddset(&pipe, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &pipe, &before);
        bool ok = true;
        while (ok && count > 0) {
            const ssize_t n = ::write(to, text, size_t(count));
            if (n > 0) text += n, count -= int(n);
            else ok = false;
        }
        if (!ok) {
            int got = 0;
            sigset_t waiting;
            if (sigpending(&waiting) == 0 && sigismember(&waiting, SIGPIPE)) sigwait(&pipe, &got);
        }
        pthread_sigmask(SIG_SETMASK, &before, nullptr);
        return ok;
    }
    void drop() { ::close(to), to = -1; }
#endif

    void copy() {
        std::lock_guard lock(mu);
        char text[16384];
        while (ready()) {
            const int n = read(text, sizeof text);
            if (n <= 0) return;
            if (!write(text, n)) drop();
        }
    }
};

// Never destroyed: its thread runs until the process ends.
Echo& echo() {
    static Echo* e = new Echo();
    return *e;
}

}  // namespace

void keepLaunchersOutput() {
    Echo& e = echo();
#ifdef _WIN32
    for (DWORD which : {STD_ERROR_HANDLE, STD_OUTPUT_HANDLE}) {
        HANDLE h = GetStdHandle(which);
        if (!h || h == INVALID_HANDLE_VALUE) continue;
        const DWORD type = GetFileType(h);
        if (type != FILE_TYPE_DISK && type != FILE_TYPE_PIPE) continue;
        if (DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &e.to, 0, FALSE, DUPLICATE_SAME_ACCESS)) return;
        e.to = INVALID_HANDLE_VALUE;
    }
#else
    for (int fd : {STDERR_FILENO, STDOUT_FILENO}) {
        struct stat s{};
        if (fstat(fd, &s) != 0 || !(S_ISREG(s.st_mode) || S_ISFIFO(s.st_mode))) continue;
        e.to = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        if (e.to >= 0) return;
    }
#endif
}

bool echoLog(const std::string& path) {
    Echo& e = echo();
#ifdef _WIN32
    if (e.to == INVALID_HANDLE_VALUE) return false;
    e.from = CreateFileW(platform::desktop::utf8ToWide(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
    if (e.to < 0) return false;
    e.from = open(path.c_str(), O_RDONLY | O_CLOEXEC);
#endif
    if (!e.ready()) return false;
    std::thread([&e] {
        for (;;) {
            e.copy();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }).detach();
    return true;
}

void finishLogEcho() {
    std::fflush(stdout);
    std::fflush(stderr);
    echo().copy();
}

}  // namespace bro::runtime
