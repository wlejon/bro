#pragma once
// The messages of a TURN server over a stream of bytes, which is TCP or TLS
// over it: where one ends and the next begins (RFC 8656, 3.1 and 12.5), and the
// TLS itself. No socket: the owner carries the bytes.

#include "net/rtc/transport/wire.h"

#include <memory>
#include <string>
#include <vector>

namespace bro::net::rtc {

struct TurnTls {
    std::string host;   // the server's name or address, which its certificate must be for
    std::string roots;  // PEM; those of the system when it is empty
};

class TurnStream {
public:
    TurnStream();                          // plain
    explicit TurnStream(const TurnTls& tls);
    ~TurnStream();
    TurnStream(const TurnStream&) = delete;
    TurnStream& operator=(const TurnStream&) = delete;

    /// A STUN message or ChannelData. One that finds too much waiting is
    /// dropped, as a datagram would be.
    void send(ByteView message);
    /// Bytes from the server.
    void receive(ByteView bytes);

    /// The bytes for the server; the owner takes off those that went.
    ByteBuffer& outgoing() { return out_; }
    /// The whole messages that came since the last call.
    std::vector<ByteBuffer> messages();

    /// Of TLS, that the certificate is the server's.
    bool ready() const { return ready_; }
    bool broken() const { return !error_.empty(); }
    const std::string& error() const { return error_; }

private:
    struct Tls;
    void run();
    void split(ByteView plain);

    std::unique_ptr<Tls> tls_;  // null when plain
    bool ready_ = false;
    ByteBuffer out_;
    std::vector<ByteBuffer> early_;  // until it is ready
    ByteBuffer partial_;
    std::vector<ByteBuffer> messages_;
    std::string error_;
};

}  // namespace bro::net::rtc
