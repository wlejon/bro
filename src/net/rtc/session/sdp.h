#pragma once
// Session descriptions (RFC 8866) as structs: the lines browsers write and
// read, and nothing else. An unknown line is skipped; a known one that is
// malformed fails the whole description and says which line it was.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::net::rtc {

enum class MediaKind { Audio, Video, Application };
const char* mediaKindName(MediaKind kind);

enum class Direction : uint8_t { Inactive = 0, SendOnly = 1, RecvOnly = 2, SendRecv = 3 };
inline bool sends(Direction d) { return (static_cast<uint8_t>(d) & 1) != 0; }
inline bool receives(Direction d) { return (static_cast<uint8_t>(d) & 2) != 0; }
inline Direction makeDirection(bool send, bool receive) {
    return static_cast<Direction>((send ? 1 : 0) | (receive ? 2 : 0));
}
/// The same thing seen from the other end.
inline Direction reversed(Direction d) { return makeDirection(receives(d), sends(d)); }
inline Direction intersect(Direction a, Direction b) {
    return makeDirection(sends(a) && sends(b), receives(a) && receives(b));
}
const char* directionName(Direction direction);

struct IceParameters {
    std::string ufrag;
    std::string pwd;
    bool lite = false;
    bool trickle = false;
    bool operator==(const IceParameters& o) const { return ufrag == o.ufrag && pwd == o.pwd; }
};

/// A certificate's digest: "sha-256" and the bytes.
struct Fingerprint {
    std::string algorithm;
    std::vector<uint8_t> digest;
    bool operator==(const Fingerprint&) const = default;
};

/// a=setup: which end starts DTLS.
enum class DtlsSetup { None, ActPass, Active, Passive };

struct IceCandidate {
    std::string foundation;
    uint32_t component = 1;
    std::string protocol = "udp";  // lower case
    uint32_t priority = 0;
    std::string address;  // IPv4, IPv6 or an mDNS name
    uint16_t port = 0;
    std::string type = "host";  // host, srflx, prflx, relay
    std::string relatedAddress;
    uint16_t relatedPort = 0;
    std::string tcpType;  // active, passive, so
    std::string ufrag;
};
/// "candidate:..." with or without "a=" before it.
std::optional<IceCandidate> parseCandidate(std::string_view line);
std::string writeCandidate(const IceCandidate& candidate);  // without "a="

struct RtpCodec {
    uint8_t payloadType = 0;
    std::string name;  // "opus", "VP8", "rtx"
    uint32_t clockRate = 0;
    uint32_t channels = 1;
    std::string fmtp;
    std::vector<std::string> feedback;  // "nack", "nack pli", "ccm fir", ...
    bool receiveOnly = false;           // ours alone: nothing here can encode it

    /// A parameter of fmtp ("profile-level-id"), or nothing.
    std::optional<std::string> parameter(std::string_view key) const;
    /// For rtx, the payload type it repeats.
    std::optional<uint8_t> repeats() const;
    bool isNamed(std::string_view other) const;  // whatever the case
};
/// The same codec in the same configuration, whatever its payload type.
bool sameCodec(const RtpCodec& a, const RtpCodec& b);
/// Without those that are only received, and their repeats.
std::vector<RtpCodec> sendableCodecs(std::vector<RtpCodec> codecs);

struct HeaderExtension {
    uint16_t id = 0;
    std::string uri;
    Direction direction = Direction::SendRecv;
};

struct MediaStreamId {
    std::string stream;  // "-" for none
    std::string track;
};

struct SsrcInfo {
    uint32_t ssrc = 0;
    std::string cname;
};
struct SsrcGroup {
    std::string semantics;  // FID, SIM, FEC-FR
    std::vector<uint32_t> ssrcs;
};
struct RidInfo {
    std::string id;
    bool send = true;
    std::string restrictions;
};

struct MediaSection {
    MediaKind kind = MediaKind::Application;
    uint16_t port = 9;
    std::string protocol;
    std::string mid;
    bool bundleOnly = false;
    Direction direction = Direction::SendRecv;

    IceParameters ice;
    bool endOfCandidates = false;
    std::vector<IceCandidate> candidates;
    std::vector<Fingerprint> fingerprints;
    DtlsSetup setup = DtlsSetup::None;

    // audio and video
    bool rtcpMux = false;
    bool rtcpReducedSize = false;
    std::vector<RtpCodec> codecs;
    std::vector<HeaderExtension> extensions;
    std::vector<MediaStreamId> msids;
    std::vector<SsrcInfo> ssrcs;
    std::vector<SsrcGroup> ssrcGroups;
    std::vector<RidInfo> rids;
    std::vector<std::vector<std::string>> simulcastSend;  // alternatives within each
    std::vector<std::vector<std::string>> simulcastReceive;

    // application
    std::optional<uint16_t> sctpPort;
    std::optional<uint64_t> maxMessageSize;

    /// For media we do not know, its name and formats, kept so that an answer can
    /// refuse it with the same line.
    std::string unknownMedia;
    std::string unknownFormats;

    bool rejected() const { return port == 0 && !bundleOnly; }
};

struct SessionDescription {
    uint64_t sessionId = 0;
    uint64_t version = 0;
    std::vector<std::vector<std::string>> bundles;
    bool extmapAllowMixed = false;
    std::vector<MediaSection> media;

    const MediaSection* find(std::string_view mid) const;
    MediaSection* find(std::string_view mid);
    /// The bundle a section is in, or null.
    const std::vector<std::string>* bundleOf(std::string_view mid) const;
};

struct SdpError {
    int line = 0;  // from 1
    std::string message;
};

/// Attributes given for the whole session (ICE, fingerprint, setup) are put
/// into each section that has none of its own.
bool parseSdp(std::string_view text, SessionDescription& out, SdpError& error);
std::string writeSdp(const SessionDescription& description);

}  // namespace bro::net::rtc
