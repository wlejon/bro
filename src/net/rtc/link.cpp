#include "net/rtc/link.h"

#include "net/crypto.h"
#include "net/rtc/names.h"
#include "net/rtc/transport/stun.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>

namespace bro::net::rtc {

namespace {

constexpr Micros kNoWake = std::numeric_limits<Micros>::max();

}  // namespace

// --- Between the halves ---

Micros fromMs(double ms) {
    if (!(ms < 1e15)) return kNoWake;
    return static_cast<Micros>(std::ceil(ms * 1000.0));
}

IceCandidate toSession(const Candidate& c) {
    IceCandidate out;
    out.foundation = c.foundation;
    out.component = static_cast<uint32_t>(c.component);
    out.protocol = c.udp ? "udp" : "tcp";
    out.priority = c.priority;
    out.address = c.host;
    out.port = c.port;
    out.type = iceTypeName(c.type);
    out.relatedAddress = c.relatedHost;
    out.relatedPort = c.relatedPort;
    out.ufrag = c.ufrag;
    return out;
}

Candidate toTransport(const IceCandidate& c) {
    Candidate out;
    out.foundation = c.foundation;
    out.component = static_cast<int>(c.component);
    out.udp = c.protocol == "udp";
    out.priority = c.priority;
    out.host = c.address;
    out.port = c.port;
    out.type = c.type == "srflx"   ? Candidate::Type::ServerReflexive
               : c.type == "prflx" ? Candidate::Type::PeerReflexive
               : c.type == "relay" ? Candidate::Type::Relayed
                                   : Candidate::Type::Host;
    out.relatedHost = c.relatedAddress;
    out.relatedPort = c.relatedPort;
    out.ufrag = c.ufrag;
    return out;
}

Fingerprint toSession(const CertFingerprint& f) { return {f.algorithm, f.digest}; }
CertFingerprint toTransport(const Fingerprint& f) { return {f.algorithm, f.digest}; }

void EventQueue::push(RtcEvent event) {
    bool first;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        first = events_.empty();
        events_.push_back(std::move(event));
    }
    if (first && wake_) wake_();
}

std::vector<RtcEvent> EventQueue::take() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(events_, {});
}

// --- The transport ---

Link::Link(uint32_t id, std::shared_ptr<EventQueue> events, std::shared_ptr<std::atomic<uint32_t>> ids, Names& names,
           bool hideHosts)
    : id_(id), events_(std::move(events)), ids_(std::move(ids)), names_(names), hideHosts_(hideHosts) {}

PeerTransport::Callbacks Link::callbacks(std::function<void(const std::string&)> resolve) {
    PeerTransport::Callbacks c;
    c.state = [this](TransportState s) { stateChanged(s); };
    c.data = [this](ByteView d) {
        if (!data_) return;
        data_->receive(d, toMs(TransportHost::now()));
        settleCounts();
    };
    c.rtp = [this](ByteView d) {
        if (media_) media_->receiveRtp(d, TransportHost::now());
    };
    c.rtcp = [this](ByteView d) {
        if (media_) media_->receiveRtcp(d, TransportHost::now());
    };
    c.candidate = [this](const Candidate& found) { tell(found); };
    c.gathering = [this](IceGathering g) {
        RtcEvent e;
        e.kind = RtcEvent::Kind::Gathering;
        e.id = id_;
        e.state = static_cast<int>(g);
        events_->push(std::move(e));
    };
    c.iceState = [this](IceState s) {
        iceState_ = s;
        tellIce();
    };
    c.resolve = std::move(resolve);
    return c;
}

void Link::tellIce() {
    if (!transport_) return;
    const IceAgent& ice = transport_->ice();
    RtcEvent e;
    e.kind = RtcEvent::Kind::Ice;
    e.id = id_;
    e.state = static_cast<int>(iceState_);
    e.flag = ice.controlling();
    toldRemote_.reset();
    if (const auto way = ice.selected()) {
        e.route = IceRoute{way->remote, way->type, way->priority, way->relayed};
        toldRemote_ = way->remote;
        toldRelayed_ = way->relayed;
    }
    events_->push(std::move(e));
}

void Link::tellAssociation() {
    RtcEvent e;
    e.kind = RtcEvent::Kind::Association;
    e.id = id_;
    e.flag = client_;
    e.state = data_->association().outgoingStreams();
    for (const auto& [id, channel] : channels_) {
        const ChannelInit* const init = data_->channelInit(channel.handle);
        if (init && init->id) e.streams.emplace_back(id, *init->id);
    }
    events_->push(std::move(e));
}

void Link::tell(Candidate c) {
    if (hideHosts_) {
        if (c.type == Candidate::Type::Host) {
            if (const auto address = c.address()) c.host = names_.nameOf(*address);
            // It was a hash of the address, which is soon guessed.
            c.foundation = std::to_string(static_cast<uint32_t>(std::hash<std::string>{}(c.host)));
        } else {
            c.relatedHost = "0.0.0.0";
            c.relatedPort = 0;
        }
    }
    RtcEvent e;
    e.kind = RtcEvent::Kind::Candidate;
    e.id = id_;
    e.candidate = std::move(c);
    events_->push(std::move(e));
}

void Link::stateChanged(TransportState state) {
    state_ = state;
    RtcEvent e;
    e.kind = RtcEvent::Kind::Transport;
    e.id = id_;
    e.state = static_cast<int>(state);
    if (state == TransportState::Failed && transport_) e.text = transport_->error();
    if (state == TransportState::Connected && transport_) e.data = transport_->peerCertificate();
    events_->push(std::move(e));
    if (state == TransportState::Connected) {
        wasConnected_ = true;
        startData(TransportHost::now());
    }
    if (media_) media_->setConnected(usable(), TransportHost::now());
    if (state == TransportState::Closed && data_) data_->abort(toMs(TransportHost::now()));
}

void Link::renew(DtlsRole ours, std::vector<CertFingerprint> peer, Micros now) {
    wasConnected_ = false;
    if (!transport_->renew(ours, std::move(peer), now)) return;
    setDtlsRole(ours);
    for (auto it = channels_.begin(); data_ && it != channels_.end();) {
        const ChannelInit* const init = data_->channelInit(it->second.handle);
        if (!init || data_->channelState(it->second.handle) != ChannelState::Connecting) {
            ++it;
            continue;
        }
        LinkChannel kept{it->first, *init, it->second.count};
        if (!kept.init.negotiated) kept.init.id.reset();  // it goes by which end we are
        early_.push_back(std::move(kept));
        it = channels_.erase(it);
    }
    if (data_) data_->abort(toMs(now));
    while (!channels_.empty()) channelGone(channels_.begin()->first, "the other end is another");
    data_.reset();
    plan_.reset();
    dataStarted_ = false;
    if (media_) media_->close(now);
    media_.reset();
    route_.reset();
}

void Link::close(Micros now) {
    if (data_) data_->abort(toMs(now));
    if (media_) media_->close(now);
}

// --- Data channels ---

void Link::setData(const SctpPlan& plan, size_t mostReceived, Micros now) {
    plan_ = plan;
    if (data_) {
        data_->setRemoteMaxMessage(static_cast<size_t>(plan.remoteMaxMessageSize));
        return;
    }
    DataTransportCallbacks c;
    c.sendPacket = [this](ByteSpan packet) { transport_->sendData(packet); };
    c.onConnected = [this] { tellAssociation(); };
    c.onChannel = [this](ChannelHandle handle, const ChannelInit& init) {
        Channel channel;
        channel.handle = handle;
        channel.count = std::make_shared<ChannelCount>();
        channel.label = init.label;
        RtcEvent e;
        e.kind = RtcEvent::Kind::Channel;
        e.id = ids_->fetch_add(1);
        e.init = init;
        e.count = channel.count;
        channels_.emplace(e.id, std::move(channel));
        events_->push(std::move(e));
    };
    c.onOpen = [this](ChannelHandle handle) {
        const uint32_t id = idOf(handle);
        const ChannelInit* const init = data_->channelInit(handle);
        if (!id || !init) return;
        RtcEvent e;
        e.kind = RtcEvent::Kind::Open;
        e.id = id;
        e.state = init->id.value_or(uint16_t{0});
        events_->push(std::move(e));
    };
    c.onMessage = [this](ChannelHandle handle, bool text, Buffer data) {
        const uint32_t id = idOf(handle);
        if (!id) return;
        Channel& channel = channels_.at(id);
        ++channel.received;
        channel.receivedBytes += data.size();
        RtcEvent e;
        e.kind = RtcEvent::Kind::Message;
        e.id = id;
        e.flag = text;
        e.data = std::move(data);
        events_->push(std::move(e));
    };
    c.onClosing = [this](ChannelHandle handle) {
        RtcEvent e;
        e.kind = RtcEvent::Kind::Closing;
        e.id = idOf(handle);
        if (e.id) events_->push(std::move(e));
    };
    c.onClosed = [this](ChannelHandle handle, const std::string& error) {
        if (const uint32_t id = idOf(handle)) channelGone(id, error);
    };
    SctpConfig config;
    config.remotePort = plan.remotePort;
    config.maxReceiveMessage = mostReceived;
    data_ = std::make_unique<DataTransport>(std::move(c), std::move(config));
    for (LinkChannel& channel : std::exchange(early_, {})) createChannel(std::move(channel), now);
    if (state_ == TransportState::Connected) startData(now);
}

void Link::startData(Micros now) {
    if (!data_ || !plan_ || dataStarted_ || !transport_) return;
    dataStarted_ = true;
    data_->start(client_, static_cast<size_t>(plan_->remoteMaxMessageSize), toMs(now));
    settleCounts();
}

uint32_t Link::idOf(ChannelHandle handle) const {
    for (const auto& [id, channel] : channels_)
        if (channel.handle == handle) return id;
    return 0;
}

void Link::channelGone(uint32_t id, const std::string& error) {
    channels_.erase(id);
    std::erase_if(waiting_, [id](const Waiting& w) { return w.channel == id; });
    RtcEvent e;
    e.kind = RtcEvent::Kind::Closed;
    e.id = id;
    e.text = error;
    events_->push(std::move(e));
}

void Link::createChannel(LinkChannel wanted, Micros now) {
    if (!data_) {
        early_.push_back(std::move(wanted));
        return;
    }
    CreateError error = CreateError::None;
    Channel channel;
    channel.handle = data_->create(wanted.init, toMs(now), error);
    if (!channel.handle) {
        channelGone(wanted.id, error == CreateError::Closed ? "the transport is closed" : "the channel could not be made");
        return;
    }
    channel.count = std::move(wanted.count);
    channel.label = wanted.init.label;
    const ChannelHandle handle = channel.handle;
    channels_.emplace(wanted.id, std::move(channel));
    if (data_->channelState(handle) != ChannelState::Open) return;
    RtcEvent e;
    e.kind = RtcEvent::Kind::Open;
    e.id = wanted.id;
    e.state = data_->channelInit(handle)->id.value_or(uint16_t{0});
    events_->push(std::move(e));
}

void Link::sendMessage(uint32_t channel, bool text, Buffer data, Micros now) {
    if (!waiting_.empty()) {
        waiting_.push_back({channel, text, false, std::move(data)});
        return;
    }
    deliver(channel, text, std::move(data), true, now);
    settleCounts();
}

void Link::deliver(uint32_t id, bool text, Buffer data, bool mayWait, Micros now) {
    const auto it = channels_.find(id);
    if (it == channels_.end() || !data_) return;
    const size_t size = data.size();
    const std::string_view asText(reinterpret_cast<const char*>(data.data()), size);
    // Counted first: what goes out at once is seen to have gone.
    it->second.known += size;
    const SendError error = text ? data_->sendText(it->second.handle, asText, toMs(now))
                                 : data_->sendBinary(it->second.handle, data, toMs(now));
    const auto after = channels_.find(id);  // sending may have ended it
    if (after == channels_.end()) return;
    if (error == SendError::None) {
        ++after->second.sent;
        after->second.sentBytes += size;
        return;
    }
    after->second.known -= size;
    if (error == SendError::QueueFull && mayWait) waiting_.push_back({id, text, false, std::move(data)});
    else after->second.count->amount -= static_cast<int64_t>(size);
}

void Link::sendWaiting(Micros now) {
    while (!waiting_.empty()) {
        Waiting w = std::move(waiting_.front());
        waiting_.pop_front();
        if (w.close) {
            closeChannel(w.channel, now);
            continue;
        }
        const size_t before = waiting_.size();
        deliver(w.channel, w.text, std::move(w.data), true, now);
        if (waiting_.size() > before) {
            // Still no room; it keeps its place.
            std::rotate(waiting_.begin(), waiting_.end() - 1, waiting_.end());
            return;
        }
    }
}

void Link::closeChannel(uint32_t id, Micros now) {
    if (std::any_of(waiting_.begin(), waiting_.end(), [id](const Waiting& w) { return w.channel == id; })) {
        waiting_.push_back({id, false, true, {}});
        return;
    }
    if (std::erase_if(early_, [id](const LinkChannel& c) { return c.id == id; }) != 0) {
        channelGone(id, "");
        return;
    }
    const auto it = channels_.find(id);
    if (it != channels_.end() && data_) data_->close(it->second.handle, toMs(now));
}

// What went out since the last look.
void Link::settleCounts() {
    if (!data_) return;
    for (auto& [id, channel] : channels_) {
        const size_t left = data_->bufferedAmount(channel.handle);
        if (left >= channel.known) continue;
        const auto gone = static_cast<int64_t>(channel.known - left);
        channel.known = left;
        const int64_t before = channel.count->amount.fetch_sub(gone);
        const int64_t threshold = channel.count->threshold;
        if (before <= threshold || before - gone > threshold) continue;
        RtcEvent e;
        e.kind = RtcEvent::Kind::Low;
        e.id = id;
        events_->push(std::move(e));
    }
}

// --- Sound and pictures ---

void Link::setMedia(std::vector<LinkMedia> media, Micros now) {
    if (!media_) {
        if (media.empty()) return;
        using namespace std::chrono;
        CallMediaConfig config;
        config.cname = media.front().cname;
        config.unixMicrosAtZero =
            duration_cast<microseconds>(system_clock::now().time_since_epoch()).count() - TransportHost::now();
        CallMedia::Callbacks c;
        c.sendRtp = [this](ByteView p) { return transport_->sendRtp(p, TransportHost::now()); };
        c.sendRtcp = [this](ByteView p) { return transport_->sendRtcp(p); };
        c.resend = [this](uint32_t ssrc, uint16_t sequence) {
            return transport_->resendRtp(ssrc, sequence, TransportHost::now());
        };
        c.now = [] { return TransportHost::now(); };
        media_ = std::make_unique<CallMedia>(std::move(config), std::move(c));
        media_->setConnected(usable(), now);
    }
    media_->setMedia(std::move(media), now);
}

void Link::sendFrame(uint32_t transceiver, EncodedFrame frame, Micros now) {
    if (media_) media_->sendFrame(transceiver, std::move(frame), now);
}

void Link::playTone(uint32_t transceiver, uint8_t key, Micros lasts, Micros now) {
    if (media_) media_->playTone(transceiver, key, lasts, now);
}

// Another way to the peer carries more or less than the one before.
void Link::lookAtRoute(Micros now) {
    const auto way = transport_->ice().selected();
    if (!way || route_ == way->remote) return;
    if (route_) media_->routeChanged(now);
    route_ = way->remote;
}

// --- Time ---

void Link::tick(Micros now) {
    if (transport_) {
        // The pair may change while the state stays.
        const auto way = transport_->ice().selected();
        if (way && (toldRemote_ != way->remote || toldRelayed_ != way->relayed)) tellIce();
    }
    if (data_) {
        data_->tick(toMs(now));
        sendWaiting(now);
        settleCounts();
    }
    if (!media_) return;
    lookAtRoute(now);
    media_->tick(now);
}

Micros Link::wake() const {
    Micros at = kNoWake;
    if (data_) at = std::min(at, fromMs(data_->nextTimeout()));
    return media_ ? std::min(at, media_->wake()) : at;
}

// --- Statistics ---

void Link::stats(std::vector<StatRow>& rows, Micros) const {
    static constexpr const char* kStates[] = {"new", "connecting", "connected", "connected", "failed", "closed"};
    const std::string name = "T" + std::to_string(id_);
    StatRow transport{"transport", name, {}};
    transport.addText("dtlsState", kStates[static_cast<size_t>(state_)]);
    const IceAgent& ice = transport_->ice();
    transport.addText("iceRole", ice.controlling() ? "controlling" : "controlled");
    transport.addText("iceLocalUsernameFragment", ice.local().ufrag);
    uint64_t sent = 0, got = 0;
    if (const auto way = ice.selected()) {
        transport.addText("selectedCandidatePairId", name + "P");
        StatRow pair{"candidate-pair", name + "P", {}};
        pair.addText("transportId", name);
        pair.addText("state", "succeeded");
        pair.addFlag("nominated", true);
        pair.addText("remoteCandidateId", name + "R");
        pair.add("currentRoundTripTime", static_cast<double>(way->rtt) / 1e6);
        if (media_) pair.add("availableOutgoingBitrate", media_->bandwidth().kbps() * 1000);
        rows.push_back(std::move(pair));
        StatRow remote{"remote-candidate", name + "R", {}};
        remote.addText("transportId", name);
        remote.add("port", way->remote.port);
        remote.addText("protocol", "udp");
        if (!hideHosts_) remote.addText("address", hostOf(way->remote));
        rows.push_back(std::move(remote));
    }
    size_t number = 0;
    for (const Candidate& c : ice.localCandidates()) {
        StatRow row{"local-candidate", name + "L" + std::to_string(number++), {}};
        row.addText("transportId", name);
        row.addText("candidateType", iceTypeName(c.type));
        row.addText("protocol", "udp");
        row.add("port", c.port);
        row.add("priority", c.priority);
        if (!hideHosts_) row.addText("address", c.host);
        rows.push_back(std::move(row));
    }
    if (media_) {
        media_->stats(rows, name);
        sent += media_->bytesSent();
        got += media_->bytesReceived();
    }
    for (const auto& [id, c] : channels_) {
        static constexpr const char* kChannelStates[] = {"connecting", "open", "closing", "closed"};
        StatRow row{"data-channel", "D" + std::to_string(id), {}};
        row.addText("label", c.label);
        if (const ChannelInit* const init = data_->channelInit(c.handle)) {
            row.addText("protocol", init->protocol);
            if (init->id) row.add("dataChannelIdentifier", *init->id);
        }
        row.addText("state", kChannelStates[static_cast<size_t>(data_->channelState(c.handle))]);
        row.add("messagesSent", static_cast<double>(c.sent));
        row.add("bytesSent", static_cast<double>(c.sentBytes));
        row.add("messagesReceived", static_cast<double>(c.received));
        row.add("bytesReceived", static_cast<double>(c.receivedBytes));
        sent += c.sentBytes;
        got += c.receivedBytes;
        rows.push_back(std::move(row));
    }
    transport.add("bytesSent", static_cast<double>(sent));
    transport.add("bytesReceived", static_cast<double>(got));
    rows.push_back(std::move(transport));
}

}  // namespace bro::net::rtc
