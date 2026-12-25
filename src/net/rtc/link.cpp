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
constexpr size_t kMostPayload = 1120;         // of video; with every header it fits 1200
constexpr size_t kMostPacedBytes = 600'000;   // then a frame is not worth sending
constexpr Micros kPaceBurst = 5'000;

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
        if (rtp_) rtp_->receiveRtp(d, TransportHost::now());
    };
    c.rtcp = [this](ByteView d) {
        if (!rtp_) return;
        const Micros now = TransportHost::now();
        rtp_->receiveRtcp(d, now);
        heardReport(d, now);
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
        RtcEvent e;
        e.kind = RtcEvent::Kind::Ice;
        e.id = id_;
        e.state = static_cast<int>(s);
        events_->push(std::move(e));
    };
    c.resolve = std::move(resolve);
    return c;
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
    events_->push(std::move(e));
    if (state == TransportState::Connected) {
        wasConnected_ = true;
        startData(TransportHost::now());
    }
    const bool on = state == TransportState::Connected || (wasConnected_ && state == TransportState::Disconnected);
    for (auto& [id, s] : streams_) {
        if (!s.media.advice) continue;
        s.media.advice->ready = on && sends(s.media.direction) && !s.media.sendCodecs.empty();
        s.needKey = s.needKey || !on;
    }
    if (state == TransportState::Closed && data_) data_->abort(toMs(TransportHost::now()));
}

void Link::close(Micros now) {
    if (data_) data_->abort(toMs(now));
    for (auto& [id, s] : streams_) {
        if (s.media.advice) s.media.advice->ready = false;
        if (rtp_ && s.ssrc) rtp_->removeStream(s.ssrc, now);
    }
    streams_.clear();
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

void Link::makeRtp(const std::string& cname) {
    if (rtp_) return;
    using namespace std::chrono;
    RtpSessionConfig config;
    config.cname = cname;
    config.unixMicrosAtZero =
        duration_cast<microseconds>(system_clock::now().time_since_epoch()).count() - TransportHost::now();
    RtpSession::Callbacks c;
    c.sendRtp = [this](ByteView p) { return transport_->sendRtp(p, TransportHost::now()); };
    c.sendRtcp = [this](ByteView p) { return transport_->sendRtcp(p); };
    c.resend = [this](uint32_t ssrc, uint16_t sequence) {
        return transport_->resendRtp(ssrc, sequence, TransportHost::now());
    };
    c.packet = [this](const RtpPacket& p, Micros now) { received(p, now); };
    c.keyFrame = [this](uint32_t ssrc) {
        for (auto& [id, s] : streams_)
            if (s.ssrc == ssrc && s.media.advice) s.media.advice->keyFrame = true;
    };
    c.goodbye = [this](uint32_t ssrc) { bySource_.erase(ssrc); };
    rtp_ = std::make_unique<RtpSession>(std::move(config), std::move(c));
}

void Link::setMedia(std::vector<LinkMedia> media, Micros now) {
    if (!media.empty()) makeRtp(media.front().cname);
    for (auto it = streams_.begin(); it != streams_.end();) {
        const bool stays = std::any_of(media.begin(), media.end(),
                                       [&](const LinkMedia& m) { return m.transceiver == it->first; });
        if (stays) {
            ++it;
            continue;
        }
        if (it->second.ssrc) rtp_->removeStream(it->second.ssrc, now);
        std::erase_if(bySource_, [&](const auto& s) { return s.second == it->first; });
        it = streams_.erase(it);
    }
    for (LinkMedia& m : media) {
        for (const RtpCodec& codec : m.receiveCodecs) {
            const bool nack = std::find(codec.feedback.begin(), codec.feedback.end(), "nack") != codec.feedback.end();
            rtp_->expect(codec.payloadType, codec.clockRate, nack);
        }
        Stream& s = streams_[m.transceiver];
        s.media = std::move(m);
        const bool sending = sends(s.media.direction) && !s.media.sendCodecs.empty();
        if (sending && !s.ssrc) {
            s.ssrc = rtp_->addStream(s.media.sendCodecs.front().clockRate, s.media.ssrc);
            s.base = randomId();
        }
        s.needKey = true;
        if (s.media.advice) s.media.advice->ready = sending && state_ == TransportState::Connected;
    }
    shareRate();
}

Link::Stream* Link::streamOf(const RtpPacket& p) {
    // Its name says it best, then its source; last, that only one would take it.
    for (auto& [id, s] : streams_) {
        if (!s.media.midExtension) continue;
        const auto mid = p.extension(s.media.midExtension);
        if (!mid || !std::equal(mid->begin(), mid->end(), s.media.mid.begin(), s.media.mid.end(),
                                [](uint8_t a, char b) { return a == static_cast<uint8_t>(b); }))
            continue;
        bySource_[p.ssrc] = id;
        return &s;
    }
    if (const auto it = bySource_.find(p.ssrc); it != bySource_.end()) {
        const auto s = streams_.find(it->second);
        return s == streams_.end() ? nullptr : &s->second;
    }
    for (auto& [id, s] : streams_) {
        const std::vector<uint32_t>& known = s.media.remoteSsrcs;
        if (std::find(known.begin(), known.end(), p.ssrc) == known.end()) continue;
        bySource_[p.ssrc] = id;
        return &s;
    }
    Stream* only = nullptr;
    for (auto& [id, s] : streams_) {
        const bool takes = receives(s.media.direction) &&
                           std::any_of(s.media.receiveCodecs.begin(), s.media.receiveCodecs.end(),
                                       [&](const RtpCodec& c) { return c.payloadType == p.payloadType; });
        if (!takes) continue;
        if (only) return nullptr;
        only = &s;
    }
    return only;
}

void Link::received(const RtpPacket& p, Micros now) {
    Stream* const s = streamOf(p);
    if (!s || !s->media.sink || !receives(s->media.direction)) return;
    for (const RtpCodec& codec : s->media.receiveCodecs) {
        if (codec.payloadType != p.payloadType) continue;
        s->from = p.ssrc;
        s->received = codec.name;
        s->media.sink->packet(codec, p, now);
        return;
    }
}

std::vector<RtpExtension> Link::extensionsOf(const Stream& s) const {
    if (!s.media.midExtension) return {};
    return {{s.media.midExtension, wire::view(s.media.mid)}};
}

void Link::sendFrame(uint32_t transceiver, EncodedFrame frame, Micros now) {
    const auto it = streams_.find(transceiver);
    if (it == streams_.end() || !rtp_ || !it->second.ssrc || state_ != TransportState::Connected) return;
    Stream& s = it->second;
    if (!sends(s.media.direction)) return;
    const auto codec = std::find_if(s.media.sendCodecs.begin(), s.media.sendCodecs.end(),
                                    [&](const RtpCodec& c) { return c.isNamed(frame.codec); });
    if (codec == s.media.sendCodecs.end()) return;
    const int64_t us = frame.timestampUs, rate = codec->clockRate;
    const auto timestamp = s.base + static_cast<uint32_t>(us / 1'000'000 * rate + us % 1'000'000 * rate / 1'000'000);
    if (s.media.kind == MediaKind::Audio) {
        ++s.frames;
        rtp_->send(s.ssrc, codec->payloadType, timestamp, false, frame.bytes, now, extensionsOf(s));
        return;
    }
    if ((s.needKey && !frame.key) || pacedBytes_ > kMostPacedBytes) {
        s.needKey = true;
        if (s.media.advice) s.media.advice->keyFrame = true;
        return;
    }
    s.needKey = false;
    ++s.frames;
    if (frame.key) ++s.keyFrames;
    const VideoPayload kind = codec->isNamed("VP9") ? VideoPayload::Vp9 : VideoPayload::Vp8;
    std::vector<ByteBuffer> pieces = packetizeFrame(kind, frame.bytes, frame.key, s.picture++, kMostPayload);
    for (size_t i = 0; i < pieces.size(); ++i) {
        pacedBytes_ += pieces[i].size();
        paced_.push_back({transceiver, s.ssrc, timestamp, codec->payloadType, i + 1 == pieces.size(), std::move(pieces[i])});
    }
    pace(now);
}

// A picture's packets go out spread over part of the time until the next one:
// a burst of them would be lost where a queue is short.
void Link::pace(Micros now) {
    const double kbps = std::max(rate_.kbps() * 2.5, 1500.0);
    while (!paced_.empty() && now >= paceAt_) {
        const Paced p = std::move(paced_.front());
        paced_.pop_front();
        pacedBytes_ -= p.payload.size();
        paceAt_ = std::max(paceAt_, now - kPaceBurst) + static_cast<Micros>(static_cast<double>(p.payload.size()) * 8000.0 / kbps);
        const auto it = streams_.find(p.transceiver);
        if (it != streams_.end())
            rtp_->send(p.ssrc, p.payloadType, p.timestamp, p.marker, p.payload, now, extensionsOf(it->second));
    }
}

void Link::heardReport(ByteView packet, Micros now) {
    const auto items = parseRtcp(packet);
    if (!items) return;
    double lost = -1;
    Micros rtt = 0;
    const auto look = [&](const std::vector<ReportBlock>& blocks) {
        for (const ReportBlock& b : blocks)
            for (const auto& [id, s] : streams_) {
                if (s.ssrc != b.ssrc || s.media.kind != MediaKind::Video) continue;
                lost = std::max(lost, b.fractionLost / 256.0);
                if (const auto stats = rtp_->sendStats(b.ssrc)) rtt = std::max(rtt, stats->rtt);
            }
    };
    for (const RtcpItem& item : *items) {
        if (const auto* const sr = std::get_if<SenderReport>(&item)) look(sr->blocks);
        else if (const auto* const rr = std::get_if<ReceiverReport>(&item)) look(rr->blocks);
    }
    if (lost < 0) return;
    uint64_t bytes = 0;
    double most = 0;
    for (const auto& [id, s] : streams_) {
        if (s.media.kind != MediaKind::Video || !s.ssrc) continue;
        if (const auto stats = rtp_->sendStats(s.ssrc)) bytes += stats->bytes;
        if (s.media.advice) most += s.media.advice->mostKbps;
    }
    const Micros time = now - reportedAt_;
    if (reportedAt_ != 0 && time > 100'000) {
        const double sent = bytes > bytesThen_ ? static_cast<double>(bytes - bytesThen_) * 8000.0 / static_cast<double>(time) : 0;
        rate_.report(lost, rtt, sent, most);
        shareRate();
    }
    if (reportedAt_ == 0 || time > 100'000) {
        reportedAt_ = now;
        bytesThen_ = bytes;
    }
}

void Link::shareRate() {
    int many = 0;
    const auto takes = [](const Stream& s) { return s.media.kind == MediaKind::Video && s.media.advice && sends(s.media.direction); };
    for (const auto& [id, s] : streams_) many += takes(s) ? 1 : 0;
    for (const auto& [id, s] : streams_)
        if (takes(s)) s.media.advice->kbps = std::min(static_cast<int>(rate_.kbps() / many), s.media.advice->mostKbps.load());
}

// --- Time ---

void Link::tick(Micros now) {
    if (data_) {
        data_->tick(toMs(now));
        sendWaiting(now);
        settleCounts();
    }
    if (!rtp_) return;
    rtp_->tick(now);
    pace(now);
    for (auto& [id, s] : streams_) {
        if (!s.media.sink) continue;
        s.media.sink->tick(now);
        if (s.media.sink->wantsKeyFrame(now) && s.from && receives(s.media.direction)) rtp_->requestKeyFrame(*s.from);
    }
}

Micros Link::wake() const {
    Micros at = kNoWake;
    if (data_) at = std::min(at, fromMs(data_->nextTimeout()));
    if (!rtp_) return at;
    at = std::min(at, rtp_->wake());
    if (!paced_.empty()) at = std::min(at, paceAt_);
    for (const auto& [id, s] : streams_)
        if (s.media.sink) at = std::min(at, s.media.sink->wake());
    return at;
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
        pair.add("availableOutgoingBitrate", rate_.kbps() * 1000);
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
    for (const auto& [id, s] : streams_) {
        const char* const kind = mediaKindName(s.media.kind);
        const double clock = s.media.kind == MediaKind::Audio ? 48000 : 90000;
        if (const auto out = s.ssrc ? rtp_->sendStats(s.ssrc) : std::nullopt) {
            const std::string key = "O" + std::to_string(s.ssrc);
            StatRow row{"outbound-rtp", key, {}};
            row.add("ssrc", s.ssrc);
            row.addText("kind", kind);
            row.addText("mid", s.media.mid);
            row.addText("transportId", name);
            if (!s.media.sendCodecs.empty()) row.addText("codecId", name + "C" + std::to_string(s.media.sendCodecs.front().payloadType));
            row.add("packetsSent", static_cast<double>(out->packets));
            row.add("bytesSent", static_cast<double>(out->bytes));
            row.add("retransmittedPacketsSent", static_cast<double>(out->resent));
            if (s.media.kind == MediaKind::Video) {
                row.add("framesSent", static_cast<double>(s.frames));
                row.add("framesEncoded", static_cast<double>(s.frames));
                row.add("keyFramesEncoded", static_cast<double>(s.keyFrames));
                if (s.media.advice) row.add("targetBitrate", s.media.advice->kbps * 1000.0);
            }
            row.addText("remoteId", "Q" + std::to_string(s.ssrc));
            sent += out->bytes;
            rows.push_back(std::move(row));
            StatRow there{"remote-inbound-rtp", "Q" + std::to_string(s.ssrc), {}};
            there.add("ssrc", s.ssrc);
            there.addText("kind", kind);
            there.addText("localId", key);
            there.addText("transportId", name);
            there.add("packetsLost", static_cast<double>(out->lost));
            there.add("fractionLost", out->fractionLost);
            there.add("jitter", static_cast<double>(out->jitter) / 1e6);
            if (out->rtt > 0) there.add("roundTripTime", static_cast<double>(out->rtt) / 1e6);
            rows.push_back(std::move(there));
        }
        if (const auto in = s.from ? rtp_->receiveStats(*s.from) : std::nullopt) {
            StatRow row{"inbound-rtp", "I" + std::to_string(*s.from), {}};
            row.add("ssrc", *s.from);
            row.addText("kind", kind);
            row.addText("mid", s.media.mid);
            row.addText("transportId", name);
            row.add("packetsReceived", static_cast<double>(in->packets));
            row.add("bytesReceived", static_cast<double>(in->bytes));
            row.add("packetsLost", static_cast<double>(in->lost));
            row.add("jitter", static_cast<double>(in->jitter) / 1e6);
            row.add("nackCount", static_cast<double>(in->nacked));
            for (const RtpCodec& c : s.media.receiveCodecs)
                if (c.name == s.received) row.addText("codecId", name + "C" + std::to_string(c.payloadType));
            if (s.media.sink) s.media.sink->stats(row);
            got += in->bytes;
            rows.push_back(std::move(row));
        }
        std::vector<RtpCodec> codecs = s.media.sendCodecs;
        codecs.insert(codecs.end(), s.media.receiveCodecs.begin(), s.media.receiveCodecs.end());
        for (const RtpCodec& c : codecs) {
            const std::string key = name + "C" + std::to_string(c.payloadType);
            if (std::any_of(rows.begin(), rows.end(), [&](const StatRow& r) { return r.id == key; })) continue;
            StatRow row{"codec", key, {}};
            row.add("payloadType", c.payloadType);
            row.addText("transportId", name);
            row.addText("mimeType", std::string(kind) + "/" + c.name);
            row.add("clockRate", c.clockRate ? static_cast<double>(c.clockRate) : clock);
            if (s.media.kind == MediaKind::Audio) row.add("channels", c.channels);
            if (!c.fmtp.empty()) row.addText("sdpFmtpLine", c.fmtp);
            rows.push_back(std::move(row));
        }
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
