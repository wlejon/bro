#pragma once
// The sound and pictures of one transport, on the network's thread: frames in
// from the encoders and packets out at the pace the path carries, packets in
// and out to the sinks, whatever they were wrapped in.
//
// It has no socket, no thread and no clock: the owner passes all three in, so
// that a test can run a call over a network it makes up.
//
// A packet that is lost comes back in one of three ways: asked for again (NACK,
// as RTX where the other end takes that), made from repair packets (FlexFEC),
// or, of sound, out of the packet after it (RED, and Opus' own). Which of them
// are used follows the loss and the round trip.

#include "net/rtc/media/allocation.h"
#include "net/rtc/media/av_sync.h"
#include "net/rtc/media/bandwidth.h"
#include "net/rtc/media/fec.h"
#include "net/rtc/media/media_types.h"
#include "net/rtc/media/pacer.h"
#include "net/rtc/media/rtx.h"
#include "net/rtc/media/tones.h"
#include "net/rtc/media/twcc.h"
#include "net/rtc/media/video_descriptor.h"
#include "net/rtc/transport/rtp_session.h"

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace bro::net::rtc {

struct CallMediaConfig {
    std::string cname;
    int64_t unixMicrosAtZero = 0;  // the time of day when Micros was 0
    BandwidthLimits limits;
};

class CallMedia {
public:
    struct Callbacks {
        std::function<bool(ByteView)> sendRtp;   // PeerTransport::sendRtp
        std::function<bool(ByteView)> sendRtcp;  // PeerTransport::sendRtcp
        /// PeerTransport::resendRtp, for a peer that takes no RTX.
        std::function<bool(uint32_t ssrc, uint16_t sequence)> resend;
        std::function<Micros()> now;
    };

    CallMedia(CallMediaConfig config, Callbacks callbacks);

    void setMedia(std::vector<LinkMedia> media, Micros now);
    /// Whether the transport is up.
    void setConnected(bool connected, Micros now);
    void routeChanged(Micros now) { bandwidth_.routeChanged(now); }
    void sendFrame(uint32_t transceiver, EncodedFrame frame, Micros now);
    /// A telephone's key, instead of the sound for as long as it lasts; see ToneSender.
    void playTone(uint32_t transceiver, uint8_t key, Micros lasts, Micros now);

    void receiveRtp(ByteView packet, Micros now);
    void receiveRtcp(ByteView packet, Micros now);
    void tick(Micros now);
    Micros wake() const;
    void close(Micros now);

    /// Rows of getStats(), whose ids begin with `transport`.
    void stats(std::vector<StatRow>& rows, const std::string& transport) const;
    const Bandwidth& bandwidth() const { return bandwidth_; }

private:
    struct Encoding {
        uint32_t ssrc = 0, rtxSsrc = 0, fecSsrc = 0;
        std::string rid;  // empty but for simulcast
        PictureNumbers numbers;
        bool needKey = true;
        std::optional<uint16_t> keyFrom;   // the packet the last key picture that went out begins with
        std::optional<uint32_t> keyTimestamp;
        double keyKbps = 0;                // what there was for it when it was made
        double kbps = 0;
        std::optional<int64_t> pictureAt;  // the time of the last one
        // With a FrameTap those two are of what goes into it, and these of
        // what comes back.
        bool backNeedsKey = true;
        Micros keyAt = 0;      // when the last key frame went out
        uint16_t keyWent = 0;  // the number of the last key frame that went in
        std::optional<int64_t> backAt;
        std::array<uint16_t, 5> widths{}, heights{};  // of the last key frame's layers
        FecMaker fec;
        uint64_t frames = 0, keyFrames = 0, keyAsked = 0, nacked = 0;
        uint64_t repeats = 0, repeatBytes = 0, repairs = 0;
    };
    struct Sound {
        uint32_t timestamp;
        ByteBuffer payload;
    };
    struct Out {
        std::vector<Encoding> encodings;  // none before anything is sent
        uint32_t base = 0;                // of the timestamps
        std::deque<Sound> before;         // the last that were sent, for RED
        ToneSender tones;
        uint32_t toneTimestamp = 0;       // of the tone that sounds
        uint32_t soundTimestamp = 0;      // of the last sound, and when it was there
        Micros soundAt = 0;
        std::shared_ptr<FrameTap> tap;    // what the last frame went through
    };
    struct In {
        std::optional<uint32_t> from;     // the source it receives
        std::optional<uint32_t> repeats;  // and that of its repeats
        std::string codec;
        std::unique_ptr<FecUser> fec;
        wire::Unwrapper<uint16_t> soundNumbers;
        std::set<int64_t> sounds;         // those that came, of late
        uint64_t keyAsked = 0, repeated = 0, repeatedBytes = 0, repaired = 0;
    };
    struct Stream {
        LinkMedia media;
        Out out;
        In in;
    };

    // call_media.cpp
    void makeEncodings(Stream& s);
    void dropEncodings(Stream& s, Micros now);
    Stream* streamBySsrc(uint32_t ssrc, Encoding** encoding);
    Micros roundTrip() const;
    /// Whether a picture may go, after those before it; it has its numbers then.
    bool admit(Stream& s, Encoding& e, EncodedFrame& frame);
    void toTap(Stream& s, const RtpCodec& codec, Encoding& e, EncodedFrame frame, uint32_t timestamp, Micros now);
    void queuePictures(Stream& s, const RtpCodec& codec, Encoding& e, const EncodedFrame& frame, uint32_t timestamp, Micros now);
    void queueSound(Stream& s, const RtpCodec& codec, EncodedFrame& frame, uint32_t timestamp, Micros now);
    void queueTones(Stream& s, Micros now);
    void queueRepeat(uint32_t ssrc, uint16_t sequence, Micros now);
    void queueRepairs(Stream& s, Encoding& e, uint8_t index, uint32_t timestamp, Micros now);
    void pace(Micros now);
    void dropStale();
    void send(const PacedPacket& p, int probe, Micros now);
    /// `of`: when what it carries was there to be sent.
    bool sendOn(const Stream& s, const Encoding& e, uint32_t ssrc, uint8_t payloadType, uint32_t timestamp, bool marker,
                ByteView payload, bool repeat, int probe, Micros of, Micros now);
    bool pad(size_t bytes, int probe, Micros now);
    void useRate(Micros now);
    void sendFeedback(Micros now);

    // call_receive.cpp
    void take(ByteView packet, Micros now);
    void received(const RtpPacket& packet, Micros now);
    Stream* streamOf(const RtpPacket& packet);
    void giveRepaired(Stream& s, Micros now);
    void soundCame(Stream& s, const RtpCodec& codec, const RtpPacket& packet, Micros now);
    void giveSound(Stream& s, const RtpCodec& codec, const RtpPacket& packet, Micros now);
    void playTogether(Micros now);
    void reportCame(ByteView packet, Micros now);

    // call_stats.cpp
    void sentStats(std::vector<StatRow>& rows, const std::string& transport, const Stream& s) const;
    void receivedStats(std::vector<StatRow>& rows, const std::string& transport, const Stream& s) const;

    CallMediaConfig config_;
    Callbacks callbacks_;
    std::unique_ptr<RtpSession> rtp_;
    std::map<uint32_t, Stream> streams_;     // by transceiver
    std::map<uint32_t, uint32_t> bySource_;  // SSRC to transceiver
    bool connected_ = false;

    Pacer pacer_;
    Bandwidth bandwidth_;
    TwccSender numbers_;
    TwccReceiver arrivals_;
    SentPackets sent_;
    AvSync sync_;
    uint8_t numberExtension_ = 0;  // of the transport-wide numbers, 0 for none
    uint32_t ownSsrc_;             // for feedback, which is about no one stream
    uint32_t heardFrom_ = 0;       // a source of the peer's
    ByteView current_;             // the packet being received
    ByteBuffer went_;              // the last that was sent
    Micros sharedAt_ = 0, syncAt_ = 0;
    RateWindow sentRate_{1'000'000};
    RateWindow besideRate_{1'000'000};  // of it, all but the pictures' own bytes
    uint64_t wireSent_ = 0;
    Micros reportedAt_ = 0;
    uint64_t reportedBytes_ = 0;
};

}  // namespace bro::net::rtc
