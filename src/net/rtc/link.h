#pragma once
// What runs over one transport, on the network's thread: the data channels of
// a connection and the packets of its sound and pictures.
//
// The two halves of WebRTC below this (transport/, session/) count time in
// Micros and in milliseconds, and have a type each for candidates and
// fingerprints. They are converted here and nowhere else.

#include "net/rtc/media/call_media.h"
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

/// The bytes a channel was given and has not sent, counted from both sides.
struct ChannelCount {
    std::atomic<int64_t> amount{0};
    std::atomic<int64_t> threshold{0};
};

/// The pair of candidates that is used.
struct IceRoute {
    NetAddress remote;
    Candidate::Type type = Candidate::Type::PeerReflexive;  // of the remote one
    uint32_t priority = 0;
    bool relayed = false;  // the local one is a relay's
};

struct RtcEvent {
    enum class Kind : uint8_t {
        Servers,       // `servers` are the addresses of the STUN and TURN servers
        Candidate,     // of transport `id`
        Gathering,     // `state` is an IceGathering
        Ice,           // `state` is an IceState, `flag` for the controlling end, `route` what is used
        Transport,     // `state` is a TransportState, `text` an error, `data` the other end's certificate
        Association,   // data channels can open: `flag` for the DTLS client, `state` streams, `streams` of which channel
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
    std::optional<IceRoute> route;
    std::vector<std::pair<uint32_t, uint16_t>> streams;  // by channel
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
    /// Another peer from now on: open channels close, those not yet open are
    /// for it, and setMedia() and setData() have to be called again.
    void renew(DtlsRole ours, std::vector<CertFingerprint> peer, Micros now);

    void setMedia(std::vector<LinkMedia> media, Micros now);
    void setData(const SctpPlan& plan, size_t mostReceived, Micros now);
    void createChannel(LinkChannel channel, Micros now);
    void sendMessage(uint32_t channel, bool text, Buffer data, Micros now);
    void closeChannel(uint32_t channel, Micros now);
    void sendFrame(uint32_t transceiver, EncodedFrame frame, Micros now);
    void playTone(uint32_t transceiver, uint8_t key, Micros lasts, Micros now);
    void report(std::vector<StatRow>& rows) const;  // the rows of getStats()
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

    void stateChanged(TransportState state);
    void tell(Candidate candidate);
    void tellIce();
    void tellAssociation();
    bool usable() const {
        return state_ == TransportState::Connected || (wasConnected_ && state_ == TransportState::Disconnected);
    }
    void lookAtRoute(Micros now);

    // link_stats.cpp
    std::string localStats(std::vector<StatRow>& rows, const std::string& name) const;
    void pairStats(std::vector<StatRow>& rows, const std::string& name, const std::string& local) const;
    void channelStats(std::vector<StatRow>& rows) const;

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
    IceState iceState_ = IceState::New;     // as told last
    std::optional<NetAddress> toldRemote_;  // of the pair the page knows of
    bool toldRelayed_ = false;
    int pairChanges_ = 0;
    PeerTransport::Counts pairFrom_;  // what was counted before that pair

    std::unique_ptr<DataTransport> data_;
    std::optional<SctpPlan> plan_;
    bool dataStarted_ = false;
    std::vector<LinkChannel> early_;  // made before `data_`
    std::map<uint32_t, Channel> channels_;
    std::deque<Waiting> waiting_;

    std::unique_ptr<CallMedia> media_;  // once there is sound or pictures
    std::optional<NetAddress> route_;   // where the peer was reached last
};

}  // namespace bro::net::rtc
