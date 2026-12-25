#pragma once
// The RTP streams of one PeerTransport: numbers what is sent, checks what is
// received, asks for what is missing, answers the peer's asking, and exchanges
// the reports of RFC 3550.

#include "net/link.h"
#include "net/rtc/transport/rtp.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace bro::net::rtc {

struct RtpSessionConfig {
    std::string cname;           // names this end; the same for all of its streams
    int64_t unixMicrosAtZero = 0;  // the time of day when Micros was 0, for sender reports
    Micros reportEvery = 1'000'000;
};

struct RtpSendStats {
    uint64_t packets = 0, bytes = 0, resent = 0;
    float fractionLost = 0;  // by the peer's last report
    int64_t lost = 0;
    Micros jitter = 0;
    Micros rtt = 0;  // 0 until measured
};
struct RtpReceiveStats {
    uint64_t packets = 0, bytes = 0, repeated = 0;
    int64_t lost = 0;
    Micros jitter = 0;
    uint64_t nacked = 0;
    // By the peer's reports: how many there were, and what the last one says.
    uint64_t reports = 0;
    uint32_t sentPackets = 0, sentBytes = 0;
    int64_t reportedAt = 0;  // by the peer's clock, in Unix time
    // To the peer and back, where it answers the times we send.
    Micros rtt = 0, rttInAll = 0;
    uint64_t rtts = 0;
};

class RtpSession {
public:
    struct Callbacks {
        std::function<bool(ByteView)> sendRtp;   // PeerTransport::sendRtp
        std::function<bool(ByteView)> sendRtcp;  // PeerTransport::sendRtcp
        std::function<bool(uint32_t ssrc, uint16_t sequence)> resend;
        /// Each packet once, in the order they arrive.
        std::function<void(const RtpPacket&, Micros now)> packet;
        std::function<void(uint32_t ssrc)> keyFrame;  // the peer wants one
        std::function<void(uint32_t ssrc)> goodbye;   // a stream of the peer's ends
    };

    RtpSession(RtpSessionConfig config, Callbacks callbacks);

    /// What a payload type of the peer's is. Others are dropped. `nack` has
    /// missing packets asked for.
    void expect(uint8_t payloadType, uint32_t clockRate, bool nack);
    /// A stream to send. The SSRC is made up when it is 0.
    uint32_t addStream(uint32_t clockRate, uint32_t ssrc = 0);
    void removeStream(uint32_t ssrc, Micros now);  // says goodbye

    bool send(uint32_t ssrc, uint8_t payloadType, uint32_t timestamp, bool marker, ByteView payload, Micros now,
              const std::vector<RtpExtension>& extensions = {});
    void requestKeyFrame(uint32_t ssrc);

    void receiveRtp(ByteView packet, Micros now);
    void receiveRtcp(ByteView packet, Micros now);
    /// A repeat of that packet came, before the packet it stands for is
    /// received. An end that only receives learns the round trip by it, and so
    /// how soon to ask again.
    void repeated(uint32_t ssrc, uint16_t sequence, Micros now);
    void tick(Micros now);
    Micros wake() const;

    std::optional<RtpSendStats> sendStats(uint32_t ssrc) const;
    std::optional<RtpReceiveStats> receiveStats(uint32_t ssrc) const;
    /// When a timestamp of the peer's was captured, by the peer's own clock in
    /// Unix time; streams of one peer are played together by it. Nullopt
    /// before its first report.
    std::optional<int64_t> capturedAt(uint32_t ssrc, uint32_t timestamp) const;

private:
    struct Out {
        uint32_t clockRate;
        uint16_t sequence;
        uint32_t timestamp = 0;
        Micros at = 0;
        bool sentSince = false;  // the last report
        RtpSendStats stats;
    };
    struct Missing {
        Micros since;
        Micros askAt;
        int asked = 0;
        Micros askedAt = 0;  // the first time
    };
    struct In {
        uint32_t clockRate;
        bool nack = false;
        wire::Unwrapper<uint16_t> sequences;
        int64_t first = 0, highest = 0;
        uint64_t received = 0;  // from `first` on, without repeats
        int64_t expectedBefore = 0;
        uint64_t receivedBefore = 0;
        std::vector<uint64_t> seen;  // bits, a ring
        double jitter = 0;           // in ticks
        std::optional<int64_t> transit;
        std::map<int64_t, Missing> missing;
        uint64_t reportNtp = 0;
        uint32_t reportTimestamp = 0;
        Micros reportAt = 0;
        bool heardSince = false;  // the last report
        RtpReceiveStats stats;
    };

    uint64_t ntp(Micros now) const;
    void start(In& in, int64_t sequence);
    bool count(In& in, uint32_t ssrc, int64_t sequence, Micros now);
    void take(const ReportBlock& block, Micros now);
    void take(const ReceiverTimeAnswer& answer, Micros now);
    std::optional<Micros> roundTrip(uint32_t last, uint32_t since, Micros now) const;
    void ask(Micros now);
    void report(Micros now);
    std::vector<ReportBlock> blocks(Micros now);
    uint32_t ourSsrc() const;

    RtpSessionConfig config_;
    Callbacks callbacks_;
    struct Payload {
        uint32_t clockRate;
        bool nack;
    };
    std::map<uint8_t, Payload> payloads_;
    std::map<uint32_t, Out> out_;
    std::map<uint32_t, In> in_;
    struct Asked {
        uint32_t last;  // the middle of the time the peer told
        Micros at;
    };
    std::map<uint32_t, Asked> asked_;  // to be answered with the next report
    uint32_t receiverSsrc_;  // for reports, while nothing is sent
    Micros reportAt_ = 0;
    Micros rtt_ = 100'000;
    uint32_t turn_ = 0;  // of the streams reported on, when they are many
};

}  // namespace bro::net::rtc
