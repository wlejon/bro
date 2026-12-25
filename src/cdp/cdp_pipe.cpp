// The pipe's two threads: one blocked reading, one writing what is queued.
// Neither is joined: a read ends only when the other end closes, which may be
// after this process has gone.

#include "cdp/cdp_pipe.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <stdlib.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace bro::cdp {

namespace {

constexpr int kIn = 3, kOut = 4;
constexpr size_t kMaxMessage = size_t{256} * 1024 * 1024;
constexpr size_t kChunk = 64 * 1024;
constexpr std::chrono::seconds kLastWrites{2};

#ifdef _WIN32

using End = HANDLE;

bool there(End e) { return e != INVALID_HANDLE_VALUE; }

// The CRT took over the descriptors this process was started with; asking it
// for one there is not would end the process, but for the handler.
End endOf(int fd) {
    const _invalid_parameter_handler none = [](const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {};
    const _invalid_parameter_handler was = _set_thread_local_invalid_parameter_handler(none);
    const intptr_t h = _get_osfhandle(fd);
    _set_thread_local_invalid_parameter_handler(was);
    if (h == -1 || h == -2) return INVALID_HANDLE_VALUE;
    const End end = reinterpret_cast<End>(h);
    if (GetFileType(end) != FILE_TYPE_PIPE) return INVALID_HANDLE_VALUE;
    SetHandleInformation(end, HANDLE_FLAG_INHERIT, 0);  // not for the processes we start
    return end;
}

// How many bytes; negative at the end.
int64_t readSome(End e, char* to, size_t n) {
    DWORD got = 0;
    return ReadFile(e, to, static_cast<DWORD>(n), &got, nullptr) ? static_cast<int64_t>(got) : -1;
}

int64_t writeSome(End e, const char* from, size_t n) {
    DWORD put = 0;
    return WriteFile(e, from, static_cast<DWORD>(n), &put, nullptr) ? static_cast<int64_t>(put) : -1;
}

#else

using End = int;

bool there(End e) { return e >= 0; }

End endOf(int fd) {
    struct stat s {};
    if (::fstat(fd, &s) != 0 || !(S_ISFIFO(s.st_mode) || S_ISSOCK(s.st_mode))) return -1;
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);  // not for the processes we start
    return fd;
}

int64_t readSome(End e, char* to, size_t n) {
    ssize_t got = 0;
    do got = ::read(e, to, n);
    while (got < 0 && errno == EINTR);
    return got > 0 ? static_cast<int64_t>(got) : -1;
}

int64_t writeSome(End e, const char* from, size_t n) {
    ssize_t put = 0;
    do put = ::write(e, from, n);
    while (put < 0 && errno == EINTR);
    return put < 0 ? -1 : static_cast<int64_t>(put);
}

#endif

struct Ends {
    End in, out;
};

const Ends& ends() {
    static const Ends e{endOf(kIn), endOf(kOut)};
    return e;
}

bool writeAll(End e, const std::string& bytes) {
    for (size_t at = 0; at < bytes.size();) {
        const int64_t n = writeSome(e, bytes.data() + at, std::min(kChunk, bytes.size() - at));
        if (n < 0) return false;
        at += static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

struct Pipe::State {
    std::function<void(std::string)> got;
    std::function<void()> ended;
    std::mutex mu;
    std::condition_variable changed;
    std::deque<std::string> out;  // under mu, as are these
    bool writing = false;
    bool closing = false;
    bool broken = false;          // nobody reads any more

    bool open() {
        std::lock_guard<std::mutex> lk(mu);
        return !closing;
    }
};

bool Pipe::given() { return there(ends().in) && there(ends().out); }

bool Pipe::open(std::function<void(std::string)> got, std::function<void()> ended) {
    if (!given() || state_) return false;
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);  // a write to a parent that went is an error, not our end
#endif
    state_ = std::make_shared<State>();
    state_->got = std::move(got);
    state_->ended = std::move(ended);

    std::thread([s = state_, in = ends().in] {
        std::string held;
        std::vector<char> buf(kChunk);
        while (held.size() <= kMaxMessage) {
            const int64_t n = readSome(in, buf.data(), buf.size());
            if (n < 0) break;
            size_t from = held.size();
            held.append(buf.data(), static_cast<size_t>(n));
            size_t start = 0;
            for (size_t end; (end = held.find('\0', from)) != std::string::npos; from = start = end + 1)
                if (s->open()) s->got(held.substr(start, end - start));
            held.erase(0, start);
        }
        if (s->open()) s->ended();
    }).detach();

    std::thread([s = state_, out = ends().out] {
        std::unique_lock<std::mutex> lk(s->mu);
        for (;;) {
            s->changed.wait(lk, [&] { return !s->out.empty() || s->closing; });
            if (s->out.empty()) return;
            const std::string text = std::move(s->out.front());
            s->out.pop_front();
            s->writing = true;
            lk.unlock();
            const bool ok = writeAll(out, text);
            lk.lock();
            s->writing = false;
            if (!ok) {
                s->broken = true;
                s->out.clear();
            }
            s->changed.notify_all();
        }
    }).detach();
    return true;
}

void Pipe::send(std::string_view text) {
    if (!state_) return;
    std::string bytes(text);
    bytes += '\0';
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (state_->broken) return;
        state_->out.push_back(std::move(bytes));
    }
    state_->changed.notify_all();
}

void Pipe::close() {
    if (!state_) return;
    std::unique_lock<std::mutex> lk(state_->mu);
    state_->closing = true;
    state_->changed.notify_all();
    state_->changed.wait_for(lk, kLastWrites, [&] { return state_->out.empty() && !state_->writing; });
    lk.unlock();
    state_.reset();
}

}  // namespace bro::cdp
