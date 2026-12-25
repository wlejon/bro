#pragma once
// UDP sockets, and waiting for any of them or for a time or for a call to
// wake(). IPv6 with IPv4 inside it, or IPv4 alone where there is no IPv6.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bro::net {

struct NetAddress {
    std::array<uint8_t, 16> ip{};  // IPv4 as ::ffff:a.b.c.d
    uint16_t port = 0;
    uint32_t scope = 0;  // the interface, of a link-local address

    /// "1.2.3.4:5", "[::1]:5"; no names.
    static std::optional<NetAddress> parse(std::string_view text);
    std::string toString() const;
    bool operator==(const NetAddress&) const = default;
};

class NetWaiter;
class TcpSocket;  // tcp_socket.h

class UdpSocket {
public:
    /// Null when the port is taken. Port 0 is any free one.
    static std::unique_ptr<UdpSocket> open(uint16_t port, NetWaiter& waiter);
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    uint16_t port() const { return port_; }
    /// One that cannot be sent now is dropped, as the network might.
    void send(const NetAddress& to, std::span<const uint8_t> datagram);
    /// The size of the next datagram, or nullopt when none is waiting.
    std::optional<size_t> receive(NetAddress& from, std::span<uint8_t> into);

private:
    friend class NetWaiter;
    UdpSocket(intptr_t handle, bool v4, uint16_t port, NetWaiter& waiter);
    intptr_t handle_;
    bool v4_;
    uint16_t port_;
    NetWaiter& waiter_;
};

class NetWaiter {
public:
    NetWaiter();
    ~NetWaiter();
    NetWaiter(const NetWaiter&) = delete;
    NetWaiter& operator=(const NetWaiter&) = delete;

    /// Until a datagram arrives, wake() is called or `micros` go by (below 0:
    /// however long it takes). It may also return for nothing.
    void wait(int64_t micros);
    void wake();  // from any thread

private:
    friend class UdpSocket;
    friend class TcpSocket;
    std::vector<UdpSocket*> sockets_;
    std::vector<TcpSocket*> streams_;
#ifdef _WIN32
    void* event_ = nullptr;  // of wake(), of every socket and every stream
    void* timer_ = nullptr;
#else
    int pipe_[2] = {-1, -1};
#ifdef __APPLE__
    int queue_ = -1;  // a kqueue
#endif
#endif
};

}  // namespace bro::net
