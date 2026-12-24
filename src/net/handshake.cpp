#include "net/handshake.h"

#include <algorithm>
#include <cstring>

namespace bro::net {

namespace {

constexpr uint32_t kProtocol = 0x316F7262;  // "bro1"
constexpr Micros kCookieFor = 10'000'000;

// Every one starts with its type and the client's id.
//   Hello:  protocol, the client's key, the cookie (zeros at first)
//   Retry:  the cookie
//   Accept: the server's id, its key, the proof that it has the keys
//   Refuse: the reason
constexpr size_t kHelloSaid = 1 + 4 + 4 + 32;
constexpr size_t kHello = kHelloSaid + 32;
constexpr size_t kRetry = 1 + 4 + 32;
constexpr size_t kAcceptSaid = 1 + 4 + 4 + 32;
constexpr size_t kAccept = kAcceptSaid + 16;
constexpr size_t kRefuse = 1 + 4 + 4;

template <typename T>
uint8_t* put(uint8_t* at, const T& v) {
    std::memcpy(at, &v, sizeof v);
    return at + sizeof v;
}
template <typename T>
const uint8_t* get(const uint8_t* at, T& v) {
    std::memcpy(&v, at, sizeof v);
    return at + sizeof v;
}

uint8_t* writeHello(uint8_t* out, uint32_t clientId, const Bytes32& key) {
    return put(put(put(put(out, PacketType::Hello), clientId), kProtocol), key);
}

using Transcript = std::array<uint8_t, kHelloSaid + kAcceptSaid>;

Transcript transcript(uint32_t clientId, const Bytes32& key, const uint8_t* accept) {
    Transcript t;
    std::memcpy(writeHello(t.data(), clientId, key), accept, kAcceptSaid);
    return t;
}

}  // namespace

std::array<uint8_t, 32> Greeter::cookie(const NetAddress& from, uint32_t clientId, const Bytes32& key, Micros at) const {
    std::array<uint8_t, 16 + 2 + 4 + 32 + 8> said;
    put(put(put(put(put(said.data(), from.ip), from.port), clientId), key), at);
    const Bytes32 mac = hmacSha256(secret_, said);
    std::array<uint8_t, 32> c;
    std::memcpy(put(c.data(), at), mac.data(), 24);
    return c;
}

std::optional<Greeter::Hello> Greeter::read(std::span<const uint8_t> datagram, const NetAddress& from, Micros now,
                                            uint8_t* out, size_t& reply) const {
    reply = 0;
    if (datagram.size() != kHello) return std::nullopt;
    Hello h;
    uint32_t protocol = 0;
    std::array<uint8_t, 32> brought;
    get(get(get(get(datagram.data() + 1, h.clientId), protocol), h.key), brought);
    if (protocol != kProtocol) {
        reply = refuse(h.clientId, kReasonProtocol, out);
        return std::nullopt;
    }
    Micros at = 0;
    get(brought.data(), at);
    if (at > now || now - at > kCookieFor || !sameBytes(brought, cookie(from, h.clientId, h.key, at))) {
        put(put(put(out, PacketType::Retry), h.clientId), cookie(from, h.clientId, h.key, now));
        reply = kRetry;
        return std::nullopt;
    }
    h.rtt = now - at;
    return h;
}

size_t Greeter::accept(const Hello& hello, uint32_t serverId, SessionKeys& keys, uint8_t* out) {
    const KeyPair pair = KeyPair::make();
    uint8_t* end = put(put(put(put(out, PacketType::Accept), hello.clientId), serverId), pair.open);
    if (!makeSessionKeys(pair, hello.key, transcript(hello.clientId, hello.key, out), keys)) return 0;
    put(end, keys.confirm);
    return kAccept;
}

size_t Greeter::refuse(uint32_t clientId, int reason, uint8_t* out) {
    put(put(put(out, PacketType::Refuse), clientId), static_cast<int32_t>(reason));
    return kRefuse;
}

size_t Dialer::hello(uint8_t* out) const {
    put(writeHello(out, clientId_, pair_.open), cookie_);
    return kHello;
}

Dialer::Answer Dialer::read(std::span<const uint8_t> datagram) {
    switch (static_cast<PacketType>(datagram[0])) {
        case PacketType::Retry:
            if (datagram.size() != kRetry) return Answer::None;
            get(datagram.data() + 5, cookie_);
            return Answer::SayAgain;
        case PacketType::Accept: {
            if (datagram.size() != kAccept) return Answer::None;
            Bytes32 theirs;
            SessionKeys k;
            get(get(datagram.data() + 5, serverId), theirs);
            if (!makeSessionKeys(pair_, theirs, transcript(clientId_, pair_.open, datagram.data()), k) ||
                !sameBytes(k.confirm, datagram.subspan(kAcceptSaid)))
                return Answer::None;
            keys = k;
            return Answer::Accepted;
        }
        case PacketType::Refuse: {
            if (datagram.size() != kRefuse) return Answer::None;
            int32_t r = 0;
            get(datagram.data() + 5, r);
            reason = r;
            return Answer::Refused;
        }
        default: return Answer::None;
    }
}

}  // namespace bro::net
