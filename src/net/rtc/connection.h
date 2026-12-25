#pragma once
// One peer connection: the offers and answers of a JsepSession on the page's
// thread, and on the network's thread a transport with a Link for each that
// they come to.
//
// All of a Connection is for one thread. What happens on the network comes
// back through next(); MediaSender and MediaSink are the ways in and out for
// encoders and decoders.

#include "net/rtc/link.h"
#include "net/rtc/names.h"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace bro::net::rtc {

/// The network thread and the names of all connections of the process.
class RtcService {
public:
    /// Made for the first who asks and ended with the last who holds it. It
    /// must not be let go of on its own threads.
    static std::shared_ptr<RtcService> get();
    ~RtcService() { names.stop(); }

    Names names;
    TransportHost host;  // ends first
};

/// A URL of RTCIceServer.
struct ServerUrl {
    std::string host;
    uint16_t port = 3478;
    bool turn = false;
    ServerWay way = ServerWay::Udp;
    bool usable = true;  // false for STUN over TLS and TURN over DTLS, which are not spoken here
    std::string user, password;
    static std::optional<ServerUrl> parse(std::string_view url);
};

/// The peer and link of one transport; for the network's thread.
struct LinkRef {
    TransportHost::Peer* peer = nullptr;
    Link* link = nullptr;
};

/// Where the encoder of one transceiver puts its frames. For any thread.
class MediaSender : public std::enable_shared_from_this<MediaSender> {
public:
    explicit MediaSender(uint32_t transceiver) : transceiver_(transceiver) {}
    const std::shared_ptr<SendAdvice> advice = std::make_shared<SendAdvice>();
    void send(EncodedFrame frame);
    /// From now on the frames go through `tap`, or null. For the page's thread.
    void setTap(std::shared_ptr<FrameTap> tap, bool video);

private:
    friend class Connection;
    void moveTo(std::weak_ptr<RtcService> service, std::shared_ptr<LinkRef> ref);

    const uint32_t transceiver_;
    std::mutex mutex_;
    std::weak_ptr<RtcService> service_;
    std::shared_ptr<LinkRef> ref_;
};

struct ConnectionConfig {
    std::vector<ServerUrl> servers;
    bool relayOnly = false;
    bool hideHosts = false;  // addresses of ours are told as mDNS names
    BundlePolicy bundlePolicy = BundlePolicy::Balanced;
    std::shared_ptr<const Certificate> certificate;
    std::function<void()> wake;  // there is something for next(); from any thread
};

/// What can be sent and received.
const std::vector<RtpCodec>& rtcAudioCodecs();
const std::vector<RtpCodec>& rtcVideoCodecs();
const std::vector<HeaderExtension>& rtcHeaderExtensions();
/// Those, and what only pictures have.
const std::vector<HeaderExtension>& rtcVideoExtensions();

/// What this machine can do besides VP8 and VP9.
struct VideoAbilities {
    bool h264 = false, h264Sends = false;   // decode it; and encode it, too
    bool av1 = false;                       // decode it
};
/// Before the first connection, and on the thread that asks for the codecs.
void setVideoAbilities(const VideoAbilities& can);

class Connection {
public:
    static constexpr size_t kMostMessage = 256 * 1024;
    static constexpr int64_t kMostBuffered = 16 * 1024 * 1024;

    explicit Connection(ConnectionConfig config);
    ~Connection();  // close()
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    /// For what does not touch the network. Descriptions go through the calls
    /// below.
    JsepSession& jsep() { return *jsep_; }
    const JsepSession& jsep() const { return *jsep_; }

    JsepResult setLocal(std::optional<SdpType> type, std::string_view sdp);
    JsepResult setRemote(SdpType type, std::string_view sdp);
    JsepError addCandidate(std::string_view candidate, std::optional<std::string_view> mid,
                           std::optional<uint32_t> section, std::string_view ufrag);
    /// For the transports made from now on.
    void setServers(std::vector<ServerUrl> servers, bool relayOnly);

    uint32_t createChannel(ChannelInit init, std::shared_ptr<ChannelCount> count);
    void send(uint32_t channel, bool text, Buffer data);
    void closeChannel(uint32_t channel);

    std::shared_ptr<MediaSender> sender(uint32_t transceiver);
    /// `key` is ToneSender's.
    void playTone(uint32_t transceiver, uint8_t key, Micros lasts);
    void setSink(uint32_t transceiver, std::shared_ptr<MediaSink> sink);
    /// Has the network's thread look at the sinks at once. For any thread, and
    /// also after the connection is gone.
    std::function<void()> networkWake() const;
    /// The transceiver's part in what was agreed last, or null.
    const MediaPlan* plan(uint32_t transceiver) const;

    /// What happened, one thing at a time; states() is as of it.
    std::optional<RtcEvent> next();
    struct States {
        const char* gathering;   // RTCIceGatheringState
        const char* ice;         // RTCIceConnectionState
        const char* connection;  // RTCPeerConnectionState
    };
    States states() const;
    /// The transport `mid` runs over, 0 for none, and the first section of one, "" once it is gone.
    uint32_t transportId(std::string_view mid) const;
    std::string transportMid(uint32_t id) const;
    /// The state of the transport `mid` runs over, "" when there is none.
    const char* transportState(std::string_view mid) const;
    /// What RTCIceTransport tells of the transport `mid` runs over.
    struct IceView {
        const char* role;       // RTCIceRole
        const char* state;      // RTCIceTransportState
        const char* gathering;  // RTCIceGathererState
        std::string mid;        // the section its candidates are of, and its index
        int section = -1;
        IceParameters local, remote;
        bool hasRemote = false;
        std::vector<IceCandidate> localCandidates, remoteCandidates;
        std::optional<std::pair<IceCandidate, IceCandidate>> selected;  // local, remote
    };
    std::optional<IceView> iceView(std::string_view mid) const;
    /// The other end's certificate as DER; empty before DTLS is done.
    Buffer remoteCertificate(std::string_view mid) const;

    /// Comes back as a Stats event with `id`.
    void requestStats(uint32_t id);
    void close();

private:
    struct Transport {
        std::shared_ptr<LinkRef> ref;
        std::vector<std::string> mids;
        IceParameters local, remote;
        bool controlling = false;
        bool secured = false;    // DTLS has been told of the other end, with these
        std::vector<Fingerprint> prints;
        bool hadMedia = false;
        bool ended = false;      // no more candidates of the other end
        std::set<std::string> told;
        IceGathering gathering = IceGathering::New;
        IceState ice = IceState::New;
        TransportState state = TransportState::New;
        std::vector<IceCandidate> found, theirs;  // of the generation in use
        std::optional<IceRoute> route;
        std::optional<bool> leads;  // the controlling end, as the two of them settled it
        Buffer certificate;  // of the other end
    };
    const Transport* transportFor(std::string_view mid) const;

    void resolveServers();
    void sync(bool media);
    void syncTransports();
    void syncMedia();
    void make(const TransportPlan& plan);
    void post(const Transport& t, std::function<void(LinkRef&, Micros now)> work);
    void remove(Transport& t);
    bool settle(RtcEvent& event);

    ConnectionConfig config_;
    std::shared_ptr<RtcService> service_;
    std::shared_ptr<EventQueue> events_;
    std::shared_ptr<std::atomic<uint32_t>> channelIds_;
    std::unique_ptr<JsepSession> jsep_;
    std::deque<RtcEvent> pending_;

    std::vector<IceServer> servers_;
    bool serversKnown_ = false;
    bool waitingForServers_ = false;  // to sync
    uint32_t serversAsked_ = 0;
    Micros serversBy_ = 0;

    std::map<uint32_t, Transport> transports_;
    std::vector<MediaPlan> plans_;
    std::map<uint32_t, std::shared_ptr<MediaSender>> senders_;
    std::map<uint32_t, std::shared_ptr<MediaSink>> sinks_;
    uint32_t dataTransport_ = 0;  // 0 before there is one
    std::vector<LinkChannel> early_;
    bool closed_ = false;
};

}  // namespace bro::net::rtc
