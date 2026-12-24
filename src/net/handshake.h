#pragma once
// How a connection begins: the client says hello, the host hands it a cookie,
// the client says hello again with it, and the host accepts.
//
// The host keeps nothing and does no key exchange before the cookie has come
// back, which shows that the client is at the address it writes from; and no
// answer is larger than its question. So a flood of hellos from made-up
// addresses costs the host little and nobody else anything.

#include "net/crypto.h"
#include "net/link.h"
#include "net/udp_socket.h"

#include <optional>
#include <span>

namespace bro::net {

/// The host's side of it.
class Greeter {
public:
    struct Hello {
        uint32_t clientId = 0;
        Bytes32 key{};
        Micros rtt = 0;  // from the cookie to its return
    };

    Greeter() { randomBytes(secret_); }

    /// What a Hello datagram asks for: a connection (the result), or an answer
    /// to send, whose size goes to `reply`.
    std::optional<Hello> read(std::span<const uint8_t> datagram, const NetAddress& from, Micros now, uint8_t* out,
                              size_t& reply) const;
    /// Agrees on the keys and writes the Accept. 0 when the client's key is no good.
    static size_t accept(const Hello& hello, uint32_t serverId, SessionKeys& keys, uint8_t* out);
    static size_t refuse(uint32_t clientId, int reason, uint8_t* out);

private:
    std::array<uint8_t, 32> cookie(const NetAddress& from, uint32_t clientId, const Bytes32& key, Micros at) const;
    Bytes32 secret_{};
};

/// The client's side of it.
class Dialer {
public:
    explicit Dialer(uint32_t clientId) : clientId_(clientId), pair_(KeyPair::make()) {}

    size_t hello(uint8_t* out) const;
    enum class Answer : uint8_t { None, SayAgain, Accepted, Refused };
    Answer read(std::span<const uint8_t> datagram);

    // Once accepted
    uint32_t serverId = 0;
    SessionKeys keys;
    // Once refused
    int reason = 0;

private:
    uint32_t clientId_;
    KeyPair pair_;
    std::array<uint8_t, 32> cookie_{};
};

}  // namespace bro::net
