#include "net/rtc/transport/rtp_session.h"

#include "net/crypto.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kNever = std::numeric_limits<Micros>::max();
constexpr int64_t kSecond = 1'000'000;
constexpr int64_t kNtpToUnix = 2'208'988'800;  // seconds from 1900 to 1970
constexpr int64_t kWindow = 1024;              // packets
constexpr int64_t kNewStream = 3000;
constexpr size_t kMostIn = 64;
constexpr size_t kMostMissing = 256;
constexpr size_t kMostInNack = 128;
constexpr size_t kMostInReport = 8;
constexpr Micros kReorder = 5'000;       // before a gap counts as missing
constexpr Micros kMissingFor = 800'000;  // after which it is too late anyway
constexpr int kMostAsked = 12;

uint64_t& wordOf(std::vector<uint64_t>& seen, int64_t sequence) {
    return seen[static_cast<size_t>((sequence & (kWindow - 1)) / 64)];
}
uint64_t bitOf(int64_t sequence) { return uint64_t{1} << (sequence & 63); }

int64_t unixOf(uint64_t ntp) {
    return (static_cast<int64_t>(ntp >> 32) - kNtpToUnix) * kSecond +
           static_cast<int64_t>((ntp & 0xFFFFFFFFu) * static_cast<uint64_t>(kSecond) >> 32);
}

}  // namespace

RtpSession::RtpSession(RtpSessionConfig config, Callbacks callbacks)
    : config_(std::move(config)), callbacks_(std::move(callbacks)), receiverSsrc_(randomId()) {
    if (config_.cname.empty()) config_.cname = "bro" + std::to_string(randomId());
    if (config_.cname.size() > 64) config_.cname.resize(64);
    config_.reportEvery = std::max<Micros>(config_.reportEvery, 100'000);
}

void RtpSession::expect(uint8_t payloadType, uint32_t clockRate, bool nack) {
    payloads_[payloadType] = {std::max<uint32_t>(clockRate, 1), nack};
}

uint32_t RtpSession::addStream(uint32_t clockRate, uint32_t ssrc) {
    while (ssrc == 0 || out_.contains(ssrc) || in_.contains(ssrc)) ssrc = randomId();
    Out o{};
    o.clockRate = std::max<uint32_t>(clockRate, 1);
    // From the lower half, or a loss at the wrap could mislead SRTP.
    o.sequence = static_cast<uint16_t>(randomId() & 0x7FFF);
    out_.emplace(ssrc, std::move(o));
    return ssrc;
}

void RtpSession::removeStream(uint32_t ssrc, Micros) {
    if (out_.erase(ssrc) == 0) return;
    callbacks_.sendRtcp(writeRtcp({ReceiverReport{ssrc, {}}, SourceDescription{ssrc, config_.cname}, Goodbye{{ssrc}}}));
}

bool RtpSession::send(uint32_t ssrc, uint8_t payloadType, uint32_t timestamp, bool marker, ByteView payload, Micros now,
                      const std::vector<RtpExtension>& extensions) {
    const auto it = out_.find(ssrc);
    if (it == out_.end()) return false;
    Out& o = it->second;
    RtpPacket p;
    p.marker = marker;
    p.payloadType = payloadType;
    p.sequence = o.sequence;
    p.timestamp = timestamp;
    p.ssrc = ssrc;
    p.extensions = extensions;
    p.payload = payload;
    // The number is used up even when the packet does not get away.
    ++o.sequence;
    if (!callbacks_.sendRtp(p.write())) return false;
    o.timestamp = timestamp;
    o.at = now;
    o.sentSince = true;
    ++o.stats.packets;
    o.stats.bytes += payload.size();
    if (reportAt_ == 0) reportAt_ = now + config_.reportEvery / 2;
    return true;
}

uint32_t RtpSession::ourSsrc() const { return out_.empty() ? receiverSsrc_ : out_.begin()->first; }

void RtpSession::requestKeyFrame(uint32_t ssrc) {
    callbacks_.sendRtcp(writeRtcp({ReceiverReport{ourSsrc(), {}}, KeyFrameRequest{ourSsrc(), ssrc}}));
}

// --- Receiving ---

void RtpSession::start(In& in, int64_t sequence) {
    in.first = in.highest = sequence;
    in.received = 0;
    in.expectedBefore = 0;
    in.receivedBefore = 0;
    in.seen.assign(static_cast<size_t>(kWindow) / 64, 0);
    in.missing.clear();
    in.transit.reset();
}

// Whether the packet is one that has not come before.
bool RtpSession::count(In& in, uint32_t ssrc, int64_t sequence, Micros now) {
    if (in.seen.empty() || sequence - in.highest > kNewStream) {
        start(in, sequence);
    } else if (sequence > in.highest) {
        const int64_t from = std::max(in.highest + 1, sequence - kWindow + 1);
        for (int64_t s = from; s <= sequence; ++s) wordOf(in.seen, s) &= ~bitOf(s);
        // One of our own streams come back says nothing about the network.
        if (in.nack && !out_.contains(ssrc))
            for (int64_t s = from; s < sequence && in.missing.size() < kMostMissing; ++s)
                in.missing.emplace(s, Missing{now, now + kReorder});
        in.highest = sequence;
    } else if (in.highest - sequence >= kWindow || (wordOf(in.seen, sequence) & bitOf(sequence))) {
        ++in.stats.repeated;
        return false;
    }
    in.first = std::min(in.first, sequence);
    wordOf(in.seen, sequence) |= bitOf(sequence);
    in.missing.erase(sequence);
    ++in.received;
    return true;
}

void RtpSession::receiveRtp(ByteView packet, Micros now) {
    const auto p = RtpPacket::parse(packet);
    if (!p) return;
    const auto kind = payloads_.find(p->payloadType);
    if (kind == payloads_.end()) return;
    auto it = in_.find(p->ssrc);
    if (it == in_.end()) {
        if (in_.size() >= kMostIn) return;
        it = in_.emplace(p->ssrc, In{}).first;
    }
    In& in = it->second;
    if (in.clockRate != kind->second.clockRate) in.transit.reset();
    in.clockRate = kind->second.clockRate;
    in.nack = kind->second.nack;
    if (!count(in, p->ssrc, in.sequences.take(p->sequence), now)) return;

    const int64_t transit = now / kSecond * in.clockRate + now % kSecond * in.clockRate / kSecond - int64_t{p->timestamp};
    if (in.transit) {
        const auto d = static_cast<int32_t>(static_cast<uint32_t>(transit - *in.transit));
        in.jitter += (std::abs(static_cast<double>(d)) - in.jitter) / 16;
    }
    in.transit = transit;
    in.heardSince = true;
    ++in.stats.packets;
    in.stats.bytes += p->payload.size();
    if (reportAt_ == 0) reportAt_ = now + config_.reportEvery / 2;
    if (callbacks_.packet) callbacks_.packet(*p, now);
}

void RtpSession::receiveRtcp(ByteView packet, Micros now) {
    const auto items = parseRtcp(packet);
    if (!items) return;
    for (const RtcpItem& item : *items) {
        if (const auto* const sr = std::get_if<SenderReport>(&item)) {
            if (const auto it = in_.find(sr->ssrc); it != in_.end()) {
                it->second.reportNtp = sr->ntp;
                it->second.reportTimestamp = sr->timestamp;
                it->second.reportAt = now;
                RtpReceiveStats& stats = it->second.stats;
                ++stats.reports;
                stats.sentPackets = sr->packets;
                stats.sentBytes = sr->octets;
                stats.reportedAt = unixOf(sr->ntp);
            }
            for (const ReportBlock& b : sr->blocks) take(b, now);
        } else if (const auto* const rr = std::get_if<ReceiverReport>(&item)) {
            for (const ReportBlock& b : rr->blocks) take(b, now);
        } else if (const auto* const nack = std::get_if<Nack>(&item)) {
            if (!callbacks_.resend || !out_.contains(nack->media)) continue;
            for (const uint16_t sequence : nack->sequences) {
                if (!callbacks_.resend(nack->media, sequence)) continue;
                if (const auto it = out_.find(nack->media); it != out_.end()) ++it->second.stats.resent;
            }
        } else if (const auto* const request = std::get_if<KeyFrameRequest>(&item)) {
            if (callbacks_.keyFrame && out_.contains(request->media)) callbacks_.keyFrame(request->media);
        } else if (const auto* const time = std::get_if<ReceiverTime>(&item)) {
            if (asked_.size() < kMostInReport || asked_.contains(time->ssrc))
                asked_.insert_or_assign(time->ssrc, Asked{static_cast<uint32_t>(time->ntp >> 16), now});
        } else if (const auto* const answer = std::get_if<ReceiverTimeAnswer>(&item)) {
            take(*answer, now);
        } else if (const auto* const bye = std::get_if<Goodbye>(&item)) {
            for (const uint32_t ssrc : bye->ssrcs)
                if (in_.erase(ssrc) != 0 && callbacks_.goodbye) callbacks_.goodbye(ssrc);
        }
    }
}

// What the peer says of a stream of ours.
void RtpSession::take(const ReportBlock& b, Micros now) {
    const auto it = out_.find(b.ssrc);
    if (it == out_.end()) return;
    Out& o = it->second;
    o.stats.fractionLost = static_cast<float>(b.fractionLost) / 256;
    o.stats.lost = b.lost;
    o.stats.jitter = int64_t{b.jitter} * kSecond / o.clockRate;
    const auto rtt = roundTrip(b.lastReport, b.sinceReport, now);
    if (!rtt) return;
    o.stats.rtt = *rtt;
    rtt_ = (rtt_ * 7 + *rtt) / 8;
}

// The same for an end that need not send anything itself.
void RtpSession::take(const ReceiverTimeAnswer& a, Micros now) {
    if (a.to != receiverSsrc_ && !out_.contains(a.to)) return;
    const auto rtt = roundTrip(a.last, a.since, now);
    if (!rtt) return;
    for (auto& [ssrc, in] : in_) {
        in.stats.rtt = *rtt;
        in.stats.rttInAll += *rtt;
        ++in.stats.rtts;
    }
    rtt_ = (rtt_ * 7 + *rtt) / 8;
}

std::optional<Micros> RtpSession::roundTrip(uint32_t last, uint32_t since, Micros now) const {
    if (last == 0) return std::nullopt;
    const auto there = static_cast<uint32_t>(ntp(now) >> 16) - last - since;
    if (there > 10u << 16) return std::nullopt;  // clocks and packets that make no sense
    return std::max<Micros>(int64_t{there} * kSecond >> 16, 1);
}

// --- Asking and reporting ---

void RtpSession::repeated(uint32_t ssrc, uint16_t sequence, Micros now) {
    const auto it = in_.find(ssrc);
    if (it == in_.end() || it->second.seen.empty()) return;
    const auto m = it->second.missing.find(it->second.sequences.peek(sequence));
    if (m == it->second.missing.end() || m->second.asked == 0) return;
    // Asked for more than once, it does not say which time it answers. But two
    // askings in vain are rare, unless the way is longer than was thought.
    if (m->second.asked == 1) rtt_ = std::max<Micros>((rtt_ * 3 + now - m->second.askedAt) / 4, 1'000);
    else if (m->second.asked > 2) rtt_ = std::min<Micros>(rtt_ * 9 / 8, kSecond);
}

void RtpSession::ask(Micros now) {
    for (auto& [ssrc, in] : in_) {
        Nack nack{ourSsrc(), ssrc, {}};
        for (auto m = in.missing.begin(); m != in.missing.end();) {
            Missing& missing = m->second;
            if (now - missing.since > kMissingFor || missing.asked >= kMostAsked || in.highest - m->first >= kWindow) {
                m = in.missing.erase(m);
                continue;
            }
            if (now >= missing.askAt && nack.sequences.size() < kMostInNack) {
                nack.sequences.push_back(static_cast<uint16_t>(m->first));
                if (missing.asked++ == 0) missing.askedAt = now;
                missing.askAt = now + std::max<Micros>(rtt_ * 3 / 2, 20'000);
            }
            ++m;
        }
        if (nack.sequences.empty()) continue;
        in.stats.nacked += nack.sequences.size();
        callbacks_.sendRtcp(writeRtcp({ReceiverReport{nack.sender, {}}, std::move(nack)}));
    }
}

uint64_t RtpSession::ntp(Micros now) const {
    const int64_t wall = std::max<int64_t>(config_.unixMicrosAtZero + now, 0);
    const auto seconds = static_cast<uint64_t>(wall / kSecond + kNtpToUnix);
    const auto part = static_cast<uint64_t>(wall % kSecond);
    return seconds << 32 | (part << 32) / static_cast<uint64_t>(kSecond);
}

std::vector<ReportBlock> RtpSession::blocks(Micros now) {
    std::vector<ReportBlock> all;
    // Beginning with another each time, so that all get their turn.
    std::vector<uint32_t> heard;
    for (const auto& [ssrc, in] : in_)
        if (in.heardSince) heard.push_back(ssrc);
    for (size_t i = 0; i < std::min(heard.size(), kMostInReport); ++i) {
        const uint32_t ssrc = heard[(turn_ + i) % heard.size()];
        In& in = in_.at(ssrc);
        in.heardSince = false;
        const int64_t expected = in.highest - in.first + 1;
        const int64_t expectedNow = expected - in.expectedBefore;
        const int64_t receivedNow = static_cast<int64_t>(in.received - in.receivedBefore);
        in.expectedBefore = expected;
        in.receivedBefore = in.received;
        ReportBlock b;
        b.ssrc = ssrc;
        if (expectedNow > 0 && expectedNow > receivedNow)
            b.fractionLost = static_cast<uint8_t>(std::min<int64_t>((expectedNow - receivedNow) * 256 / expectedNow, 255));
        const int64_t lost = expected - static_cast<int64_t>(in.received);
        b.lost = static_cast<int32_t>(std::clamp<int64_t>(lost, -0x800000, 0x7FFFFF));
        b.highest = static_cast<uint32_t>(in.highest);
        b.jitter = static_cast<uint32_t>(in.jitter);
        if (in.reportAt != 0) {
            b.lastReport = static_cast<uint32_t>(in.reportNtp >> 16);
            b.sinceReport = static_cast<uint32_t>((now - in.reportAt) * 65536 / kSecond);
        }
        all.push_back(b);
    }
    return all;
}

void RtpSession::report(Micros now) {
    std::vector<uint32_t> sending;
    for (const auto& [ssrc, o] : out_)
        if (o.sentSince) sending.push_back(ssrc);
    std::vector<ReportBlock> heard = blocks(now);
    if (sending.empty() && heard.empty()) return;
    const bool receives = !heard.empty();
    std::vector<RtcpItem> items;
    for (size_t i = 0; i < std::min(sending.size(), kMostInReport); ++i) {
        const uint32_t ssrc = sending[(turn_ + i) % sending.size()];
        Out& o = out_.at(ssrc);
        o.sentSince = false;
        SenderReport r;
        r.ssrc = ssrc;
        r.ntp = ntp(now);
        r.timestamp = o.timestamp + static_cast<uint32_t>((now - o.at) * o.clockRate / kSecond);
        r.packets = static_cast<uint32_t>(o.stats.packets);
        r.octets = static_cast<uint32_t>(o.stats.bytes);
        r.blocks = std::exchange(heard, {});
        items.push_back(std::move(r));
    }
    const size_t reports = items.size();
    if (reports == 0) {
        items.push_back(ReceiverReport{ourSsrc(), std::move(heard)});
        items.push_back(SourceDescription{ourSsrc(), config_.cname});
    }
    for (size_t i = 0; i < reports; ++i) {
        const uint32_t ssrc = std::get<SenderReport>(items[i]).ssrc;
        items.push_back(SourceDescription{ssrc, config_.cname});
    }
    if (receives) items.push_back(ReceiverTime{ourSsrc(), ntp(now)});
    for (const auto& [to, asked] : std::exchange(asked_, {}))
        items.push_back(ReceiverTimeAnswer{ourSsrc(), to, asked.last, static_cast<uint32_t>((now - asked.at) * 65536 / kSecond)});
    turn_ += static_cast<uint32_t>(kMostInReport);
    callbacks_.sendRtcp(writeRtcp(items));
}

void RtpSession::tick(Micros now) {
    ask(now);
    if (reportAt_ == 0 || now < reportAt_) return;
    // Spread out, so that those of many ends do not fall together.
    reportAt_ = now + config_.reportEvery / 2 + static_cast<Micros>(randomId() % config_.reportEvery);
    report(now);
}

Micros RtpSession::wake() const {
    Micros at = reportAt_ == 0 ? kNever : reportAt_;
    for (const auto& [ssrc, in] : in_)
        for (const auto& [sequence, missing] : in.missing) at = std::min(at, missing.askAt);
    return at;
}

std::optional<RtpSendStats> RtpSession::sendStats(uint32_t ssrc) const {
    const auto it = out_.find(ssrc);
    if (it == out_.end()) return std::nullopt;
    return it->second.stats;
}

std::optional<RtpReceiveStats> RtpSession::receiveStats(uint32_t ssrc) const {
    const auto it = in_.find(ssrc);
    if (it == in_.end()) return std::nullopt;
    const In& in = it->second;
    RtpReceiveStats s = in.stats;
    s.lost = in.highest - in.first + 1 - static_cast<int64_t>(in.received);
    s.jitter = static_cast<Micros>(in.jitter * static_cast<double>(kSecond) / in.clockRate);
    return s;
}

std::optional<int64_t> RtpSession::capturedAt(uint32_t ssrc, uint32_t timestamp) const {
    const auto it = in_.find(ssrc);
    if (it == in_.end() || it->second.reportAt == 0) return std::nullopt;
    const In& in = it->second;
    const auto ticks = static_cast<int32_t>(timestamp - in.reportTimestamp);
    return unixOf(in.reportNtp) + int64_t{ticks} * kSecond / in.clockRate;
}

}  // namespace bro::net::rtc
