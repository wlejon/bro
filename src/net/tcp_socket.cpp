#include "net/tcp_socket.h"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace bro::net {

namespace {

#ifdef _WIN32
using Handle = SOCKET;
void closeHandle(Handle s) { closesocket(s); }
bool wouldBlock() {
    const int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
}
constexpr int kSendFlags = 0;
#else
using Handle = int;
void closeHandle(Handle s) { ::close(s); }
bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR; }
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;  // macOS has SO_NOSIGPIPE
#endif
#endif

constexpr uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
constexpr size_t kMostAtOnce = 1 << 20;

bool setNumber(Handle s, int level, int name, int value) {
    return setsockopt(s, level, name, reinterpret_cast<const char*>(&value), sizeof value) == 0;
}

}  // namespace

std::unique_ptr<TcpSocket> TcpSocket::connect(const NetAddress& to, NetWaiter& waiter) {
#ifdef _WIN32
    static const bool started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    if (!started) return nullptr;
#endif
    const bool v4 = std::memcmp(to.ip.data(), kMapped, sizeof kMapped) == 0;
    const Handle s = socket(v4 ? AF_INET : AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (s == static_cast<Handle>(-1)) return nullptr;
#ifdef _WIN32
    bool ok = WSAEventSelect(s, waiter.event_, FD_READ | FD_WRITE | FD_CONNECT | FD_CLOSE) == 0;  // makes it non-blocking
#else
    fcntl(s, F_SETFD, FD_CLOEXEC);
    bool ok = fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK) == 0;
#ifdef SO_NOSIGPIPE
    setNumber(s, SOL_SOCKET, SO_NOSIGPIPE, 1);
#endif
#endif
    setNumber(s, IPPROTO_TCP, TCP_NODELAY, 1);

    sockaddr_storage at{};
    socklen_t size;
    if (v4) {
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
    ok = ok && (::connect(s, reinterpret_cast<const sockaddr*>(&at), size) == 0 || wouldBlock());
    if (!ok) {
        closeHandle(s);
        return nullptr;
    }
    return std::unique_ptr<TcpSocket>(new TcpSocket(static_cast<intptr_t>(s), waiter));
}

TcpSocket::TcpSocket(intptr_t handle, NetWaiter& waiter) : handle_(handle), waiter_(waiter) {
    waiter_.streams_.push_back(this);
}

TcpSocket::~TcpSocket() {
    std::erase(waiter_.streams_, this);
    closeHandle(static_cast<Handle>(handle_));
}

TcpSocket::State TcpSocket::state() {
    if (state_ != State::Connecting) return state_;
    const auto s = static_cast<Handle>(handle_);
#ifdef _WIN32
    WSAPOLLFD p{s, POLLOUT, 0};
    if (WSAPoll(&p, 1, 0) <= 0) return state_;
#else
    pollfd p{s, POLLOUT, 0};
    if (::poll(&p, 1, 0) <= 0) return state_;
#endif
    int error = 0;
    socklen_t size = sizeof error;
    const bool asked = getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) == 0;
    if (!asked || error != 0 || (p.revents & (POLLERR | POLLNVAL))) state_ = State::Closed;
    else if (p.revents & POLLOUT) state_ = State::Open;
    else if (p.revents & POLLHUP) state_ = State::Closed;
    return state_;
}

size_t TcpSocket::send(std::span<const uint8_t> bytes) {
    if (state() != State::Open) return 0;
    size_t done = 0;
    full_ = false;
    while (done < bytes.size()) {
        const size_t part = std::min(bytes.size() - done, kMostAtOnce);
        const auto n = ::send(static_cast<Handle>(handle_), reinterpret_cast<const char*>(bytes.data() + done),
#ifdef _WIN32
                              static_cast<int>(part),
#else
                              part,
#endif
                              kSendFlags);
        if (n < 0) {
            if (wouldBlock()) full_ = true;
            else state_ = State::Closed;
            break;
        }
        done += static_cast<size_t>(n);
    }
    return done;
}

std::optional<size_t> TcpSocket::receive(std::span<uint8_t> into) {
    if (state() != State::Open || into.empty()) return std::nullopt;
    const auto n = recv(static_cast<Handle>(handle_), reinterpret_cast<char*>(into.data()),
#ifdef _WIN32
                        static_cast<int>(std::min(into.size(), kMostAtOnce)),
#else
                        into.size(),
#endif
                        0);
    if (n > 0) return static_cast<size_t>(n);
    if (n == 0 || !wouldBlock()) state_ = State::Closed;
    return std::nullopt;
}

}  // namespace bro::net
