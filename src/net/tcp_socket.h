#pragma once
// A TCP connection that never blocks, beside the UDP sockets of a NetWaiter.

#include "net/udp_socket.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace bro::net {

class TcpSocket {
public:
    enum class State : uint8_t { Connecting, Open, Closed };

    /// Begins to connect. Null when that fails at once.
    static std::unique_ptr<TcpSocket> connect(const NetAddress& to, NetWaiter& waiter);
    ~TcpSocket();
    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;

    /// Looks whether it has connected meanwhile.
    State state();
    /// How many of the bytes it took. After fewer than all, the waiter wakes
    /// when there is room again.
    size_t send(std::span<const uint8_t> bytes);
    /// How many came; nullopt when none are there now.
    std::optional<size_t> receive(std::span<uint8_t> into);

    intptr_t handle() const { return handle_; }
    /// What the waiter is to wait for beside bytes to read.
    bool wantsWrite() const { return state_ == State::Connecting || full_; }

private:
    TcpSocket(intptr_t handle, NetWaiter& waiter);
    intptr_t handle_;
    NetWaiter& waiter_;
    State state_ = State::Connecting;
    bool full_ = false;
};

}  // namespace bro::net
