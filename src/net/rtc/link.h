#pragma once
// What runs over one transport, on the network's thread: the data channels of
// a connection and the packets of its sound and pictures.
//
// The two halves of WebRTC below this (transport/, session/) count time in
// Micros and in milliseconds, and have a type each for candidates and
// fingerprints. They are converted here and nowhere else.

#include "net/rtc/rtp_payload.h"
#include "net/rtc/send_rate.h"
#include "net/rtc/session/data_transport.h"
#include "net/rtc/session/jsep.h"
#include "net/rtc/transport/rtp_session.h"
#include "net/rtc/transport/transport_host.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace bro::net::rtc {

class Names;

inline double toMs(Micros t) { return static_cast<double>(t) / 1000.0; }
Micros fromMs(double ms);  // the largest number for infinity
IceCandidate toSession(const Candidate& c);
Candidate toTransport(const IceCandidate& c);
Fingerprint toSession(const CertFingerprint& f);
CertFingerprint toTransport(const Fingerprint& f);

/// One entry of getStats().
struct StatRow {
    using Value = std::variant<double, bool, std::string>;
    std::string type, id;
    std::vector<std::pair<std::string, Value>> values;
    void add(std::string name, double v) { values.emplace_back(std::move(name), v); }
    void addText(std::string name, std::string v) { values.emplace_back(std::move(name), std::move(v)); }
    void addFlag(std::string name, bool v) { values.emplace_back(std::move(name), v); }
};

/// The bytes a channel was given and has not sent, counted from both sides.
struct ChannelCount {
    std::atomic<int64_t> amount{0};
    std::atomic<int64_t> threshold{0};
};

struct RtcEvent {
    enum class Kind : uint8_t {
        Servers,       // `servers` are the addresses of the STUN and TURN servers
        Candidate,     // of transport `id`
        Gathering,     // `state` is an IceGathering
        Ice,           // `state` is an IceState
        Transport,     // `state` is a TransportState, `text` an error
        Channel,       // the other end made channel `id`
        Open,          // `state` is the stream
        Message,       // `flag` for text
        Low,
        Closing,
        Closed,        // `text` is an error, or empty
        Stats,         // `id` is the caller's
    };
    Kind kind = Kind::Servers;
    uint32_t id = 0;
    int state = 0;
    bool flag = false;
    std::string text;
    Buffer data;
    Candidate candidate;
    std::string mid;  // the section a candidate is of, and its index
    int section = -1;
    ChannelInit init;
    std::shared_ptr<ChannelCount> count;
    std::vector<IceServer> servers;
    std::vector<StatRow> rows;
};

/// From the network's thread to the page's.
class EventQueue {
public:
    explicit EventQueue(std::function<void()> wake) : wake_(std::move(wake)) {}
    void push(RtcEvent event);
    std::vector<RtcEvent> take();

private:
    std::mutex mutex_;
    std::vector<RtcEvent> events_;
    std::function<void()> wake_;
};

/// What takes the packets of one receiver, on the network's thread.
class MediaSink {
public:
    virtual ~MediaSink() = default;
    virtual void packet(const RtpCodec& codec, const RtpPacket& packet, Micros now) = 0;
    virtual void tick(Micros now) = 0;
    virtual Micros wake() const = 0;
    /// Whether to ask the sender for a whole picture now.
    virtual bool wantsKeyFrame(Micros) { return false; }
    virtual void stats(StatRow&) const {}
};

struct EncodedFrame {
    std::string codec;  // "opus", "VP8", "VP9"
    ByteBuffer bytes;
    int64_t timestampUs = 0;
    bool key = false;
};

/// What the network says to one sender's encoder.
struct SendAdvice {
    std::atomic<bool> ready{false};     // connected, and the other end wants it
    std::atomic<bool> keyFrame{false};  // taken with exchange()
    std::atomic<int> kbps{static_cast<int>(SendRate::kFirst)};
    std::atomic<int> mostKbps{2500};
};

/// One transceiver as the link should have it now.
struct LinkMedia {
    uint32_t transceiver = 0;
    std::string mid;
    MediaKind kind = MediaKind::Audio;
    Direction direction = Direction::Inactive;
    std::vector<RtpCodec> sendCodecs, receiveCodecs;
    uint8_t midExtension = 0;  // 0 for none
    uint32_t ssrc = 0;
    std::vector<uint32_t> remoteSsrcs;
    std::string cname;
    std::shared_ptr<MediaSink> sink;
    std::shared_ptr<SendAdvice> advice;
};

struct LinkChannel {
    uint32_t id = 0;  // the connection's, not the stream
    ChannelInit init;
    std::shared_ptr<ChannelCount> count;
};

class Link final : public TransportHost::Session {
public:
    /// `ids` numbers the channels the other end makes.
    Link(uint32_t id, std::shared_ptr<EventQueue> events, std::shared_ptr<std::atomic<uint32_t>> ids, Names& names,
         bool hideHosts);

    PeerTransport::Callbacks callbacks(std::function<void(const std::string& name)> resolve);
    void attach(PeerTransport& transport) { transport_ = &transport; }
    void setDtlsRole(DtlsRole ours) { client_ = ours == DtlsRole::Client; }

    void setMedia(std::vector<LinkMedia> media, Micros now);
    void setData(const SctpPlan& plan, size_t mostReceived, Micros now);
    void createChannel(LinkChannel channel, Micros now);
    void sendMessage(uint32_t channel, bool text, Buffer data, Micros now);
    void closeChannel(uint32_t channel, Micros now);
    void sendFrame(uint32_t transceiver, EncodedFrame frame, Micros now);
    void stats(std::vector<StatRow>& rows, Micros now) const;
    void close(Micros now);

    void tick(Micros now) override;
    Micros wake() const override;

private:
    struct Channel {
        ChannelHandle handle = 0;
        std::shared_ptr<ChannelCount> count;
        size_t known = 0;  // bytes that went to `data_` and were not sent when last looked
        std::string label;
        uint64_t sent = 0, received = 0, sentBytes = 0, receivedBytes = 0;
    };
    struct Waiting {  // for room in the queue
        uint32_t channel;
        bool text;
        bool close;
        Buffer data;
    };
    struct Stream {
        LinkMedia media;
        uint32_t ssrc = 0;  // 0 before anything is sent
        uint32_t base = 0;  // of the timestamps
        uint16_t picture = 0;
        bool needKey = true;
        uint64_t frames = 0, keyFrames = 0;
        std::optional<uint32_t> from;  // the source it receives
        std::string received;          // the codec
    };
    struct Paced {
        uint32_t transceiver, ssrc, timestamp;
        uint8_t payloadType;
        bool marker;
        ByteBuffer payload;
    };

    void stateChanged(TransportState state);
    void tell(Candidate candidate);
    void makeRtp(const std::string& cname);
    void received(const RtpPacket& packet, Micros now);
    Stream* streamOf(const RtpPacket& packet);
    void heardReport(ByteView packet, Micros now);
    void shareRate();
    void pace(Micros now);
    std::vector<RtpExtension> extensionsOf(const Stream& stream) const;

    void startData(Micros now);
    void deliver(uint32_t channel, bool text, Buffer data, bool mayWait, Micros now);
    void sendWaiting(Micros now);
    void settleCounts();
    uint32_t idOf(ChannelHandle handle) const;
    void channelGone(uint32_t id, const std::string& error);

    uint32_t id_;
    std::shared_ptr<EventQueue> events_;
    std::shared_ptr<std::atomic<uint32_t>> ids_;
    Names& names_;
    bool hideHosts_;
    PeerTransport* transport_ = nullptr;
    TransportState state_ = TransportState::New;
    bool wasConnected_ = false;
    bool client_ = false;  // of DTLS

    std::unique_ptr<DataTransport> data_;
    std::optional<SctpPlan> plan_;
    bool dataStarted_ = false;
    std::vector<LinkChannel> early_;  // made before `data_`
    std::map<uint32_t, Channel> channels_;
    std::deque<Waiting> waiting_;

    std::unique_ptr<RtpSession> rtp_;
    std::map<uint32_t, Stream> streams_;       // by transceiver
    std::map<uint32_t, uint32_t> bySource_;    // SSRC to transceiver
    std::deque<Paced> paced_;
    size_t pacedBytes_ = 0;
    Micros paceAt_ = 0;
    SendRate rate_;
    Micros reportedAt_ = 0;
    uint64_t bytesThen_ = 0;
};

}  // namespace bro::net::rtc
