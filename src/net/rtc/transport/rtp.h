#pragma once
// RTP packets (RFC 3550) with header extensions (RFC 8285), and the RTCP
// packets that go with them (RFC 3550, 3611, 4585, 5104).

#include "net/rtc/transport/wire.h"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace bro::net::rtc {

struct RtpExtension {
    uint8_t id = 0;
    ByteView data;
};

/// The views are into the bytes it was parsed from, or those the sender owns.
struct RtpPacket {
    bool marker = false;
    uint8_t payloadType = 0;
    uint16_t sequence = 0;
    uint32_t timestamp = 0;
    uint32_t ssrc = 0;
    std::vector<uint32_t> csrcs;
    std::vector<RtpExtension> extensions;
    ByteView payload;
    ByteView dependencies;  // the extension of that name; whoever knows its id sets it

    static std::optional<RtpPacket> parse(ByteView packet);
    ByteBuffer write() const;
    std::optional<ByteView> extension(uint8_t id) const;
};

/// With its CSRCs and extensions; 0 when it is not well formed.
size_t rtpHeaderSize(ByteView packet);
/// Of the packets that share a port with RTP, whether this is RTCP (RFC 5761).
bool looksLikeRtcp(ByteView packet);

struct ReportBlock {
    uint32_t ssrc = 0;
    uint8_t fractionLost = 0;  // of 256, since the report before
    int32_t lost = 0;          // in all
    uint32_t highest = 0;      // sequence number, with its cycles
    uint32_t jitter = 0;       // in ticks of the timestamp
    uint32_t lastReport = 0;   // the middle of the last sender report's NTP time
    uint32_t sinceReport = 0;  // in 1/65536 s
};

struct SenderReport {
    uint32_t ssrc = 0;
    uint64_t ntp = 0;
    uint32_t timestamp = 0;
    uint32_t packets = 0;
    uint32_t octets = 0;
    std::vector<ReportBlock> blocks;
};
struct ReceiverReport {
    uint32_t ssrc = 0;
    std::vector<ReportBlock> blocks;
};
struct SourceDescription {
    uint32_t ssrc = 0;
    std::string cname;
};
struct Goodbye {
    std::vector<uint32_t> ssrcs;
};
struct Nack {
    uint32_t sender = 0;
    uint32_t media = 0;
    std::vector<uint16_t> sequences;
};
/// PLI, or FIR: the picture must be sent whole.
struct KeyFrameRequest {
    uint32_t sender = 0;
    uint32_t media = 0;
};

/// Of an extended report (RFC 3611): the time at an end that receives, and the
/// answer to it, by which that end learns the round trip.
struct ReceiverTime {
    uint32_t ssrc = 0;
    uint64_t ntp = 0;
};
struct ReceiverTimeAnswer {
    uint32_t ssrc = 0;  // who answers
    uint32_t to = 0;
    uint32_t last = 0;   // the middle of that time
    uint32_t since = 0;  // in 1/65536 s
};

using RtcpItem = std::variant<SenderReport, ReceiverReport, SourceDescription, Goodbye, Nack, KeyFrameRequest, ReceiverTime,
                              ReceiverTimeAnswer>;

/// The items of a compound packet. Kinds not above are passed over; nullopt
/// when the packet is not well formed.
std::optional<std::vector<RtcpItem>> parseRtcp(ByteView packet);
ByteBuffer writeRtcp(const std::vector<RtcpItem>& items);

}  // namespace bro::net::rtc
