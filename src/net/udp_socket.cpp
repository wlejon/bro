#include "net/udp_socket.h"

#include "net/tcp_socket.h"

#include <algorithm>
#include <charconv>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#ifdef __APPLE__
#include <sys/event.h>
#endif
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace bro::net {

namespace {

#ifdef _WIN32
using Handle = SOCKET;
void closeHandle(Handle s) { closesocket(s); }
#else
using Handle = int;
void closeHandle(Handle s) { ::close(s); }
#endif

constexpr uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
bool isV4(const NetAddress& a) { return std::memcmp(a.ip.data(), kMapped, 12) == 0; }

template <typename T>
bool set(Handle s, int level, int name, T value) {
    return setsockopt(s, level, name, reinterpret_cast<const char*>(&value), sizeof value) == 0;
}

#ifdef __APPLE__
// macOS binds an IPv6 socket to a port whose IPv4 half another program has,
// and that program goes on getting what comes over IPv4.
bool v4Taken(uint16_t port) {
    const Handle s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return false;
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(port);
    const bool taken = bind(s, reinterpret_cast<sockaddr*>(&at), sizeof at) != 0 && errno == EADDRINUSE;
    closeHandle(s);
    return taken;
}
#endif

}  // namespace

std::optional<NetAddress> NetAddress::parse(std::string_view text) {
    const size_t colon = text.rfind(':');
    if (colon == std::string_view::npos) return std::nullopt;
    NetAddress a;
    const std::string_view digits = text.substr(colon + 1);
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), a.port);
    if (error != std::errc{} || end != digits.data() + digits.size() || a.port == 0) return std::nullopt;
    std::string host(text.substr(0, colon));
    if (host.size() > 2 && host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
        if (const size_t percent = host.find('%'); percent != std::string::npos) {
            const char* from = host.data() + percent + 1;
            if (std::from_chars(from, host.data() + host.size(), a.scope).ec != std::errc{}) return std::nullopt;
            host.resize(percent);
        }
        if (inet_pton(AF_INET6, host.c_str(), a.ip.data()) != 1) return std::nullopt;
        return a;
    }
    std::memcpy(a.ip.data(), kMapped, 12);
    if (inet_pton(AF_INET, host.c_str(), a.ip.data() + 12) != 1) return std::nullopt;
    return a;
}

std::string NetAddress::toString() const {
    char text[INET6_ADDRSTRLEN] = {};
    if (isV4(*this)) {
        inet_ntop(AF_INET, ip.data() + 12, text, sizeof text);
        return std::string(text) + ":" + std::to_string(port);
    }
    inet_ntop(AF_INET6, ip.data(), text, sizeof text);
    return "[" + std::string(text) + (scope ? "%" + std::to_string(scope) : "") + "]:" + std::to_string(port);
}

std::unique_ptr<UdpSocket> UdpSocket::open(uint16_t port, NetWaiter& waiter) {
#ifdef _WIN32
    static const bool started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    if (!started) return nullptr;
#endif
#ifdef __APPLE__
    if (port && v4Taken(port)) return nullptr;
#endif
    for (const bool v4 : {false, true}) {
        const Handle s = socket(v4 ? AF_INET : AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
        if (s == static_cast<Handle>(-1)) continue;
        bool ok = v4 || set(s, IPPROTO_IPV6, IPV6_V6ONLY, int{0});
#ifdef _WIN32
        set(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, BOOL{TRUE});
        // Or a peer that has gone makes the next receive fail.
        BOOL off = FALSE;
        DWORD got = 0;
        WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
        ok = ok && WSAEventSelect(s, waiter.event_, FD_READ) == 0;  // makes it non-blocking
#else
        fcntl(s, F_SETFD, FD_CLOEXEC);
        ok = ok && fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK) == 0;
#endif
        for (int size = 4 << 20; size >= 256 << 10 && !set(s, SOL_SOCKET, SO_RCVBUF, size);) size /= 2;
        for (int size = 1 << 20; size >= 256 << 10 && !set(s, SOL_SOCKET, SO_SNDBUF, size);) size /= 2;

        sockaddr_storage at{};
        socklen_t size = v4 ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
        if (v4) {
            auto& a = reinterpret_cast<sockaddr_in&>(at);
            a.sin_family = AF_INET;
            a.sin_port = htons(port);
        } else {
            auto& a = reinterpret_cast<sockaddr_in6&>(at);
            a.sin6_family = AF_INET6;
            a.sin6_port = htons(port);
        }
        ok = ok && bind(s, reinterpret_cast<sockaddr*>(&at), size) == 0 &&
             getsockname(s, reinterpret_cast<sockaddr*>(&at), &size) == 0;
        if (!ok) {
            closeHandle(s);
            continue;
        }
        const uint16_t bound = ntohs(v4 ? reinterpret_cast<sockaddr_in&>(at).sin_port : reinterpret_cast<sockaddr_in6&>(at).sin6_port);
        return std::unique_ptr<UdpSocket>(new UdpSocket(static_cast<intptr_t>(s), v4, bound, waiter));
    }
    return nullptr;
}

UdpSocket::UdpSocket(intptr_t handle, bool v4, uint16_t port, NetWaiter& waiter)
    : handle_(handle), v4_(v4), port_(port), waiter_(waiter) {
    waiter_.sockets_.push_back(this);
}

UdpSocket::~UdpSocket() {
    std::erase(waiter_.sockets_, this);
    closeHandle(static_cast<Handle>(handle_));
}

void UdpSocket::send(const NetAddress& to, std::span<const uint8_t> datagram) {
    sockaddr_storage at{};
    socklen_t size;
    if (v4_) {
        if (!isV4(to)) return;
        auto& a = reinterpret_cast<sockaddr_in&>(at);
        a.sin_family = AF_INET;
        a.sin_port = htons(to.port);
        std::memcpy(&a.sin_addr, to.ip.data() + 12, 4);
        size = sizeof a;
    } else {
        auto& a = reinterpret_cast<sockaddr_in6&>(at);
        a.sin6_family = AF_INET6;
        a.sin6_port = htons(to.port);
        a.sin6_scope_id = to.scope;
        std::memcpy(&a.sin6_addr, to.ip.data(), 16);
        size = sizeof a;
    }
    (void)sendto(static_cast<Handle>(handle_), reinterpret_cast<const char*>(datagram.data()),
#ifdef _WIN32
                 static_cast<int>(datagram.size()),
#else
                 datagram.size(),
#endif
                 0, reinterpret_cast<const sockaddr*>(&at), size);
}

std::optional<size_t> UdpSocket::receive(NetAddress& from, std::span<uint8_t> into) {
    for (;;) {
        sockaddr_storage at{};
        socklen_t size = sizeof at;
        const auto n = recvfrom(static_cast<Handle>(handle_), reinterpret_cast<char*>(into.data()),
#ifdef _WIN32
                                static_cast<int>(into.size()),
#else
                                into.size(),
#endif
                                0, reinterpret_cast<sockaddr*>(&at), &size);
        if (n < 0) {
#ifdef _WIN32
            const int error = WSAGetLastError();
            if (error == WSAEMSGSIZE || error == WSAECONNRESET || error == WSAENETRESET) continue;
#else
            if (errno == EINTR || errno == ECONNREFUSED) continue;
#endif
            return std::nullopt;
        }
        from = {};
        if (at.ss_family == AF_INET) {
            const auto& a = reinterpret_cast<sockaddr_in&>(at);
            std::memcpy(from.ip.data(), kMapped, 12);
            std::memcpy(from.ip.data() + 12, &a.sin_addr, 4);
            from.port = ntohs(a.sin_port);
        } else {
            const auto& a = reinterpret_cast<sockaddr_in6&>(at);
            std::memcpy(from.ip.data(), &a.sin6_addr, 16);
            from.port = ntohs(a.sin6_port);
            from.scope = a.sin6_scope_id;
        }
        return static_cast<size_t>(n);
    }
}

// --- Waiting ---

#ifdef _WIN32

NetWaiter::NetWaiter() : event_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    // The ordinary one is as coarse as the system's tick, up to 15.6 ms.
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
}

NetWaiter::~NetWaiter() {
    if (timer_) CloseHandle(timer_);
    CloseHandle(event_);
}

void NetWaiter::wait(int64_t micros) {
    if (micros < 0) {
        WaitForSingleObject(event_, INFINITE);
        return;
    }
    LARGE_INTEGER due;
    due.QuadPart = -10 * micros;
    if (micros > 0 && timer_ && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
        const HANDLE handles[] = {event_, timer_};
        WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    } else {
        WaitForSingleObject(event_, static_cast<DWORD>((micros + 999) / 1000));
    }
}

void NetWaiter::wake() { SetEvent(event_); }

#else

NetWaiter::NetWaiter() {
    if (::pipe(pipe_) != 0) return;
    for (const int fd : pipe_) {
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    }
#ifdef __APPLE__
    queue_ = kqueue();
    fcntl(queue_, F_SETFD, FD_CLOEXEC);
#endif
}

NetWaiter::~NetWaiter() {
#ifdef __APPLE__
    if (queue_ >= 0) ::close(queue_);
#endif
    for (const int fd : pipe_)
        if (fd >= 0) ::close(fd);
}

void NetWaiter::wait(int64_t micros) {
    timespec time{static_cast<time_t>(micros / 1'000'000), static_cast<long>(micros % 1'000'000 * 1000)};
    const timespec* const most = micros < 0 ? nullptr : &time;
#ifdef __APPLE__
    // Not poll, whose whole milliseconds end a 0.1 ms wait 1.2 ms late: later
    // than the pacer makes up for. (Adding what is there already changes
    // nothing, and a closed socket leaves by itself.)
    std::vector<struct kevent> watched(1 + sockets_.size());
    EV_SET(&watched[0], pipe_[0], EVFILT_READ, EV_ADD, 0, 0, nullptr);
    for (size_t i = 0; i < sockets_.size(); ++i)
        EV_SET(&watched[1 + i], sockets_[i]->handle_, EVFILT_READ, EV_ADD, 0, 0, nullptr);
    for (const TcpSocket* s : streams_) {
        struct kevent k;
        EV_SET(&k, s->handle(), EVFILT_READ, EV_ADD, 0, 0, nullptr);
        watched.push_back(k);
        if (!s->wantsWrite()) continue;
        EV_SET(&k, s->handle(), EVFILT_WRITE, EV_ADD | EV_ONESHOT, 0, 0, nullptr);
        watched.push_back(k);
    }
    struct kevent first;
    kevent(queue_, watched.data(), static_cast<int>(watched.size()), &first, 1, most);
#else
    std::vector<pollfd> fds;
    fds.push_back({pipe_[0], POLLIN, 0});
    for (const UdpSocket* s : sockets_) fds.push_back({static_cast<int>(s->handle_), POLLIN, 0});
    for (const TcpSocket* s : streams_)
        fds.push_back({static_cast<int>(s->handle()), static_cast<short>(s->wantsWrite() ? POLLIN | POLLOUT : POLLIN), 0});
    ppoll(fds.data(), fds.size(), most, nullptr);
#endif
    char drained[64];
    while (::read(pipe_[0], drained, sizeof drained) > 0) {}
}

void NetWaiter::wake() {
    const char c = 0;
    (void)!::write(pipe_[1], &c, 1);  // a full pipe wakes it too
}

#endif

}  // namespace bro::net
