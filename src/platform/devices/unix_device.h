#pragma once

// What the Linux and macOS backends share: descriptors, and waiting on one so
// that another thread can end the wait.

#include "platform/devices/backend.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <unistd.h>
#include <utility>

namespace bro::platform::devices {

class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) : fd_(fd) {}
    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd& operator=(Fd&& o) noexcept {
        std::swap(fd_, o.fd_);
        return *this;
    }
    ~Fd() {
        if (fd_ >= 0) ::close(fd_);
    }
    int get() const { return fd_; }
    explicit operator bool() const { return fd_ >= 0; }

private:
    int fd_ = -1;
};

/// A flag that wakes a poll.
class Flag {
public:
    Flag() {
        int ends[2] = {-1, -1};
        if (::pipe(ends) != 0) return;
        for (const int e : ends) {
            ::fcntl(e, F_SETFD, FD_CLOEXEC);
            ::fcntl(e, F_SETFL, O_NONBLOCK);
        }
        out_ = Fd(ends[0]);
        in_ = Fd(ends[1]);
    }
    void set() const {
        const char c = 1;
        (void)!::write(in_.get(), &c, 1);
    }
    void reset() const {
        char buf[64];
        while (::read(out_.get(), buf, sizeof(buf)) > 0) {}
    }
    bool isSet() const {
        pollfd p{out_.get(), POLLIN, 0};
        return ::poll(&p, 1, 0) > 0;
    }
    int fd() const { return out_.get(); }

private:
    Fd out_, in_;
};

enum class Waited { Ready, TimedOut, Stopped };
/// `events` on `fd`, or what a dead one reports.
inline Waited waitFor(int fd, short events, const Flag& stop, int timeoutMs = -1) {
    for (;;) {
        pollfd p[2] = {{stop.fd(), POLLIN, 0}, {fd, events, 0}};
        const int n = ::poll(p, 2, timeoutMs);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || p[0].revents) return Waited::Stopped;
        return n == 0 ? Waited::TimedOut : Waited::Ready;
    }
}

inline std::string systemError(const std::string& what, int error) { return what + ": " + std::strerror(error); }

inline Failure openFailure(int error) {
    if (error == EBUSY) return networkError("the device is in use");
    if (error == EACCES || error == EPERM)
        return networkError("the system does not let this user open the device");
    return networkError(systemError("the device could not be opened", error));
}

/// All of `bytes`, or why not. A descriptor that does not block.
inline Failure writeAll(int fd, const Bytes& bytes, const Flag& cancel) {
    for (size_t at = 0; at < bytes.size();) {
        if (waitFor(fd, POLLOUT, cancel) == Waited::Stopped) return {"AbortError", "the operation was aborted"};
        const ssize_t n = ::write(fd, bytes.data() + at, bytes.size() - at);
        if (n > 0) at += static_cast<size_t>(n);
        else if (n < 0 && errno != EAGAIN && errno != EINTR)
            return networkError(systemError("the device could not be written", errno));
    }
    return {};
}

/// Set a port that speaks no standard speed to `baud`. False when it cannot.
bool setOddSpeed(int fd, uint32_t baud);

}  // namespace bro::platform::devices
