#include "net/rtc/media/call_media.h"

#include "net/crypto.h"
#include "net/rtc/media/frame_tap.h"

#include <algorithm>
#include <array>
#include <limits>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kNever = std::numeric_limits<Micros>::max();
constexpr size_t kMostPayload = 1080;          // of a picture; with every header, and as a repair, it fits 1200
constexpr size_t kHeaders = 44;                // about: RTP's with its extensions, and SRTP's tag
constexpr Micros kBehind = 200'000;            // the encoders are to wait
constexpr Micros kMostQueued = 900'000;        // then a frame is not worth sending
constexpr Micros kShareEvery = 100'000;
constexpr Micros kSyncEvery = 250'000;
constexpr int kSoundKbps = 32, kLittleSoundKbps = 16, kSoundHeaders = 16;  // for 50 packets a second
constexpr double kRedLoss = 0.01, kMuchLoss = 0.15;
constexpr uint32_t kRedReach = 1u << 14;       // ticks a block may be older
constexpr int kMostAtOnce = 256;

}  // namespace

CallMedia::CallMedia(CallMediaConfig config, Callbacks callbacks)
    : config_(std::move(config)), callbacks_(std::move(callbacks)), bandwidth_(config_.limits), ownSsrc_(randomId()) {
    RtpSessionConfig session;
    session.cname = config_.cname;
    session.unixMicrosAtZero = config_.unixMicrosAtZero;
    RtpSession::Callbacks c;
    c.sendRtp = [this](ByteView p) {
        went_.assign(p.begin(), p.end());
        return callbacks_.sendRtp(p);
    };
    c.sendRtcp = [this](ByteView p) { return callbacks_.sendRtcp(p); };
    c.resend = [this](uint32_t ssrc, uint16_t sequence) {
        queueRepeat(ssrc, sequence, callbacks_.now());
        return false;  // counted when it goes out
    };
    c.packet = [this](const RtpPacket& p, Micros now) { received(p, now); };
    c.keyFrame = [this](uint32_t ssrc) {
        Encoding* e = nullptr;
        Stream* const s = streamBySsrc(ssrc, &e);
        if (!s) return;
        ++e->keyAsked;
        // Asked before the last one can have arrived there: that one is the answer.
        if (e->keyAt != 0 && callbacks_.now() - e->keyAt < roundTrip()) return;
        const auto which = static_cast<uint8_t>(e - s->out.encodings.data());
        if (s->media.advice) s->media.advice->keyFrames.fetch_or(1u << which);
    };
    c.goodbye = [this](uint32_t ssrc) {
        bySource_.erase(ssrc);
        for (auto& [id, s] : streams_)
            if (s.in.from == ssrc) s.in.from.reset();
    };
    rtp_ = std::make_unique<RtpSession>(std::move(session), std::move(c));
}

// --- What there is ---

void CallMedia::setMedia(std::vector<LinkMedia> media, Micros now) {
    for (auto it = streams_.begin(); it != streams_.end();) {
        const bool stays = std::any_of(media.begin(), media.end(),
                                       [&](const LinkMedia& m) { return m.transceiver == it->first; });
        if (stays) {
            ++it;
            continue;
        }
        dropEncodings(it->second, now);
        std::erase_if(bySource_, [&](const auto& s) { return s.second == it->first; });
        it = streams_.erase(it);
    }
    numberExtension_ = 0;
    for (LinkMedia& m : media) {
        if (m.extensions.transportSequence) numberExtension_ = m.extensions.transportSequence;
        for (const RtpCodec& c : m.receiveCodecs) {
            const bool nack = std::find(c.feedback.begin(), c.feedback.end(), "nack") != c.feedback.end();
            rtp_->expect(c.payloadType, c.clockRate, nack && !isHelperCodec(c));
        }
        Stream& s = streams_[m.transceiver];
        s.media = std::move(m);
        const bool sending = sends(s.media.direction) && mainCodec(s.media.sendCodecs);
        const size_t wanted = std::clamp<size_t>(s.media.sendRids.size(), 1, kMostEncodings);
        if (sending && s.out.encodings.size() != wanted) dropEncodings(s, now);
        if (sending) makeEncodings(s);
        for (Encoding& e : s.out.encodings) e.needKey = true;
        if (!s.media.advice) continue;
        s.media.advice->ready = sending && connected_;
        s.media.advice->dtx = sending && mainCodec(s.media.sendCodecs)->parameter("usedtx") == "1";
    }
    useRate(now);
}

void CallMedia::makeEncodings(Stream& s) {
    if (!s.out.encodings.empty()) return;
    const LinkMedia& m = s.media;
    const RtpCodec& codec = *mainCodec(m.sendCodecs);
    const bool repeats = repeatingCodec(m.sendCodecs, codec.payloadType) != nullptr;
    const size_t count = std::clamp<size_t>(m.sendRids.size(), 1, kMostEncodings);
    s.out.base = randomId();
    for (size_t i = 0; i < count; ++i) {
        Encoding e;
        // A description names the sources of one encoding; of several, their rids.
        e.ssrc = rtp_->addStream(codec.clockRate, count == 1 ? m.ssrc : 0);
        if (repeats) e.rtxSsrc = rtp_->addStream(codec.clockRate, count == 1 ? m.rtxSsrc : 0);
        if (count == 1 && m.fecSsrc && codecNamed(m.sendCodecs, "flexfec-03"))
            e.fecSsrc = rtp_->addStream(codec.clockRate, m.fecSsrc);
        if (!m.sendRids.empty()) e.rid = m.sendRids[i];
        e.numbers.picture = static_cast<uint16_t>(randomId() & 0x3FFF);
        e.numbers.base = static_cast<uint8_t>(randomId());
        s.out.encodings.push_back(std::move(e));
    }
}

void CallMedia::dropEncodings(Stream& s, Micros now) {
    if (s.media.advice) s.media.advice->ready = false;
    pacer_.clear(s.media.transceiver);
    for (const Encoding& e : s.out.encodings)
        for (const uint32_t ssrc : {e.ssrc, e.rtxSsrc, e.fecSsrc}) {
            if (!ssrc) continue;
            rtp_->removeStream(ssrc, now);
            sent_.forget(ssrc);
        }
    s.out.encodings.clear();
}

void CallMedia::setConnected(bool connected, Micros now) {
    connected_ = connected;
    for (auto& [id, s] : streams_) {
        if (s.media.advice) s.media.advice->ready = connected && !s.out.encodings.empty() && sends(s.media.direction);
        if (connected) continue;
        pacer_.clear(id);
        for (Encoding& e : s.out.encodings) e.needKey = true;
    }
    if (connected) useRate(now);
}

void CallMedia::close(Micros now) {
    for (auto& [id, s] : streams_) dropEncodings(s, now);
    streams_.clear();
    bySource_.clear();
    connected_ = false;
}

CallMedia::Stream* CallMedia::streamBySsrc(uint32_t ssrc, Encoding** encoding) {
    for (auto& [id, s] : streams_)
        for (Encoding& e : s.out.encodings) {
            if (e.ssrc != ssrc) continue;
            *encoding = &e;
            return &s;
        }
    return nullptr;
}

Micros CallMedia::roundTrip() const {
    Micros rtt = 0;
    for (const auto& [id, s] : streams_)
        for (const Encoding& e : s.out.encodings)
            if (const auto stats = rtp_->sendStats(e.ssrc)) rtt = std::max(rtt, stats->rtt);
    return rtt > 0 ? rtt : bandwidth_.rtt();
}

// --- Frames in ---

void CallMedia::sendFrame(uint32_t transceiver, EncodedFrame frame, Micros now) {
    const auto it = streams_.find(transceiver);
    if (it == streams_.end() || !connected_ || !sends(it->second.media.direction)) return;
    Stream& s = it->second;
    const RtpCodec* const codec = codecNamed(s.media.sendCodecs, frame.codec);
    if (!codec || frame.encoding >= s.out.encodings.size() || frame.bytes.empty()) return;
    const int64_t us = frame.timestampUs, rate = codec->clockRate;
    const auto timestamp = s.out.base + static_cast<uint32_t>(us / 1'000'000 * rate + us % 1'000'000 * rate / 1'000'000);
    Encoding& e = s.out.encodings[frame.encoding];
    if (!frame.through) {
        std::shared_ptr<FrameTap> tap = s.media.advice ? s.media.advice->tap() : nullptr;
        if (tap != s.out.tap) {
            // Who takes them over has to begin with a whole picture.
            s.out.tap = std::move(tap);
            for (Encoding& other : s.out.encodings) other.needKey = other.backNeedsKey = true;
        }
    }
    const bool sound = s.media.kind == MediaKind::Audio;
    if (!sound && !admit(s, e, frame)) return;
    if (!frame.through && s.out.tap) return toTap(s, *codec, e, std::move(frame), timestamp, now);
    if (sound) {
        s.out.soundTimestamp = timestamp;
        s.out.soundAt = now;
        if (s.out.tones.sounding()) return;
        ++e.frames;
        queueSound(s, *codec, frame, timestamp, now);
    } else {
        if (frame.layers.spatial == 0) {
            ++e.frames;
            if (frame.key) {
                ++e.keyFrames;
                e.keyAt = now;
            }
        }
        queuePictures(s, *codec, e, frame, timestamp, now);
    }
    pace(now);
}

bool CallMedia::admit(Stream& s, Encoding& e, EncodedFrame& frame) {
    bool& needKey = frame.through ? e.backNeedsKey : e.needKey;
    std::optional<int64_t>& at = frame.through ? e.backAt : e.pictureAt;
    if (frame.layers.spatial == 0) {
        const bool late = pacer_.queueTime() > kMostQueued;
        // One that no other needs can be left out alone.
        const bool alone = frame.layers.temporalCount > 1 && frame.layers.temporal + 1 == frame.layers.temporalCount;
        if (late && alone && !frame.key) return false;
        if ((needKey && !frame.key) || late || e.kbps <= 0) {
            // Of what comes back, those before a key frame that is still on
            // its way are no reason for another.
            const bool before = frame.through && needKey && !frame.key && ((frame.picture - e.keyWent) & 0x4000) != 0;
            if (!before) e.needKey = true;
            needKey = true;
            if (s.media.advice && e.kbps > 0 && e.needKey) s.media.advice->keyFrames.fetch_or(1u << frame.encoding);
            return false;
        }
        needKey = false;
        if (!frame.through) {
            e.numbers.picture = static_cast<uint16_t>((e.numbers.picture + 1) & 0x7FFF);
            if (frame.layers.temporal == 0) ++e.numbers.base;
            if (frame.key) e.keyWent = e.numbers.picture;
        }
    } else if (needKey || at != frame.timestampUs) {
        return false;  // the layer below it did not go
    }
    at = frame.timestampUs;
    if (!frame.through) {
        frame.picture = e.numbers.picture;
        frame.base = e.numbers.base;
    }
    return true;
}

void CallMedia::toTap(Stream& s, const RtpCodec& codec, Encoding& e, EncodedFrame frame, uint32_t timestamp, Micros now) {
    TappedFrame t;
    t.ssrc = e.ssrc;
    t.payloadType = codec.payloadType;
    t.timestamp = timestamp;
    t.at = now;
    if (s.media.kind == MediaKind::Video) {
        const FrameLayers& l = frame.layers;
        if (frame.key && l.spatial == 0) {
            e.widths = l.widths;
            e.heights = l.heights;
            if (const auto size = keyFrameSize(videoPayloadOf(codec), frame.bytes)) {
                e.widths[0] = static_cast<uint16_t>(size->first);
                e.heights[0] = static_cast<uint16_t>(size->second);
            }
        }
        const size_t layer = std::min<size_t>(l.spatial, e.widths.size() - 1);
        t.width = e.widths[layer];
        t.height = e.heights[layer];
        t.number = frame.picture;
        if (frame.key) t.needs.emplace();
        else if (l.temporalCount <= 1 && l.spatialCount <= 1) t.needs = std::vector<uint16_t>{static_cast<uint16_t>((frame.picture - 1) & 0x7FFF)};
    }
    t.frame = std::move(frame);
    s.out.tap->put(std::move(t));
}

void CallMedia::queuePictures(Stream& s, const RtpCodec& codec, Encoding& e, const EncodedFrame& frame, uint32_t timestamp,
                              Micros now) {
    const VideoPayload kind = videoPayloadOf(codec);
    const PictureNumbers numbers{frame.picture, frame.base};
    if (frame.key) e.keyKbps = e.kbps;
    std::vector<ByteBuffer> pieces = packetizeFrame(kind, frame.bytes, frame.key, frame.layers, numbers, kMostPayload);
    const std::vector<EncodingSettings> settings = s.media.advice ? s.media.advice->encodings() : std::vector<EncodingSettings>(1);
    for (size_t i = 0; i < pieces.size(); ++i) {
        PacedPacket p;
        p.kind = PaceClass::Picture;
        p.transceiver = s.media.transceiver;
        p.encoding = frame.encoding;
        p.ssrc = e.ssrc;
        p.payloadType = codec.payloadType;
        p.timestamp = timestamp;
        p.marker = p.last = i + 1 == pieces.size() && frame.layers.last;
        p.priority = settings[std::min<size_t>(frame.encoding, settings.size() - 1)].priority;
        p.key = frame.key;
        p.payload = std::move(pieces[i]);
        p.bytes = p.payload.size() + kHeaders;
        pacer_.push(std::move(p), now);
    }
}

void CallMedia::queueSound(Stream& s, const RtpCodec& codec, EncodedFrame& frame, uint32_t timestamp, Micros now) {
    PacedPacket p;
    p.kind = PaceClass::Sound;
    p.transceiver = s.media.transceiver;
    p.ssrc = s.out.encodings.front().ssrc;
    p.payloadType = codec.payloadType;
    p.timestamp = timestamp;
    std::deque<Sound>& before = s.out.before;
    // The first after a silence is marked: it is a good place to begin at.
    p.marker = before.empty() || timestamp - before.back().timestamp > codec.clockRate / 25;
    const double loss = bandwidth_.loss();
    const RtpCodec* const red = codecNamed(s.media.sendCodecs, "red");
    if (red && loss > kRedLoss && bandwidth_.kbps() > 2 * kSoundKbps) {
        std::vector<RedBlock> blocks;
        const size_t many = loss > kMuchLoss ? 2 : 1;
        for (size_t i = before.size() > many ? before.size() - many : 0; i < before.size(); ++i)
            if (timestamp - before[i].timestamp < kRedReach)
                blocks.push_back({codec.payloadType, timestamp - before[i].timestamp, before[i].payload});
        blocks.push_back({codec.payloadType, 0, frame.bytes});
        p.payload = writeRed(blocks);
        p.payloadType = red->payloadType;
    } else {
        p.payload = frame.bytes;
    }
    p.bytes = p.payload.size() + kHeaders;
    before.push_back({timestamp, std::move(frame.bytes)});
    if (before.size() > 2) before.pop_front();
    pacer_.push(std::move(p), now);
}

void CallMedia::playTone(uint32_t transceiver, uint8_t key, Micros lasts, Micros now) {
    const auto it = streams_.find(transceiver);
    if (it == streams_.end() || !connected_ || !sends(it->second.media.direction)) return;
    Out& out = it->second.out;
    const RtpCodec* const codec = codecNamed(it->second.media.sendCodecs, "telephone-event");
    if (!codec || out.encodings.empty()) return;
    // Its time is of the one line the sound's is of.
    out.toneTimestamp = out.soundAt == 0 ? out.base
                                         : out.soundTimestamp + static_cast<uint32_t>((now - out.soundAt) * codec->clockRate / 1'000'000);
    out.tones.start(key, lasts, now);
}

void CallMedia::queueTones(Stream& s, Micros now) {
    if (!s.out.tones.sounding()) return;
    const RtpCodec* const codec = codecNamed(s.media.sendCodecs, "telephone-event");
    if (!codec || s.out.encodings.empty()) return s.out.tones.stop();
    while (std::optional<TonePacket> tone = s.out.tones.next(codec->clockRate, now)) {
        PacedPacket p;
        p.kind = PaceClass::Sound;
        p.transceiver = s.media.transceiver;
        p.ssrc = s.out.encodings.front().ssrc;
        p.payloadType = codec->payloadType;
        p.timestamp = s.out.toneTimestamp;
        p.marker = tone->marker;
        p.payload = std::move(tone->payload);
        p.bytes = p.payload.size() + kHeaders;
        pacer_.push(std::move(p), now);
    }
}

// The other end misses a packet.
void CallMedia::queueRepeat(uint32_t ssrc, uint16_t sequence, Micros now) {
    Encoding* e = nullptr;
    Stream* const s = streamBySsrc(ssrc, &e);
    if (!s || !connected_) return;
    ++e->nacked;
    // Where a key picture is on its way, those before it are not needed.
    if (s->media.kind == MediaKind::Video &&
        (e->needKey || (e->keyFrom && ((sequence - *e->keyFrom) & 0x8000) != 0))) return;
    const Micros rtt = roundTrip();
    const ByteBuffer* const packet = sent_.again(ssrc, sequence, std::max<Micros>(rtt * 3 / 4, 10'000), now);
    if (!packet) return;
    PacedPacket p;
    p.kind = PaceClass::Again;
    p.transceiver = s->media.transceiver;
    p.encoding = static_cast<uint8_t>(e - s->out.encodings.data());
    const auto type = static_cast<uint8_t>((*packet)[1] & 0x7F);
    if (const RtpCodec* const rtx = repeatingCodec(s->media.sendCodecs, type); rtx && e->rtxSsrc) {
        p.ssrc = e->rtxSsrc;
        p.payloadType = rtx->payloadType;
        p.timestamp = wire::get32(packet->data() + 4);
        p.marker = ((*packet)[1] & 0x80) != 0;
        p.payload = repeatPayload(*packet);
    } else {
        p.ssrc = ssrc;
        p.again = sequence;
    }
    p.bytes = packet->size() + 16;
    pacer_.push(std::move(p), now);
}

void CallMedia::queueRepairs(Stream& s, Encoding& e, uint8_t index, uint32_t timestamp, Micros now) {
    const RtpCodec* const fec = codecNamed(s.media.sendCodecs, "flexfec-03");
    if (!fec) return;
    for (ByteBuffer& payload : e.fec.pictureEnds(planFec(bandwidth_.loss(), bandwidth_.lossBurst(), roundTrip()))) {
        PacedPacket p;
        p.kind = PaceClass::Repair;
        p.transceiver = s.media.transceiver;
        p.encoding = index;
        p.ssrc = e.fecSsrc;
        p.payloadType = fec->payloadType;
        p.timestamp = timestamp;
        p.bytes = payload.size() + kHeaders;
        p.payload = std::move(payload);
        pacer_.push(std::move(p), now);
    }
}

// --- Packets out ---

void CallMedia::pace(Micros now) {
    if (!connected_) return;
    for (int i = 0; i < kMostAtOnce; ++i) {
        const Pacer::Next next = pacer_.next(now);
        const uint64_t before = wireSent_;
        if (next.packet) {
            send(*next.packet, next.probe, now);
            pacer_.sent(std::max<size_t>(static_cast<size_t>(wireSent_ - before), 1), next.probe, now);
        } else if (next.padding == 0) {
            break;
        } else if (pad(next.padding, next.probe, now)) {
            pacer_.sent(static_cast<size_t>(wireSent_ - before), next.probe, now);
        } else {
            pacer_.noPadding();
            break;
        }
    }
    if (pacer_.queueTime() > kMostQueued) dropStale();
    const bool behind = pacer_.queueTime() > kBehind;
    for (auto& [id, s] : streams_)
        if (s.media.advice && s.media.kind == MediaKind::Video) s.media.advice->behind = behind;
}

// The path got narrow, and what waits for it would arrive long after its time:
// a new picture is sooner there than the rest of the old ones.
void CallMedia::dropStale() {
    for (auto& [id, s] : streams_) {
        if (!s.media.advice || s.media.kind != MediaKind::Video) continue;
        for (size_t i = 0; i < s.out.encodings.size(); ++i) {
            Encoding& e = s.out.encodings[i];
            // (A key picture made for a wide path is too large itself.)
            if (e.kbps <= 0 || !pacer_.dropPictures(id, static_cast<uint8_t>(i), e.keyKbps > 1.5 * e.kbps)) continue;
            e.needKey = true;
            s.media.advice->keyFrames.fetch_or(1u << i);
        }
    }
}

void CallMedia::send(const PacedPacket& p, int probe, Micros now) {
    const auto it = streams_.find(p.transceiver);
    if (it == streams_.end() || p.encoding >= it->second.out.encodings.size()) return;
    Stream& s = it->second;
    Encoding& e = s.out.encodings[p.encoding];
    if (p.kind == PaceClass::Again && p.payload.empty()) {
        // As it was, number and all; what comes of it is not learnt.
        if (!callbacks_.resend || !callbacks_.resend(p.ssrc, p.again)) return;
        ++e.repeats;
        e.repeatBytes += p.bytes;
        wireSent_ += p.bytes;
        besideRate_.add(p.bytes, now);
        return;
    }
    const bool repeat = p.kind == PaceClass::Again;
    // (Reports tell by it when a timestamp was; that it had to wait here is not part of it.)
    const Micros of = repeat ? now : p.queuedAt;
    if (!sendOn(s, e, p.ssrc, p.payloadType, p.timestamp, p.marker, p.payload, repeat, probe, of, now)) return;
    besideRate_.add(p.kind == PaceClass::Picture ? kHeaders : p.payload.size() + kHeaders, now);
    if (p.key && p.kind == PaceClass::Picture && e.keyTimestamp != p.timestamp) {
        e.keyTimestamp = p.timestamp;
        e.keyFrom = wire::get16(went_.data() + 2);
    }
    if (repeat) {
        ++e.repeats;
        e.repeatBytes += p.payload.size();
    } else if (p.kind == PaceClass::Repair) {
        ++e.repairs;
    } else if (p.kind == PaceClass::Picture) {
        sent_.keep(went_, now);
        if (!e.fecSsrc) return;
        e.fec.add(withoutNumber(went_, numberExtension_));
        if (p.last) queueRepairs(s, e, p.encoding, p.timestamp, now);
    }
}

bool CallMedia::sendOn(const Stream& s, const Encoding& e, uint32_t ssrc, uint8_t payloadType, uint32_t timestamp,
                       bool marker, ByteView payload, bool repeat, int probe, Micros of, Micros now) {
    const ExtensionIds& ids = s.media.extensions;
    std::vector<RtpExtension> extensions;
    if (ids.mid) extensions.push_back({ids.mid, wire::view(s.media.mid)});
    const uint8_t rid = repeat ? ids.repairedRid : ids.rid;
    if (rid && !e.rid.empty()) extensions.push_back({rid, wire::view(e.rid)});
    std::array<uint8_t, 2> number{};
    if (numberExtension_) {
        wire::put16(number.data(), numbers_.sent(payload.size() + kHeaders, probe, now));
        extensions.push_back({numberExtension_, ByteView(number)});
    }
    if (!rtp_->send(ssrc, payloadType, timestamp, marker, payload, of, extensions)) return false;
    wireSent_ += went_.size();
    sentRate_.add(went_.size(), now);
    return true;
}

// The last packets over again: the other end makes nothing of them, and if one
// of them was lost it has it now.
bool CallMedia::pad(size_t bytes, int probe, Micros now) {
    for (auto& [id, s] : streams_) {
        if (s.media.kind != MediaKind::Video || !sends(s.media.direction)) continue;
        for (Encoding& e : s.out.encodings) {
            if (!e.rtxSsrc) continue;
            const ByteBuffer* const packet = sent_.filling(e.ssrc, bytes, now);
            if (!packet) continue;
            const RtpCodec* const rtx = repeatingCodec(s.media.sendCodecs, static_cast<uint8_t>((*packet)[1] & 0x7F));
            if (!rtx) continue;
            const ByteBuffer payload = repeatPayload(*packet);
            const uint32_t timestamp = wire::get32(packet->data() + 4);
            return sendOn(s, e, e.rtxSsrc, rtx->payloadType, timestamp, false, payload, true, probe, now, now);
        }
    }
    return false;
}

// --- The rate ---

// Shares out what the path carries, and tells the encoders.
void CallMedia::useRate(Micros now) {
    sharedAt_ = now;
    const double loss = bandwidth_.loss();
    std::vector<Stream*> pictures;
    std::vector<SenderNeed> needs;
    std::vector<std::vector<size_t>> orders;
    double sound = 0;
    bool repairs = false;
    for (auto& [id, s] : streams_) {
        if (!s.media.advice || !sends(s.media.direction) || s.out.encodings.empty()) continue;
        SendAdvice& advice = *s.media.advice;
        advice.lossPercent = static_cast<int>(loss * 100 + 0.5);
        if (s.media.kind == MediaKind::Audio) {
            const EncodingSettings wanted = advice.encodings().front();
            int kbps = wanted.mostKbps > 0 ? wanted.mostKbps : kSoundKbps;
            if (bandwidth_.kbps() < 3 * kbps) kbps = std::min(kbps, kLittleSoundKbps);
            advice.kbps[0] = wanted.active ? kbps : 0;
            if (!wanted.active) continue;
            sound += kbps * (loss > kRedLoss && codecNamed(s.media.sendCodecs, "red") ? 2 : 1) + kSoundHeaders;
            continue;
        }
        const std::vector<EncodingSettings> settings = advice.encodings();
        const size_t count = s.out.encodings.size();
        std::vector<size_t> order(count);
        for (size_t i = 0; i < count; ++i) order[i] = i;
        const auto at = [&](size_t i) -> const EncodingSettings& { return settings[std::min(i, settings.size() - 1)]; };
        // The smallest first, in whatever order the page has them.
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return at(a).scaleDown > at(b).scaleDown; });
        SenderNeed need;
        for (size_t place = 0; place < count; ++place) {
            const size_t i = order[place];
            need.encodings.push_back(needOf(at(i), advice.widths[i], advice.heights[i], place, count));
            need.had.push_back(s.out.encodings[i].kbps);
            repairs = repairs || s.out.encodings[i].fecSsrc != 0;
        }
        pictures.push_back(&s);
        needs.push_back(std::move(need));
        orders.push_back(std::move(order));
    }
    const double repair = repairs ? planFec(loss, bandwidth_.lossBurst(), roundTrip()).share : 0;
    // Of what is lost, about as much is sent again.
    const double beside = 1 + repair + std::min(loss, 0.3);
    bandwidth_.setMost(std::max(300.0, mostOf(needs) * beside + sound));
    const double total = bandwidth_.kbps();
    bandwidth_.setUsed(sentRate_.kbps(now).value_or(0) > 0.7 * total);
    pacer_.setRate(total, bandwidth_.full());

    // Sound, repairs, repeats and headers: as planned, or as they turned out,
    // which is far more where pictures are small. Half is for the pictures still.
    const double planned = total - (total - std::min(sound, total / 3)) / beside;
    const double others = std::min(std::max(planned, besideRate_.kbps(now).value_or(0)), std::max(planned, total / 2));
    const std::vector<std::vector<double>> shares = shareOut(total - others, needs);
    for (size_t k = 0; k < pictures.size(); ++k) {
        SendAdvice& advice = *pictures[k]->media.advice;
        for (size_t place = 0; place < shares[k].size(); ++place) {
            const size_t i = orders[k][place];
            Encoding& e = pictures[k]->out.encodings[i];
            const double kbps = shares[k][place];
            if (e.kbps <= 0 && kbps > 0) {
                e.needKey = true;
                advice.keyFrames.fetch_or(1u << i);
            }
            e.kbps = kbps;
            advice.kbps[i] = kbps > 0 ? std::max(static_cast<int>(kbps), 1) : 0;
        }
    }
}

// --- Time ---

void CallMedia::sendFeedback(Micros now) {
    for (const TwccFeedback& f : arrivals_.feedback(ownSsrc_, heardFrom_, now)) {
        ByteBuffer packet = writeRtcp({ReceiverReport{ownSsrc_, {}}});
        wire::addBytes(packet, f.write());
        callbacks_.sendRtcp(packet);
    }
}

void CallMedia::tick(Micros now) {
    rtp_->tick(now);
    if (connected_) {
        sendFeedback(now);
        if (now - sharedAt_ >= kShareEvery) {
            bandwidth_.tick(numbers_.oldestUnheard(), now);
            useRate(now);
        }
        if (numberExtension_)
            for (const ProbePlan& p : bandwidth_.probes(now)) pacer_.probe(p);
        for (auto& [id, s] : streams_) queueTones(s, now);
        pace(now);
    }
    for (auto& [id, s] : streams_) {
        if (!s.media.sink) continue;
        s.media.sink->tick(now);
        if (s.media.sink->wantsKeyFrame(now) && s.in.from && receives(s.media.direction)) {
            ++s.in.keyAsked;
            rtp_->requestKeyFrame(*s.in.from);
        }
    }
    if (now - syncAt_ >= kSyncEvery) playTogether(now);
}

Micros CallMedia::wake() const {
    Micros at = rtp_->wake();
    if (connected_) {
        at = std::min({at, pacer_.wake(), arrivals_.wake()});
        const bool sending = std::any_of(streams_.begin(), streams_.end(), [](const auto& s) { return !s.second.out.encodings.empty(); });
        if (sending) at = std::min(at, sharedAt_ + kShareEvery);
        for (const auto& [id, s] : streams_) at = std::min(at, s.out.tones.wake());
    }
    for (const auto& [id, s] : streams_)
        if (s.media.sink) at = std::min(at, s.media.sink->wake());
    return at;
}

}  // namespace bro::net::rtc
