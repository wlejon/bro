#include "net/rtc/transport/server_stream.h"

#include <array>
#include <limits>

namespace bro::net::rtc {

NetAddress standInFor(size_t index) {
    NetAddress a;
    a.ip[0] = 0x01;
    a.ip[14] = static_cast<uint8_t>(index >> 8);
    a.ip[15] = static_cast<uint8_t>(index);
    a.port = static_cast<uint16_t>(1 + index);
    return a;
}

ServerStream::ServerStream(const NetAddress& server, ServerWay way, const std::string& host, size_t index, NetWaiter& waiter,
                           Micros now)
    : standIn_(standInFor(index)),
      socket_(TcpSocket::connect(server, waiter)),
      stream_(way == ServerWay::Tls ? std::make_unique<TurnStream>(TurnTls{host, {}}) : std::make_unique<TurnStream>()),
      by_(now + kPatience) {}

void ServerStream::send(ByteView message) {
    if (over_ || !socket_) return;
    stream_->send(message);
    ByteBuffer& out = stream_->outgoing();
    if (!out.empty()) out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(socket_->send(out)));
}

bool ServerStream::move(Micros now) {
    if (!socket_) return false;
    std::array<uint8_t, 16384> bytes;
    while (const auto n = socket_->receive(bytes)) stream_->receive(ByteView(bytes.data(), *n));
    if (stream_->broken() || socket_->state() == TcpSocket::State::Closed) return false;
    ByteBuffer& out = stream_->outgoing();
    if (!out.empty()) out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(socket_->send(out)));
    const bool there = socket_->state() == TcpSocket::State::Open && stream_->ready();
    if (there) by_ = std::numeric_limits<Micros>::max();
    return there || now < by_;
}

Micros ServerStream::wake() const { return over_ ? std::numeric_limits<Micros>::max() : by_; }

}  // namespace bro::net::rtc
