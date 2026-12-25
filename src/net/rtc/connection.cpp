#include "net/rtc/connection.h"

#include "net/rtc/media/frame_tap.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kServersWithin = 5'000'000;

std::string lowered(std::string_view text) {
    std::string out(text);
    for (char& c : out)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}

RtpCodec codecOf(uint8_t payloadType, const char* name, uint32_t clockRate, uint32_t channels, const char* fmtp,
                 std::vector<std::string> feedback) {
    RtpCodec c;
    c.payloadType = payloadType;
    c.name = name;
    c.clockRate = clockRate;
    c.channels = channels;
    c.fmtp = fmtp;
    c.feedback = std::move(feedback);
    return c;
}

IceCredentials credentialsOf(const IceParameters& p) { return {p.ufrag, p.pwd}; }

IceServer serverAt(const NetAddress& address, const ServerUrl& url) {
    return {address, url.turn, url.user, url.password, url.way, url.host};
}

/// Those over UDP in front: the first relay is the one that is liked best.
void sortServers(std::vector<IceServer>& servers) {
    std::stable_sort(servers.begin(), servers.end(), [](const IceServer& a, const IceServer& b) { return a.way < b.way; });
}

}  // namespace

std::shared_ptr<RtcService> RtcService::get() {
    static std::mutex mutex;
    static std::weak_ptr<RtcService> last;
    const std::lock_guard<std::mutex> lock(mutex);
    std::shared_ptr<RtcService> service = last.lock();
    if (!service) last = service = std::make_shared<RtcService>();
    return service;
}

std::optional<ServerUrl> ServerUrl::parse(std::string_view url) {
    ServerUrl s;
    const size_t colon = url.find(':');
    if (colon == std::string_view::npos) return std::nullopt;
    const std::string scheme = lowered(url.substr(0, colon));
    const bool secure = scheme == "stuns" || scheme == "turns";
    if (!secure && scheme != "stun" && scheme != "turn") return std::nullopt;
    s.turn = scheme.starts_with("turn");
    s.port = secure ? 5349 : 3478;
    s.usable = s.turn || !secure;
    if (secure) s.way = ServerWay::Tls;
    std::string_view rest = url.substr(colon + 1);
    if (const size_t question = rest.find('?'); question != std::string_view::npos) {
        const std::string query = lowered(rest.substr(question + 1));
        if (!s.turn || (query != "transport=udp" && query != "transport=tcp")) return std::nullopt;
        if (query == "transport=udp") s.usable = !secure;
        else if (!secure) s.way = ServerWay::Tcp;
        rest = rest.substr(0, question);
    }
    std::string_view port;
    if (rest.starts_with('[')) {
        const size_t end = rest.find(']');
        if (end == std::string_view::npos) return std::nullopt;
        s.host = rest.substr(1, end - 1);
        rest = rest.substr(end + 1);
        if (!rest.empty() && rest.front() != ':') return std::nullopt;
        if (!rest.empty()) port = rest.substr(1);
        if (!rest.empty() && port.empty()) return std::nullopt;
    } else {
        const size_t at = rest.find(':');
        s.host = rest.substr(0, at);
        if (at != std::string_view::npos) {
            port = rest.substr(at + 1);
            if (port.empty()) return std::nullopt;
        }
    }
    if (!port.empty()) {
        const auto [end, error] = std::from_chars(port.data(), port.data() + port.size(), s.port);
        if (error != std::errc{} || end != port.data() + port.size() || s.port == 0) return std::nullopt;
    }
    if (s.host.empty() || s.host.find_first_of("/@ ") != std::string::npos) return std::nullopt;
    return s;
}

// --- The encoders' way in ---

void MediaSender::moveTo(std::weak_ptr<RtcService> service, std::shared_ptr<LinkRef> ref) {
    const std::lock_guard<std::mutex> lock(mutex_);
    service_ = std::move(service);
    ref_ = std::move(ref);
}

void MediaSender::send(EncodedFrame frame) {
    std::shared_ptr<RtcService> service;
    std::shared_ptr<LinkRef> ref;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        service = service_.lock();
        ref = ref_;
    }
    if (!service || !ref) return;
    service->host.post([ref, id = transceiver_, frame = std::move(frame)](Micros now) mutable {
        if (ref->link) ref->link->sendFrame(id, std::move(frame), now);
    });
}

void MediaSender::setTap(std::shared_ptr<FrameTap> tap, bool video) {
    if (const std::shared_ptr<FrameTap> before = advice->tap()) before->detach();
    if (tap) {
        const auto write = [weak = weak_from_this()](TappedFrame f) {
            const std::shared_ptr<MediaSender> self = weak.lock();
            if (!self) return;
            f.frame.through = true;
            self->send(std::move(f.frame));
        };
        const auto askKey = [advice = advice](const std::optional<std::string>& rid) -> std::optional<uint8_t> {
            const std::vector<EncodingSettings> all = advice->encodings();
            size_t i = 0;
            if (rid) {
                // (One alone has no name on the wire.)
                while (i < all.size() && all[i].rid != *rid) ++i;
                if (all.size() < 2 || i == all.size()) return std::nullopt;
            }
            advice->keyFrames.fetch_or(1u << i);
            return static_cast<uint8_t>(i);
        };
        tap->attach(FrameTap::Side::Sender, video, write, askKey);
    }
    advice->setTap(std::move(tap));
    advice->keyFrames = ~0u;
}

const std::vector<RtpCodec>& rtcAudioCodecs() {
    static const std::vector<RtpCodec> codecs = {
        codecOf(111, "opus", 48000, 2, "minptime=10;useinbandfec=1;stereo=1;sprop-stereo=1", {"transport-cc"}),
        codecOf(63, "red", 48000, 2, "111/111", {}),
        codecOf(110, "telephone-event", 48000, 1, "0-15", {}),
    };
    return codecs;
}

namespace {

std::vector<RtpCodec> videoCodecs(const VideoAbilities& can) {
    std::vector<RtpCodec> out;
    // Each with the payload type after it for its repeats.
    const auto add = [&](uint8_t type, const char* name, const char* fmtp, bool sends) {
        out.push_back(codecOf(type, name, 90000, 1, fmtp, {"ccm fir", "nack", "nack pli", "transport-cc"}));
        out.back().receiveOnly = !sends;
        out.push_back(codecOf(static_cast<uint8_t>(type + 1), "rtx", 90000, 1, "", {}));
        out.back().fmtp = "apt=" + std::to_string(type);
    };
    add(96, "VP8", "", true);
    add(98, "VP9", "profile-id=0", true);
    if (can.h264) {
        // Constrained baseline, which is what is sent as any of them; baseline; main.
        add(102, "H264", "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f", can.h264Sends);
        add(104, "H264", "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42001f", can.h264Sends);
        add(106, "H264", "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d001f", can.h264Sends);
    }
    if (can.av1) add(45, "AV1", "level-idx=5;profile=0;tier=0", false);
    out.push_back(codecOf(118, "flexfec-03", 90000, 1, "repair-window=10000000", {"transport-cc"}));
    return out;
}

std::vector<RtpCodec>& ownVideoCodecs() {
    static std::vector<RtpCodec> codecs = videoCodecs({});
    return codecs;
}

}  // namespace

void setVideoAbilities(const VideoAbilities& can) { ownVideoCodecs() = videoCodecs(can); }

const std::vector<RtpCodec>& rtcVideoCodecs() { return ownVideoCodecs(); }

const std::vector<HeaderExtension>& rtcHeaderExtensions() {
    static const std::vector<HeaderExtension> extensions = {
        {1, kMidUri, Direction::SendRecv},
        {3, kTransportSequenceUri, Direction::SendRecv},
        {4, kRidUri, Direction::SendRecv},
        {5, kRepairedRidUri, Direction::SendRecv},
    };
    return extensions;
}

const std::vector<HeaderExtension>& rtcVideoExtensions() {
    static const std::vector<HeaderExtension> extensions = [] {
        std::vector<HeaderExtension> all = rtcHeaderExtensions();
        all.push_back({8, kDependencyUri, Direction::RecvOnly});
        return all;
    }();
    return extensions;
}

// --- The connection ---

Connection::Connection(ConnectionConfig config)
    : config_(std::move(config)), service_(RtcService::get()), events_(std::make_shared<EventQueue>(config_.wake)),
      channelIds_(std::make_shared<std::atomic<uint32_t>>(1)) {
    if (!config_.certificate) config_.certificate = Certificate::make();
    JsepConfig jsep;
    jsep.bundlePolicy = config_.bundlePolicy;
    jsep.audioCodecs = rtcAudioCodecs();
    jsep.videoCodecs = rtcVideoCodecs();
    jsep.audioExtensions = rtcHeaderExtensions();
    jsep.videoExtensions = rtcVideoExtensions();
    if (config_.certificate) jsep.fingerprints = {toSession(config_.certificate->fingerprint())};
    jsep.maxMessageSize = kMostMessage;
    jsep_ = std::make_unique<JsepSession>(std::move(jsep));
    resolveServers();
}

Connection::~Connection() { close(); }

void Connection::close() {
    if (closed_) return;
    closed_ = true;
    jsep_->close();
    for (auto& [id, t] : transports_) remove(t);
    transports_.clear();
    for (auto& [id, s] : senders_) {
        s->moveTo({}, nullptr);
        s->advice->ready = false;
    }
    senders_.clear();
    sinks_.clear();
    plans_.clear();
    pending_.clear();
    service_.reset();
}

void Connection::setServers(std::vector<ServerUrl> servers, bool relayOnly) {
    if (closed_) return;
    config_.servers = std::move(servers);
    config_.relayOnly = relayOnly;
    resolveServers();
}

void Connection::resolveServers() {
    servers_.clear();
    ++serversAsked_;
    std::vector<ServerUrl> named;
    for (const ServerUrl& s : config_.servers) {
        if (!s.usable) continue;
        if (const auto address = makeAddress(s.host, s.port)) servers_.push_back(serverAt(*address, s));
        else named.push_back(s);
    }
    sortServers(servers_);
    serversKnown_ = named.empty();
    if (serversKnown_) return;
    serversBy_ = TransportHost::now() + kServersWithin;

    struct Asking {
        std::mutex mutex;
        size_t left;
        std::vector<std::optional<IceServer>> found;
    };
    auto asking = std::make_shared<Asking>();
    asking->left = named.size();
    asking->found.resize(named.size());
    for (size_t i = 0; i < named.size(); ++i) {
        service_->names.lookup(named[i].host, named[i].port,
                               [asking, i, s = named[i], events = events_, turn = serversAsked_](std::vector<NetAddress> all) {
                                   RtcEvent e;
                                   {
                                       const std::lock_guard<std::mutex> lock(asking->mutex);
                                       if (!all.empty()) asking->found[i] = serverAt(all.front(), s);
                                       if (--asking->left != 0) return;
                                       for (auto& f : asking->found)
                                           if (f) e.servers.push_back(std::move(*f));
                                   }
                                   e.kind = RtcEvent::Kind::Servers;
                                   e.id = turn;
                                   events->push(std::move(e));
                               });
    }
}

// --- Descriptions ---

JsepResult Connection::setLocal(std::optional<SdpType> type, std::string_view sdp) {
    JsepResult r = jsep_->setLocal(type, sdp);
    if (!r.error) sync(true);
    return r;
}

JsepResult Connection::setRemote(SdpType type, std::string_view sdp) {
    JsepResult r = jsep_->setRemote(type, sdp);
    if (!r.error) sync(true);
    return r;
}

JsepError Connection::addCandidate(std::string_view candidate, std::optional<std::string_view> mid,
                                   std::optional<uint32_t> section, std::string_view ufrag) {
    std::optional<uint32_t> transport;
    JsepError error = jsep_->addRemoteCandidate(candidate, mid, section, ufrag, transport);
    if (!error) sync(false);
    return error;
}

// Makes the network agree with what the descriptions came to.
void Connection::sync(bool media) {
    if (closed_) return;
    if (media) plans_ = jsep_->media();
    if (!serversKnown_) {
        waitingForServers_ = true;
        return;
    }
    syncTransports();
    if (media) syncMedia();
}

void Connection::post(const Transport& t, std::function<void(LinkRef&, Micros)> work) {
    service_->host.post([ref = t.ref, work = std::move(work)](Micros now) {
        if (ref->peer) work(*ref, now);
    });
}

void Connection::remove(Transport& t) {
    service_->host.post([ref = t.ref, host = &service_->host](Micros now) {
        if (!ref->peer) return;
        ref->link->close(now);
        host->remove(std::exchange(ref->peer, nullptr));
        ref->link = nullptr;
    });
}

void Connection::make(const TransportPlan& plan) {
    Transport t;
    t.ref = std::make_shared<LinkRef>();
    t.local = plan.local;
    t.controlling = plan.controlling;
    TransportConfig c;
    c.ice.servers = servers_;
    c.ice.controlling = plan.controlling;
    c.ice.relayOnly = config_.relayOnly;
    c.ice.local = credentialsOf(plan.local);
    c.certificate = config_.certificate;
    service_->host.post([ref = t.ref, c = std::move(c), id = plan.id, events = events_, ids = channelIds_,
                         hide = config_.hideHosts, names = &service_->names, host = &service_->host](Micros now) {
        auto link = std::make_unique<Link>(id, events, ids, *names, hide);
        auto callbacks = link->callbacks([ref, names, host](const std::string& name) {
            names->resolveLocal(name, [ref, host, name](std::vector<NetAddress> found) {
                host->post([ref, name, found = std::move(found)](Micros at) {
                    if (ref->peer) ref->peer->transport->ice().resolved(name, found, at);
                });
            });
        });
        TransportHost::Peer* const peer = host->add(c, std::move(callbacks));
        if (!peer) {
            RtcEvent e;
            e.kind = RtcEvent::Kind::Transport;
            e.id = id;
            e.state = static_cast<int>(TransportState::Failed);
            e.text = "there is no socket to be had";
            events->push(std::move(e));
            return;
        }
        ref->peer = peer;
        ref->link = link.get();
        link->attach(*peer->transport);
        peer->session = std::move(link);
        peer->transport->ice().gather(now);
    });
    transports_.emplace(plan.id, std::move(t));
}

void Connection::syncTransports() {
    const std::vector<TransportPlan> plans = jsep_->transports();
    for (auto it = transports_.begin(); it != transports_.end();) {
        const bool stays = std::any_of(plans.begin(), plans.end(), [&](const TransportPlan& p) { return p.id == it->first; });
        if (!stays) remove(it->second);
        it = stays ? std::next(it) : transports_.erase(it);
    }
    for (const TransportPlan& plan : plans) {
        const bool isNew = !transports_.contains(plan.id);
        if (isNew) make(plan);
        Transport& t = transports_.at(plan.id);
        t.mids = plan.mids;
        if (!isNew && !(plan.local == t.local)) {
            t.local = plan.local;
            t.found.clear();
            // Until there is an answer, what is known of the other end is of
            // the generation that ends.
            if (jsep_->state() == SignalingState::Stable) t.remote = {};
            post(t, [ours = credentialsOf(plan.local)](LinkRef& ref, Micros now) {
                ref.peer->transport->ice().restart(now, &ours);
            });
        }
        if (plan.controlling != t.controlling) {
            t.controlling = plan.controlling;
            t.leads.reset();
            post(t, [on = plan.controlling](LinkRef& ref, Micros) { ref.peer->transport->ice().setControlling(on); });
        }
        if (!plan.hasRemote) continue;
        // Another certificate is another peer, which the first was handed over to.
        const bool another = t.secured && !sameCertificate(t.prints, plan.remoteFingerprints);
        if ((!t.secured || another) && plan.role != DtlsSetup::None) {
            t.secured = true;
            t.prints = plan.remoteFingerprints;
            t.certificate.clear();
            std::vector<CertFingerprint> prints;
            for (const Fingerprint& f : plan.remoteFingerprints) prints.push_back(toTransport(f));
            const DtlsRole ours = plan.role == DtlsSetup::Active ? DtlsRole::Client : DtlsRole::Server;
            post(t, [ours, prints, another](LinkRef& ref, Micros now) {
                if (another) return ref.link->renew(ours, prints, now);
                ref.link->setDtlsRole(ours);
                ref.peer->transport->setRemote(ours, prints, now);
            });
        }
        if (!(plan.remote == t.remote)) {
            t.remote = plan.remote;
            t.told.clear();
            t.theirs.clear();
            t.ended = false;
            post(t, [theirs = credentialsOf(plan.remote)](LinkRef& ref, Micros now) {
                ref.peer->transport->ice().setRemote(theirs, now);
            });
        }
        for (const IceCandidate& c : plan.remoteCandidates) {
            if (!t.told.insert(writeCandidate(c)).second) continue;
            t.theirs.push_back(c);
            post(t, [c = toTransport(c)](LinkRef& ref, Micros now) { ref.peer->transport->ice().addRemote(c, now); });
        }
        if (plan.remoteEndOfCandidates && !t.ended) {
            t.ended = true;
            post(t, [](LinkRef& ref, Micros now) { ref.peer->transport->ice().endOfRemote(now); });
        }
    }
}

void Connection::syncMedia() {
    std::map<uint32_t, std::vector<LinkMedia>> of;
    for (const MediaPlan& p : plans_) {
        LinkMedia m;
        m.transceiver = p.transceiver;
        m.mid = p.mid;
        m.kind = p.kind;
        m.direction = p.direction;
        m.sendCodecs = p.sendCodecs;
        m.receiveCodecs = p.receiveCodecs;
        m.ssrc = p.ssrc;
        m.extensions = extensionIdsOf(p.extensions);
        m.rtxSsrc = p.rtxSsrc;
        m.fecSsrc = p.fecSsrc;
        m.sendRids = p.sendRids;
        m.remoteSsrcs = p.remoteSsrcs;
        m.remoteSsrcGroups = p.remoteSsrcGroups;
        m.cname = p.cname;
        if (const auto it = sinks_.find(p.transceiver); it != sinks_.end()) m.sink = it->second;
        const std::shared_ptr<MediaSender> out = sender(p.transceiver);
        m.advice = out->advice;
        if (const auto t = transports_.find(p.transport); t != transports_.end()) out->moveTo(service_, t->second.ref);
        of[p.transport].push_back(std::move(m));
    }
    for (auto& [id, t] : transports_) {
        std::vector<LinkMedia> media = std::move(of[id]);
        if (media.empty() && !t.hadMedia) continue;
        t.hadMedia = !media.empty();
        post(t, [media = std::move(media)](LinkRef& ref, Micros now) { ref.link->setMedia(media, now); });
    }
    const std::optional<SctpPlan> data = jsep_->sctp();
    if (!data) return;
    const auto t = transports_.find(data->transport);
    if (t == transports_.end()) return;
    dataTransport_ = data->transport;
    post(t->second, [plan = *data, channels = std::exchange(early_, {})](LinkRef& ref, Micros now) {
        ref.link->setData(plan, kMostMessage, now);
        for (const LinkChannel& c : channels) ref.link->createChannel(c, now);
    });
}

// --- Data channels ---

uint32_t Connection::createChannel(ChannelInit init, std::shared_ptr<ChannelCount> count) {
    if (closed_) return 0;
    LinkChannel c;
    c.id = channelIds_->fetch_add(1);
    c.init = std::move(init);
    c.count = std::move(count);
    const uint32_t id = c.id;
    jsep_->enableData();
    if (const auto t = transports_.find(dataTransport_); t != transports_.end())
        post(t->second, [c = std::move(c)](LinkRef& ref, Micros now) { ref.link->createChannel(c, now); });
    else early_.push_back(std::move(c));
    return id;
}

void Connection::send(uint32_t channel, bool text, Buffer data) {
    const auto t = transports_.find(dataTransport_);
    if (t == transports_.end()) return;
    post(t->second, [channel, text, data = std::move(data)](LinkRef& ref, Micros now) mutable {
        ref.link->sendMessage(channel, text, std::move(data), now);
    });
}

void Connection::closeChannel(uint32_t channel) {
    if (closed_) return;
    if (std::erase_if(early_, [&](const LinkChannel& c) { return c.id == channel; }) != 0) {
        RtcEvent e;
        e.kind = RtcEvent::Kind::Closed;
        e.id = channel;
        events_->push(std::move(e));
        return;
    }
    if (const auto t = transports_.find(dataTransport_); t != transports_.end())
        post(t->second, [channel](LinkRef& ref, Micros now) { ref.link->closeChannel(channel, now); });
}

// --- Media ---

std::shared_ptr<MediaSender> Connection::sender(uint32_t transceiver) {
    std::shared_ptr<MediaSender>& s = senders_[transceiver];
    if (!s) s = std::make_shared<MediaSender>(transceiver);
    return s;
}

void Connection::playTone(uint32_t transceiver, uint8_t key, Micros lasts) {
    const MediaPlan* const p = plan(transceiver);
    const auto t = p ? transports_.find(p->transport) : transports_.end();
    if (t == transports_.end()) return;
    post(t->second, [=](LinkRef& ref, Micros now) { ref.link->playTone(transceiver, key, lasts, now); });
}

void Connection::setSink(uint32_t transceiver, std::shared_ptr<MediaSink> sink) {
    if (!closed_) sinks_[transceiver] = std::move(sink);
}

std::function<void()> Connection::networkWake() const {
    return [weak = std::weak_ptr<RtcService>(service_)] {
        if (const auto service = weak.lock()) service->host.post([](Micros) {});
    };
}

const MediaPlan* Connection::plan(uint32_t transceiver) const {
    for (const MediaPlan& p : plans_)
        if (p.transceiver == transceiver) return &p;
    return nullptr;
}

// --- What happened ---

std::optional<RtcEvent> Connection::next() {
    while (!closed_) {
        if (!serversKnown_ && TransportHost::now() > serversBy_) {
            // Without them there may still be a way.
            serversKnown_ = true;
            if (std::exchange(waitingForServers_, false)) sync(true);
        }
        if (pending_.empty()) {
            for (RtcEvent& e : events_->take()) pending_.push_back(std::move(e));
            if (pending_.empty()) return std::nullopt;
        }
        RtcEvent e = std::move(pending_.front());
        pending_.pop_front();
        if (settle(e)) return e;
    }
    return std::nullopt;
}

// Takes note of it; false when the page has nothing to do with it.
bool Connection::settle(RtcEvent& e) {
    if (e.kind == RtcEvent::Kind::Servers) {
        if (e.id != serversAsked_ || serversKnown_) return false;
        servers_.insert(servers_.end(), e.servers.begin(), e.servers.end());
        sortServers(servers_);
        serversKnown_ = true;
        if (std::exchange(waitingForServers_, false)) sync(true);
        return false;
    }
    if (e.kind != RtcEvent::Kind::Candidate && e.kind != RtcEvent::Kind::Gathering && e.kind != RtcEvent::Kind::Ice &&
        e.kind != RtcEvent::Kind::Transport)
        return true;
    const auto it = transports_.find(e.id);
    if (it == transports_.end()) return false;
    Transport& t = it->second;
    if (e.kind == RtcEvent::Kind::Candidate) {
        if (e.candidate.ufrag != t.local.ufrag || t.mids.empty()) return false;  // of a generation that is over
        const IceCandidate c = toSession(e.candidate);
        jsep_->addLocalCandidate(e.id, c);
        t.found.push_back(c);
        e.text = writeCandidate(c);
        e.mid = t.mids.front();
        e.section = jsep_->sectionIndex(e.mid);
    } else if (e.kind == RtcEvent::Kind::Gathering) {
        t.gathering = static_cast<IceGathering>(e.state);
        if (t.gathering == IceGathering::Complete) jsep_->endLocalCandidates(e.id);
        if (!t.mids.empty()) e.mid = t.mids.front();
        e.section = jsep_->sectionIndex(e.mid);
        e.candidate.ufrag = t.local.ufrag;
    } else if (e.kind == RtcEvent::Kind::Ice) {
        t.ice = static_cast<IceState>(e.state);
        t.leads = e.flag;
        t.route = e.route;
    } else {
        t.state = static_cast<TransportState>(e.state);
        if (t.state == TransportState::Connected && !e.data.empty()) t.certificate = std::move(e.data);
        if (t.state == TransportState::Failed && t.ice == IceState::New) t.ice = IceState::Failed;  // no socket
    }
    return true;
}

Connection::States Connection::states() const {
    if (closed_) return {"complete", "closed", "closed"};
    States s{"new", "new", "new"};
    if (transports_.empty()) return s;
    const auto any = [&](auto test) {
        return std::any_of(transports_.begin(), transports_.end(), [&](const auto& t) { return test(t.second); });
    };
    const auto ice = [&](IceState state) { return any([state](const Transport& t) { return t.ice == state; }); };
    const auto is = [&](TransportState state) { return any([state](const Transport& t) { return t.state == state; }); };
    const auto gathers = [&](IceGathering g) { return any([g](const Transport& t) { return t.gathering == g; }); };

    if (gathers(IceGathering::Gathering)) s.gathering = "gathering";
    else if (!gathers(IceGathering::New)) s.gathering = "complete";

    if (ice(IceState::Failed)) s.ice = "failed";
    else if (ice(IceState::Disconnected)) s.ice = "disconnected";
    else if (ice(IceState::Checking)) s.ice = "checking";
    else if (ice(IceState::New)) s.ice = ice(IceState::Connected) ? "checking" : "new";
    else s.ice = "connected";

    // One the other end closed is no longer a way to it.
    if (is(TransportState::Failed) || ice(IceState::Failed)) s.connection = "failed";
    else if (is(TransportState::Disconnected) || is(TransportState::Closed)) s.connection = "disconnected";
    else if (is(TransportState::Connecting)) s.connection = "connecting";
    else if (is(TransportState::New)) s.connection = is(TransportState::Connected) ? "connecting" : "new";
    else s.connection = "connected";
    return s;
}

uint32_t Connection::transportId(std::string_view mid) const {
    for (const auto& [id, t] : transports_)
        if (std::find(t.mids.begin(), t.mids.end(), mid) != t.mids.end()) return id;
    return 0;
}

std::string Connection::transportMid(uint32_t id) const {
    const auto it = transports_.find(id);
    return it == transports_.end() || it->second.mids.empty() ? std::string() : it->second.mids.front();
}

const char* Connection::transportState(std::string_view mid) const {
    static constexpr const char* kNames[] = {"new", "connecting", "connected", "connected", "failed", "closed"};
    for (const auto& [id, t] : transports_)
        if (std::find(t.mids.begin(), t.mids.end(), mid) != t.mids.end()) return kNames[static_cast<size_t>(t.state)];
    return "";
}

const Connection::Transport* Connection::transportFor(std::string_view mid) const {
    for (const auto& [id, t] : transports_)
        if (std::find(t.mids.begin(), t.mids.end(), mid) != t.mids.end()) return &t;
    return nullptr;
}

Buffer Connection::remoteCertificate(std::string_view mid) const {
    const Transport* const t = transportFor(mid);
    return t ? t->certificate : Buffer{};
}

std::optional<Connection::IceView> Connection::iceView(std::string_view mid) const {
    static constexpr const char* kStates[] = {"new", "checking", "connected", "disconnected", "failed", "closed"};
    static constexpr const char* kGathering[] = {"new", "gathering", "complete"};
    const Transport* const t = transportFor(mid);
    if (!t) return std::nullopt;
    IceView v;
    v.role = t->leads.value_or(t->controlling) ? "controlling" : "controlled";
    v.state = kStates[static_cast<size_t>(t->ice)];
    v.gathering = kGathering[static_cast<size_t>(t->gathering)];
    v.mid = t->mids.front();
    v.section = jsep_->sectionIndex(v.mid);
    v.local = t->local;
    v.remote = t->remote;
    v.hasRemote = !t->remote.ufrag.empty();
    v.localCandidates = t->found;
    v.remoteCandidates = t->theirs;
    if (!t->route) return v;

    // Ours is the best of its kind; theirs is one they told us of, if it is.
    const IceCandidate* ours = nullptr;
    for (const IceCandidate& c : t->found)
        if ((c.type == "relay") == t->route->relayed && (!ours || c.priority > ours->priority)) ours = &c;
    const std::string host = hostOf(t->route->remote);
    const IceCandidate* theirs = nullptr;
    for (const IceCandidate& c : t->theirs) {
        if (c.port != t->route->remote.port) continue;
        // A name is not given away.
        if (c.address == host || (!theirs && c.address.ends_with(".local"))) theirs = &c;
        if (c.address == host) break;
    }
    if (!ours) return v;
    IceCandidate found;
    if (theirs) {
        found = *theirs;
    } else {
        found.foundation = "0";
        found.priority = t->route->priority;
        found.address = host;
        found.port = t->route->remote.port;
        found.type = iceTypeName(t->route->type);
        found.ufrag = t->remote.ufrag;
    }
    v.selected.emplace(*ours, std::move(found));
    return v;
}

void Connection::requestStats(uint32_t id) {
    if (closed_) return;
    std::vector<std::shared_ptr<LinkRef>> refs;
    for (const auto& [key, t] : transports_) refs.push_back(t.ref);
    service_->host.post([refs = std::move(refs), id, events = events_](Micros) {
        RtcEvent e;
        e.kind = RtcEvent::Kind::Stats;
        e.id = id;
        for (const auto& ref : refs)
            if (ref->link) ref->link->report(e.rows);
        events->push(std::move(e));
    });
}

}  // namespace bro::net::rtc
