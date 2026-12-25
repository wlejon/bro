// What arrives: repeats and repairs turned back into the packets they stand
// for, and each packet given to the sink of its stream.

#include "net/rtc/media/call_media.h"

#include <algorithm>
#include <cstdlib>
#include <iterator>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr size_t kSounds = 128;  // numbers remembered
constexpr Micros kReportedAtLeast = 100'000;

/// The first source of the group in which `ssrc` stands behind it.
std::optional<uint32_t> companionOf(const LinkMedia& m, const char* semantics, uint32_t ssrc) {
    for (const SsrcGroup& g : m.remoteSsrcGroups)
        if (g.semantics == semantics && g.ssrcs.size() > 1 && std::find(g.ssrcs.begin() + 1, g.ssrcs.end(), ssrc) != g.ssrcs.end())
            return g.ssrcs.front();
    return std::nullopt;
}

}  // namespace

void CallMedia::receiveRtp(ByteView packet, Micros now) {
    if (numberExtension_) {
        if (const auto p = RtpPacket::parse(packet)) {
            heardFrom_ = p->ssrc;
            if (const auto number = p->extension(numberExtension_); number && number->size() >= 2)
                arrivals_.received(wire::get16(number->data()), now);
        }
    }
    take(packet, now);
}

// One packet of a stream, whether it came by itself or was made here.
void CallMedia::take(ByteView packet, Micros now) {
    const ByteView outer = std::exchange(current_, packet);
    rtp_->receiveRtp(packet, now);
    current_ = outer;
}

CallMedia::Stream* CallMedia::streamOf(const RtpPacket& p) {
    // Its name says it best, then its source; last, that only one would take it.
    for (auto& [id, s] : streams_) {
        if (!s.media.extensions.mid) continue;
        const auto mid = p.extension(s.media.extensions.mid);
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
        const std::vector<SsrcInfo>& known = s.media.remoteSsrcs;
        if (std::none_of(known.begin(), known.end(), [&](const SsrcInfo& i) { return i.ssrc == p.ssrc; })) continue;
        bySource_[p.ssrc] = id;
        return &s;
    }
    Stream* only = nullptr;
    for (auto& [id, s] : streams_) {
        if (!receives(s.media.direction) || !codecOfType(s.media.receiveCodecs, p.payloadType)) continue;
        if (only) return nullptr;
        only = &s;
    }
    return only;
}

void CallMedia::received(const RtpPacket& p, Micros now) {
    Stream* const s = streamOf(p);
    if (!s || !s->media.sink || !receives(s->media.direction)) return;
    const RtpCodec* const codec = codecOfType(s->media.receiveCodecs, p.payloadType);
    if (!codec) return;
    In& in = s->in;

    if (codec->isNamed("rtx")) {
        const std::optional<uint32_t> of = companionOf(s->media, "FID", p.ssrc);
        const auto type = codec->repeats();
        if ((!of && !in.from) || !type) return;
        in.repeats = p.ssrc;
        ++in.repeated;
        in.repeatedBytes += p.payload.size();
        const ExtensionIds& ids = s->media.extensions;
        const uint32_t source = of ? *of : *in.from;
        if (const auto packet = unrepeat(p, source, *type, ids.repairedRid, ids.rid)) {
            rtp_->repeated(source, wire::get16(p.payload.data()), now);
            take(*packet, now);
        }
        return;
    }
    const bool repairs = codecNamed(s->media.receiveCodecs, "flexfec-03") != nullptr;
    if (codec->isNamed("flexfec-03")) {
        const std::optional<uint32_t> of = companionOf(s->media, "FEC-FR", p.ssrc);
        if (!of && !in.from) return;
        if (!in.fec) in.fec = std::make_unique<FecUser>(of ? *of : *in.from);
        in.fec->repair(p.payload);
        giveRepaired(*s, now);
        return;
    }
    if (s->media.kind == MediaKind::Audio) {
        in.from = p.ssrc;
        soundCame(*s, *codec, p, now);
        return;
    }
    if (isHelperCodec(*codec)) return;

    if (repairs && (!in.fec || in.from != p.ssrc)) in.fec = std::make_unique<FecUser>(p.ssrc);
    in.from = p.ssrc;
    in.codec = codec->name;
    if (in.fec) in.fec->packet(withoutNumber(current_, numberExtension_), p.sequence);
    const uint8_t id = s->media.extensions.dependency;
    if (const auto dependencies = id ? p.extension(id) : std::nullopt) {
        RtpPacket described = p;
        described.dependencies = *dependencies;
        s->media.sink->packet(*codec, described, now);
    } else {
        s->media.sink->packet(*codec, p, now);
    }
    if (in.fec) giveRepaired(*s, now);
}

void CallMedia::giveRepaired(Stream& s, Micros now) {
    for (const ByteBuffer& packet : s.in.fec->recovered()) {
        ++s.in.repaired;
        take(packet, now);
    }
}

void CallMedia::soundCame(Stream& s, const RtpCodec& codec, const RtpPacket& p, Micros now) {
    if (!codec.isNamed("red")) {
        if (!isHelperCodec(codec)) giveSound(s, codec, p, now);
        return;
    }
    const auto blocks = readRed(p.payload);
    if (!blocks) return;
    for (size_t i = 0; i < blocks->size(); ++i) {
        const RedBlock& b = (*blocks)[i];
        const RtpCodec* const inner = codecOfType(s.media.receiveCodecs, b.payloadType);
        if (!inner || isHelperCodec(*inner) || b.data.empty()) continue;
        RtpPacket one = p;
        const size_t back = blocks->size() - 1 - i;
        one.sequence = static_cast<uint16_t>(p.sequence - back);
        one.timestamp = p.timestamp - b.before;
        one.payloadType = b.payloadType;
        one.payload = b.data;
        if (back != 0) one.marker = false;
        giveSound(s, *inner, one, now);
    }
}

// Each once, however many packets it was in.
void CallMedia::giveSound(Stream& s, const RtpCodec& codec, const RtpPacket& p, Micros now) {
    In& in = s.in;
    const int64_t number = in.soundNumbers.take(p.sequence);
    if (!in.sounds.empty() && std::abs(number - *in.sounds.rbegin()) > 4 * static_cast<int64_t>(kSounds)) in.sounds.clear();
    if (!in.sounds.empty() && in.sounds.size() >= kSounds && number < *in.sounds.begin()) return;
    if (!in.sounds.insert(number).second) return;
    if (in.sounds.size() > kSounds) in.sounds.erase(in.sounds.begin());
    in.codec = codec.name;
    s.media.sink->packet(codec, p, now);
}

void CallMedia::playTogether(Micros now) {
    syncAt_ = now;
    std::vector<AvSync::Stream> all;
    for (const auto& [id, s] : streams_) {
        if (!s.media.sink || !s.in.from || !receives(s.media.direction)) continue;
        const auto timing = s.media.sink->timing();
        if (!timing) continue;
        const auto captured = rtp_->capturedAt(*s.in.from, timing->timestamp);
        if (!captured) continue;
        AvSync::Stream one;
        one.id = id;
        for (const SsrcInfo& i : s.media.remoteSsrcs)
            if (i.ssrc == *s.in.from) one.source = i.cname;
        one.after = timing->at - *captured;
        all.push_back(std::move(one));
    }
    for (const auto& [id, extra] : sync_.settle(all))
        if (const auto s = streams_.find(id); s != streams_.end()) s->second.media.sink->waitLonger(extra);
}

// --- What the other end says ---

void CallMedia::receiveRtcp(ByteView packet, Micros now) {
    rtp_->receiveRtcp(packet, now);
    bool any = false;
    for (const TwccFeedback& f : TwccFeedback::parse(packet)) {
        const std::vector<PacketResult> results = numbers_.heard(f, now);
        bandwidth_.feedback(results, numbers_.rtt(), now);
        any = true;
    }
    if (!any) reportCame(packet, now);
    if (any && connected_) {
        useRate(now);
        pace(now);
    }
}

// For a peer that does not say when each packet came.
void CallMedia::reportCame(ByteView packet, Micros now) {
    const auto items = parseRtcp(packet);
    if (!items) return;
    double lost = -1;
    Micros rtt = 0;
    const auto look = [&](const std::vector<ReportBlock>& blocks) {
        for (const ReportBlock& b : blocks) {
            Encoding* e = nullptr;
            const Stream* const s = streamBySsrc(b.ssrc, &e);
            if (!s) continue;
            lost = std::max(lost, b.fractionLost / 256.0);
            if (const auto stats = rtp_->sendStats(b.ssrc)) rtt = std::max(rtt, stats->rtt);
        }
    };
    for (const RtcpItem& item : *items) {
        if (const auto* const sr = std::get_if<SenderReport>(&item)) look(sr->blocks);
        else if (const auto* const rr = std::get_if<ReceiverReport>(&item)) look(rr->blocks);
    }
    if (lost < 0) return;
    const Micros time = now - reportedAt_;
    if (reportedAt_ != 0 && time < kReportedAtLeast) return;
    if (reportedAt_ != 0) {
        const double sent = static_cast<double>(wireSent_ - reportedBytes_) * 8000.0 / static_cast<double>(time);
        bandwidth_.report(lost, rtt, sent);
        if (connected_) useRate(now);
    }
    reportedAt_ = now;
    reportedBytes_ = wireSent_;
}

}  // namespace bro::net::rtc
