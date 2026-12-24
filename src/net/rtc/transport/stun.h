#pragma once
// STUN messages (RFC 8489), with the attributes of ICE (RFC 8445) and TURN
// (RFC 8656).

#include "net/rtc/transport/wire.h"
#include "net/udp_socket.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bro::net::rtc {

enum class StunClass : uint8_t { Request = 0, Indication = 1, Success = 2, Error = 3 };

enum class StunMethod : uint16_t {
    Binding = 0x001,
    Allocate = 0x003,
    Refresh = 0x004,
    Send = 0x006,
    Data = 0x007,
    CreatePermission = 0x008,
    ChannelBind = 0x009,
};

namespace stun {
inline constexpr uint16_t kMappedAddress = 0x0001;
inline constexpr uint16_t kUsername = 0x0006;
inline constexpr uint16_t kMessageIntegrity = 0x0008;
inline constexpr uint16_t kErrorCode = 0x0009;
inline constexpr uint16_t kUnknownAttributes = 0x000A;
inline constexpr uint16_t kChannelNumber = 0x000C;
inline constexpr uint16_t kLifetime = 0x000D;
inline constexpr uint16_t kXorPeerAddress = 0x0012;
inline constexpr uint16_t kData = 0x0013;
inline constexpr uint16_t kRealm = 0x0014;
inline constexpr uint16_t kNonce = 0x0015;
inline constexpr uint16_t kXorRelayedAddress = 0x0016;
inline constexpr uint16_t kRequestedTransport = 0x0019;
inline constexpr uint16_t kXorMappedAddress = 0x0020;
inline constexpr uint16_t kPriority = 0x0024;
inline constexpr uint16_t kUseCandidate = 0x0025;
inline constexpr uint16_t kSoftware = 0x8022;
inline constexpr uint16_t kFingerprint = 0x8028;
inline constexpr uint16_t kIceControlled = 0x8029;
inline constexpr uint16_t kIceControlling = 0x802A;
}  // namespace stun

using StunId = std::array<uint8_t, 12>;
StunId randomStunId();

/// A message that arrived. It holds its own copy of the bytes.
class StunMessage {
public:
    /// Whether it can be STUN at all, by its first bytes.
    static bool looksLike(ByteView datagram);
    /// Nullopt when it is not well formed, or its fingerprint is wrong.
    static std::optional<StunMessage> parse(ByteView datagram);

    StunClass kind() const { return kind_; }
    StunMethod method() const { return method_; }
    const StunId& id() const { return id_; }
    bool hasFingerprint() const { return fingerprint_; }

    bool has(uint16_t type) const { return find(type).has_value(); }
    std::optional<ByteView> find(uint16_t type) const;
    std::optional<uint32_t> number32(uint16_t type) const;
    std::optional<uint64_t> number64(uint16_t type) const;
    std::string text(uint16_t type) const;  // empty when there is none
    std::optional<NetAddress> address(uint16_t type) const;     // as it is
    std::optional<NetAddress> xorAddress(uint16_t type) const;  // as the XOR- attributes have it
    /// XOR-MAPPED-ADDRESS, or MAPPED-ADDRESS of an old server.
    std::optional<NetAddress> mapped() const;
    int errorCode() const;  // 0 when there is none

    /// Whether MESSAGE-INTEGRITY is there and was made with `key`.
    bool verify(ByteView key) const;
    /// Those that must be understood, and are not.
    std::vector<uint16_t> unknownRequired() const;

private:
    struct Attribute {
        uint16_t type;
        uint16_t size;
        size_t offset;  // of the value
    };
    std::optional<NetAddress> readAddress(uint16_t type, bool xored) const;

    ByteBuffer bytes_;
    StunClass kind_ = StunClass::Request;
    StunMethod method_ = StunMethod::Binding;
    StunId id_{};
    std::vector<Attribute> attributes_;
    size_t integrityAt_ = 0;  // of the attribute's header; 0 when there is none
    bool fingerprint_ = false;
};

/// Writes a message. The calls chain; finish() is the last.
class StunWriter {
public:
    StunWriter(StunClass kind, StunMethod method, const StunId& id);

    StunWriter& add(uint16_t type, ByteView value);
    StunWriter& add(uint16_t type, std::string_view text) { return add(type, wire::view(text)); }
    StunWriter& add(uint16_t type) { return add(type, ByteView{}); }
    StunWriter& add32(uint16_t type, uint32_t value);
    StunWriter& add64(uint16_t type, uint64_t value);
    StunWriter& addXorAddress(uint16_t type, const NetAddress& address);
    StunWriter& addError(int code, std::string_view reason);

    /// Adds MESSAGE-INTEGRITY when there is a key, and the fingerprint.
    ByteBuffer finish(ByteView key = {}, bool fingerprint = true);

private:
    void setLength(size_t withExtra);
    ByteBuffer bytes_;
    StunId id_;
};

/// The key of long-term credentials (RFC 8489, 9.2.2).
std::array<uint8_t, 16> longTermKey(std::string_view user, std::string_view realm, std::string_view password);

bool isIpv4(const NetAddress& a);
bool sameHost(const NetAddress& a, const NetAddress& b);

}  // namespace bro::net::rtc
