#pragma once
// An address a peer may be reached at, and its line in SDP (RFC 8839).

#include "net/udp_socket.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace bro::net::rtc {

struct Candidate {
    enum class Type : uint8_t { Host, ServerReflexive, PeerReflexive, Relayed };

    std::string foundation;
    int component = 1;
    bool udp = true;
    uint32_t priority = 0;
    std::string host;  // an address, or an mDNS name ending in ".local"
    uint16_t port = 0;
    Type type = Type::Host;
    std::string relatedHost;
    uint16_t relatedPort = 0;
    std::string ufrag;  // of the generation it belongs to; may be empty

    /// "candidate:...", without "a=".
    std::string toString() const;
    /// Takes the line with or without "a=" and "candidate:". Nullopt when it
    /// is malformed, or names a host that is neither an address nor mDNS.
    static std::optional<Candidate> parse(std::string_view line);

    /// Nullopt when `host` is a name, or the port is 0.
    std::optional<NetAddress> address() const;
    bool isName() const { return host.find(':') == std::string::npos && host.ends_with(".local"); }
};

const char* iceTypeName(Candidate::Type type);  // "host", "srflx", "prflx", "relay"

/// Joins and splits an address the way candidates write it.
std::optional<NetAddress> makeAddress(std::string_view host, uint16_t port);
std::string hostOf(const NetAddress& address);

/// RFC 8445, 5.1.2.1, for component 1.
uint32_t icePriority(Candidate::Type type, uint16_t localPreference);

}  // namespace bro::net::rtc
