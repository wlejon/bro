#pragma once
// The way to a TURN server where UDP does not get through: a TCP connection,
// or TLS over one. The ICE agent knows nothing of it. To it the server has an
// address like any other, a stand-in that no network leads to, and what it
// sends there goes into the stream.

#include "net/link.h"
#include "net/rtc/transport/turn_client.h"
#include "net/rtc/transport/turn_stream.h"
#include "net/tcp_socket.h"

#include <cstdint>
#include <memory>
#include <string>

namespace bro::net::rtc {

class ServerStream {
public:
    static constexpr Micros kPatience = 10'000'000;  // for the connection

    /// `host` is the name the certificate must be for.
    ServerStream(const NetAddress& server, ServerWay way, const std::string& host, size_t index, NetWaiter& waiter, Micros now);

    const NetAddress& standIn() const { return standIn_; }
    void send(ByteView message);
    /// What came, passed to `message`. False once it is over, and once only.
    template <typename F>
    bool poll(Micros now, F&& message) {
        if (over_) return true;
        const bool alive = move(now);
        for (const ByteBuffer& m : stream_->messages()) message(ByteView(m));
        over_ = !alive;
        return alive;
    }
    Micros wake() const;
    bool over() const { return over_; }
    const std::string& error() const { return stream_->error(); }

private:
    bool move(Micros now);

    NetAddress standIn_;
    std::unique_ptr<TcpSocket> socket_;  // null when it could not be had
    std::unique_ptr<TurnStream> stream_;
    Micros by_;
    bool over_ = false;
};

/// The stand-in for server `index`: in 100::/64, which is thrown away
/// wherever it is routed (RFC 6666).
NetAddress standInFor(size_t index);

}  // namespace bro::net::rtc
