#include "net/link.h"

#include <algorithm>
#include <cstring>

namespace bro::net {

namespace {

constexpr size_t kHeader = 9;  // type, the peer's id, the number's low half
constexpr size_t kBody = kMaxDatagram - kHeader - PacketCipher::kTag;

constexpr uint64_t kWindow = 4u << 20;             // reliable bytes a peer may have on the way
constexpr size_t kMostHeld = 64u << 20;            // reliable bytes waiting here
constexpr size_t kMostUnreliable = 4u << 20;       // unreliable bytes waiting here
constexpr size_t kMostInbox = 4096;                // unreliable messages nobody took
constexpr size_t kMostPartial = 32;
constexpr size_t kMostRanges = 64;
constexpr size_t kAckRanges = 16;

constexpr Micros kMillisecond = 1'000;
constexpr Micros kFlushAfter = kMillisecond;       // for more to share the packet
constexpr Micros kAckAfter = 5 * kMillisecond;
constexpr Micros kKeepAlive = 1'000 * kMillisecond;
constexpr Micros kTimeout = 10'000 * kMillisecond;
constexpr Micros kLinger = 500 * kMillisecond;     // for what was sent before close()
constexpr Micros kRemember = 3'000 * kMillisecond; // a closed link, to say so again
constexpr Micros kStale = 1'000 * kMillisecond;    // an unreliable message nobody wants any more

enum Frame : uint8_t { kPing, kAck, kGrant, kClose, kStream, kWhole, kPart };  // | channel << 4

size_t varintSize(uint64_t v) {
    size_t n = 1;
    while (v >>= 7) ++n;
    return n;
}

}  // namespace

// --- Reading and writing ---

class Link::Writer {
public:
    Writer(uint8_t* at, size_t size) : start_(at), at_(at), end_(at + size) {}
    size_t left() const { return static_cast<size_t>(end_ - at_); }
    size_t size() const { return static_cast<size_t>(at_ - start_); }
    void byte(uint8_t b) { *at_++ = b; }
    void varint(uint64_t v) {
        for (; v >= 0x80; v >>= 7) *at_++ = static_cast<uint8_t>(v) | 0x80;
        *at_++ = static_cast<uint8_t>(v);
    }
    void bytes(const uint8_t* data, size_t n) {
        if (n) std::memcpy(at_, data, n);
        at_ += n;
    }

private:
    uint8_t *start_, *at_, *end_;
};

class Link::Reader {
public:
    explicit Reader(std::span<const uint8_t> data) : at_(data.data()), end_(data.data() + data.size()) {}
    bool done() const { return at_ == end_; }
    bool bad() const { return bad_; }
    uint8_t byte() { return at_ < end_ ? *at_++ : (bad_ = true, uint8_t{0}); }
    uint64_t varint() {
        uint64_t v = 0;
        for (int shift = 0; shift < 63; shift += 7) {
            const uint8_t b = byte();
            v |= static_cast<uint64_t>(b & 0x7F) << shift;
            if (!(b & 0x80)) return v;
        }
        bad_ = true;
        return 0;
    }
    std::span<const uint8_t> bytes(uint64_t n) {
        if (n > static_cast<uint64_t>(end_ - at_)) {
            bad_ = true;
            return {};
        }
        const std::span<const uint8_t> out(at_, static_cast<size_t>(n));
        at_ += n;
        return out;
    }

private:
    const uint8_t *at_, *end_;
    bool bad_ = false;
};

// --- Ranges ---

void RangeSet::add(uint64_t from, uint64_t to) {
    if (from >= to) return;
    auto it = ranges_.upper_bound(from);
    if (it != ranges_.begin() && std::prev(it)->second >= from) {
        --it;
        from = it->first;
    }
    while (it != ranges_.end() && it->first <= to) {
        to = std::max(to, it->second);
        it = ranges_.erase(it);
    }
    ranges_.emplace_hint(it, from, to);
}

bool RangeSet::contains(uint64_t from, uint64_t to) const {
    auto it = ranges_.upper_bound(from);
    return it != ranges_.begin() && std::prev(it)->second >= to;
}

void RangeSet::dropBelow(uint64_t limit) {
    while (!ranges_.empty() && ranges_.begin()->first < limit) {
        const uint64_t to = ranges_.begin()->second;
        ranges_.erase(ranges_.begin());
        if (to > limit) ranges_.emplace(limit, to);
    }
}

void Link::Rate::add(size_t n, Micros now) {
    if (since == 0) since = now;
    bytes += n;
    if (now - since >= 500 * kMillisecond) {
        value = static_cast<double>(bytes) * 1e6 / static_cast<double>(now - since);
        bytes = 0;
        since = now;
    }
}

double Link::Rate::at(Micros now) const { return now - since > 2'000 * kMillisecond ? 0 : value; }

// --- The app's side ---

Link::Link(const SessionKeys& keys, bool server, uint32_t peerId, Micros rtt, Micros now)
    : seal_(server ? keys.toClient : keys.toServer, true),
      open_(server ? keys.toServer : keys.toClient, false),
      peerId_(peerId),
      streamLimit_(kWindow),
      congestion_(rtt),
      lastEliciting_(now),
      lastHeard_(now),
      grant_(kWindow),
      rtt_(std::max<Micros>(rtt, 1)),
      rttVar_(rtt_ / 2),
      latestRtt_(rtt_),
      minRtt_(rtt_) {
    // The server takes the client as connected when it hears from it.
    if (!server) probes_ = 1;
    wake_ = now;
}

bool Link::send(std::span<const uint8_t> data, const SendOptions& options, Micros now) {
    if (state_ != State::Open || options.channel < 0 || options.channel >= kNetLaneCount) return false;
    if (options.reliable) {
        if (data.size() > kMaxReliable || streamHeld_ + data.size() > kMostHeld) return false;
        OutStream& s = out_[options.channel];
        const size_t before = s.bytes.size();
        for (uint64_t v = data.size();; v >>= 7) {
            s.bytes.push_back(static_cast<uint8_t>(v & 0x7F) | (v >= 0x80 ? 0x80 : 0));
            if (v < 0x80) break;
        }
        s.bytes.insert(s.bytes.end(), data.begin(), data.end());
        streamWaiting_ += s.bytes.size() - before;
        streamHeld_ += s.bytes.size() - before;
    } else {
        if (data.size() > kMaxUnreliable) return false;
        auto& queue = options.nodelay ? urgent_ : unreliable_;
        // The newest is worth the most.
        while (!unreliable_.empty() && unreliableBytes_ + data.size() > kMostUnreliable) {
            unreliableBytes_ -= unreliable_.front().data.size() - unreliable_.front().sent;
            unreliable_.pop_front();
        }
        if (!options.nodelay) unreliableBytes_ += data.size();
        queue.push_back({nextMessage_++, static_cast<uint8_t>(options.channel), {data.begin(), data.end()}, 0, now});
    }
    if (options.nodelay) flushAt_ = now;
    else if (flushAt_ == 0) flushAt_ = now + kFlushAfter;
    wake_ = std::min(wake_, flushAt_);
    return true;
}

std::optional<LinkMessage> Link::receive() {
    if (inbox_.empty() || closedHere_ || state_ == State::Closing) return std::nullopt;
    Arrived a = std::move(inbox_.front());
    inbox_.pop_front();
    if (a.reliable) {
        inboxReliable_ -= a.message.data.size();
        considerGrant();
    } else {
        --inboxUnreliable_;
    }
    return std::move(a.message);
}

void Link::close(int reason, Micros now) {
    if (state_ != State::Open) return;
    reason_ = reason;
    if (streamHeld_ == 0) return becomeClosed(reason, true, 3, now);
    state_ = State::Closing;
    closeBy_ = now + kLinger;
    wake_ = now;
}

void Link::becomeClosed(int reason, bool here, int goodbyes, Micros now) {
    state_ = State::Closed;
    reason_ = reason;
    closedHere_ = here;
    goodbyes_ = goodbyes;
    goodbyeAt_ = now;
    forgetAt_ = goodbyes ? now + kRemember : now;
    wake_ = now;
}

void Link::fail(int reason, Micros now) {
    // Closing already: it ends as the app asked.
    if (state_ == State::Closing) becomeClosed(reason_, true, 1, now);
    else if (state_ == State::Open) becomeClosed(reason, false, 1, now);
}

LinkStats Link::stats(Micros now) const {
    return {static_cast<float>(rtt_) / 1000, static_cast<float>(rttVar_) / 1000, lossRate_,
            static_cast<float>(sentRate_.at(now)), static_cast<float>(receivedRate_.at(now))};
}

// --- Arriving ---

bool Link::arrived(std::span<uint8_t> datagram, Micros now) {
    if (datagram.size() < kHeader + PacketCipher::kTag) return false;
    // The number whose low half this is, nearest to the one expected.
    uint32_t low = 0;
    std::memcpy(&low, datagram.data() + 5, 4);
    const uint64_t expected = seen_.ranges().empty() ? seenBelow_ : seen_.ranges().rbegin()->second;
    uint64_t number = (expected & ~uint64_t{0xFFFFFFFF}) | low;
    if (number + 0x80000000u < expected) number += uint64_t{1} << 32;
    else if (number > expected + 0x80000000u && number >= uint64_t{1} << 32) number -= uint64_t{1} << 32;
    if (number < seenBelow_ || seen_.contains(number, number + 1)) return false;

    const std::span<uint8_t> body = datagram.subspan(kHeader, datagram.size() - kHeader - PacketCipher::kTag);
    if (!open_.open(number, datagram.first(kHeader), body, datagram.data() + kHeader + body.size())) return false;

    heard_ = true;
    lastHeard_ = now;
    wake_ = now;
    if (state_ == State::Closed) {
        if (closedHere_ && goodbyes_ == 0 && now >= goodbyeAt_) goodbyes_ = 1;
        return true;
    }
    receivedRate_.add(datagram.size(), now);
    seen_.add(number, number + 1);
    if (seen_.ranges().size() > kMostRanges) {
        seenBelow_ = std::next(seen_.ranges().begin())->first;
        seen_.dropBelow(seenBelow_);
    }
    if (number >= expected) largestAt_ = now;

    bool eliciting = false, good = true;
    Reader in(body);
    while (good && !in.done() && state_ != State::Closed) {
        const uint8_t frame = in.byte();
        const int channel = frame >> 4;
        if ((frame & 15) != kAck) eliciting = true;
        switch (frame & 15) {
            case kPing: break;
            case kAck: good = readAck(in, now); break;
            case kGrant: streamLimit_ = std::max(streamLimit_, in.varint()); break;
            case kClose: {
                const int reason = static_cast<int>(static_cast<uint32_t>(in.varint()));
                if (in.bad()) break;
                if (state_ == State::Closing) becomeClosed(reason_, true, 0, now);
                else becomeClosed(reason, false, 0, now);
                return true;
            }
            case kStream: good = channel < kNetLaneCount && readStream(channel, in); break;
            case kWhole: {
                const auto bytes = in.bytes(in.varint());
                good = channel < kNetLaneCount;
                if (good && !in.bad()) deliver(channel, {bytes.begin(), bytes.end()}, false);
                break;
            }
            case kPart: good = channel < kNetLaneCount && readPart(channel, in, now); break;
            default: good = false; break;
        }
        good = good && !in.bad();
    }
    if (!good) {
        fail(kReasonProtocol, now);
        return true;
    }
    if (eliciting) {
        ++unacked_;
        // At once for every second one, and for one out of its place: the
        // sender finds out about a loss from it.
        if (unacked_ >= 2 || number != expected) ackNow_ = true;
        else ackAt_ = now + kAckAfter;
    }
    considerGrant();
    return true;
}

void Link::deliver(int channel, std::vector<uint8_t> data, bool reliable) {
    if (state_ == State::Closing) return;
    if (reliable) inboxReliable_ += data.size();
    else if (inboxUnreliable_ >= kMostInbox) return;
    else ++inboxUnreliable_;
    inbox_.push_back({{channel, std::move(data)}, reliable});
}

bool Link::readStream(int channel, Reader& in) {
    InStream& s = in_[channel];
    const uint64_t offset = in.varint();
    std::span<const uint8_t> bytes = in.bytes(in.varint());
    if (in.bad()) return false;
    const uint64_t end = offset + bytes.size();
    if (end > s.highest) {
        streamSeen_ += end - s.highest;
        s.highest = end;
        if (streamSeen_ > grant_) return false;
    }
    if (end <= s.next) return true;
    if (offset > s.next) {
        auto& early = s.early[offset];
        if (early.size() < bytes.size()) {
            s.earlyBytes += bytes.size() - early.size();
            early.assign(bytes.begin(), bytes.end());
        }
        return s.earlyBytes <= 2 * kWindow;
    }
    if (!takeIn(channel, bytes.subspan(static_cast<size_t>(s.next - offset)))) return false;
    while (!s.early.empty() && s.early.begin()->first <= s.next) {
        const auto node = s.early.extract(s.early.begin());
        s.earlyBytes -= node.mapped().size();
        const uint64_t skip = s.next - node.key();
        if (skip < node.mapped().size() &&
            !takeIn(channel, std::span<const uint8_t>(node.mapped()).subspan(static_cast<size_t>(skip))))
            return false;
    }
    return true;
}

// The stream's next bytes: each message behind its length.
bool Link::takeIn(int channel, std::span<const uint8_t> bytes) {
    InStream& s = in_[channel];
    s.next += bytes.size();
    streamTaken_ += bytes.size();
    while (!bytes.empty() || (s.inMessage && s.messageSize == 0)) {
        if (!s.inMessage) {
            const uint8_t b = bytes[0];
            bytes = bytes.subspan(1);
            s.length.push_back(b);
            if (b & 0x80) {
                if (s.length.size() >= 4) return false;
                continue;
            }
            s.messageSize = 0;
            for (size_t i = s.length.size(); i-- > 0;) s.messageSize = s.messageSize << 7 | (s.length[i] & 0x7F);
            s.length.clear();
            if (s.messageSize > kMaxReliable) return false;
            s.inMessage = true;
        }
        const size_t n = std::min(bytes.size(), s.messageSize - s.message.size());
        s.message.insert(s.message.end(), bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(n));
        bytes = bytes.subspan(n);
        if (s.message.size() == s.messageSize) {
            deliver(channel, std::move(s.message), true);
            s.message = {};
            s.inMessage = false;
        }
    }
    return true;
}

// Room for the peer to send into: what has been taken in is replaced, but not
// while whole messages wait for the app.
void Link::considerGrant() {
    const uint64_t room = kWindow - std::min<uint64_t>(kWindow, inboxReliable_);
    if (streamTaken_ + room >= grant_ + kWindow / 4) {
        grantNow_ = true;
        wake_ = 0;
    }
}

bool Link::readPart(int channel, Reader& in, Micros now) {
    const uint64_t id = in.varint(), total = in.varint(), offset = in.varint();
    const auto bytes = in.bytes(in.varint());
    if (in.bad() || total > kMaxUnreliable || offset + bytes.size() > total) return false;
    if (partial_.size() >= kMostPartial && !partial_.count(id)) partial_.erase(partial_.begin());
    Partial& p = partial_[id];
    if (p.data.empty()) p.data.resize(static_cast<size_t>(total));
    if (p.data.size() != total) return false;
    p.at = now;
    std::copy(bytes.begin(), bytes.end(), p.data.begin() + static_cast<std::ptrdiff_t>(offset));
    p.have += bytes.size();
    if (p.have >= total) {
        deliver(channel, std::move(p.data), false);
        partial_.erase(id);
    }
    return true;
}

// --- Acknowledgements and loss ---

bool Link::readAck(Reader& in, Micros now) {
    const uint64_t largest = in.varint();
    const Micros delay = static_cast<Micros>(std::min<uint64_t>(in.varint(), 1'000'000));
    const uint64_t more = in.varint();
    if (in.bad() || largest >= nextNumber_ || more > kMostRanges) return false;
    std::pair<uint64_t, uint64_t> ranges[kMostRanges + 1];  // [from, to], newest first
    uint64_t to = largest;
    for (uint64_t i = 0; i <= more; ++i) {
        if (i > 0) {
            const uint64_t gap = in.varint() + 2;
            if (gap > ranges[i - 1].first) return false;
            to = ranges[i - 1].first - gap;
        }
        const uint64_t length = in.varint();
        if (in.bad() || length > to) return false;
        ranges[i] = {to - length, to};
    }

    Micros sample = 0;
    bool progress = false;
    for (uint64_t i = more + 1; i-- > 0;) {
        for (uint64_t n = std::max(ranges[i].first, firstPacket_); n <= ranges[i].second; ++n) {
            Packet& p = packets_[static_cast<size_t>(n - firstPacket_)];
            if (p.state == Packet::State::Acked) continue;
            if (p.state == Packet::State::InFlight) {
                inFlight_ -= p.size;
                if (n == largest) sample = std::max<Micros>(now - p.at, 1);
            } else {
                reordering_ = true;  // it was late, not lost: give the next ones longer
            }
            p.state = Packet::State::Acked;
            progress = true;
            lossRate_ -= lossRate_ / 128;
            congestion_.onAcked(p.size, p.at, p.congestion, now);
            acknowledge(p);
        }
    }
    if (!anyAcked_ || largest > largestAcked_) largestAcked_ = largest;
    anyAcked_ = true;
    if (progress) silences_ = probes_ = 0;

    if (sample > 0) {
        minRtt_ = rttMeasured_ ? std::min(minRtt_, sample) : sample;
        // Without the time the peer sat on it.
        if (sample - minRtt_ >= delay) sample -= delay;
        latestRtt_ = sample;
        if (!rttMeasured_) {
            rtt_ = sample;
            rttVar_ = sample / 2;
            rttMeasured_ = true;
        } else {
            rttVar_ = (3 * rttVar_ + std::abs(rtt_ - sample)) / 4;
            rtt_ = std::max<Micros>((7 * rtt_ + sample) / 8, 1);
        }
    }
    detectLoss(now);
    congestion_.update(sample, inFlight_, now);
    return true;
}

void Link::acknowledge(Packet& packet) {
    for (int i = 0; i < packet.pieceCount; ++i) {
        const Piece& piece = packet.pieces[i];
        OutStream& s = out_[piece.channel];
        s.acked.add(std::max(piece.offset, s.base), piece.offset + piece.size);
        const auto& ranges = s.acked.ranges();
        if (ranges.empty() || ranges.begin()->first > s.base) continue;
        const size_t n = static_cast<size_t>(ranges.begin()->second - s.base);
        s.base += n;
        s.head += n;
        streamHeld_ -= n;
        s.acked.dropBelow(s.base);
        if (s.head == s.bytes.size()) {
            s.bytes.clear();
            s.head = 0;
        } else if (s.head > 64 * 1024 && s.head > s.bytes.size() / 2) {
            s.bytes.erase(s.bytes.begin(), s.bytes.begin() + static_cast<std::ptrdiff_t>(s.head));
            s.head = 0;
        }
    }
    packet.pieceCount = 0;
}

Micros Link::lossDelay() const {
    const Micros rtt = std::max(rtt_, latestRtt_);
    return std::max(reordering_ ? rtt * 3 / 2 + 2 * rttVar_ : rtt * 9 / 8, kMillisecond);
}

Micros Link::probeDelay() const {
    const Micros once = rtt_ + std::max(4 * rttVar_, kMillisecond) + kAckAfter;
    return std::min(once << std::min(silences_, 6), std::max(once, 1'000 * kMillisecond));
}

void Link::detectLoss(Micros now) {
    lossAt_ = 0;
    const Micros delay = lossDelay();
    for (uint64_t n = firstPacket_; anyAcked_ && n <= largestAcked_ && n < nextNumber_; ++n) {
        Packet& p = packets_[static_cast<size_t>(n - firstPacket_)];
        if (p.state != Packet::State::InFlight) continue;
        if ((!reordering_ && largestAcked_ - n >= 3) || p.at + delay <= now) {
            lose(n);
        } else if (lossAt_ == 0 || p.at + delay < lossAt_) {
            lossAt_ = p.at + delay;
        }
    }
    // A lost one is remembered for a while: it may only be late.
    while (!packets_.empty() && (packets_.front().state == Packet::State::Acked ||
                                 (packets_.front().state == Packet::State::Lost && packets_.front().at + 3 * delay < now))) {
        packets_.pop_front();
        ++firstPacket_;
    }
}

void Link::lose(uint64_t number) {
    Packet& p = packets_[static_cast<size_t>(number - firstPacket_)];
    p.state = Packet::State::Lost;
    inFlight_ -= p.size;
    lossRate_ += (1 - lossRate_) / 128;
    congestion_.onLost(p.size, p.congestion);
    for (int i = 0; i < p.pieceCount; ++i) again_.push_back(p.pieces[i]);
    if (p.grant) grantNow_ = true;
}

// --- Sending ---

void Link::tick(Micros now) {
    if (state_ == State::Closed) return;
    if (now - lastHeard_ > kTimeout) return fail(kReasonTimeout, now);
    if (state_ == State::Closing && (streamHeld_ == 0 || now >= closeBy_))
        return becomeClosed(reason_, true, 3, now);
    if (lossAt_ && now >= lossAt_) {
        detectLoss(now);
        congestion_.update(0, inFlight_, now);
    }
    if (inFlight_ > 0 && !lossAt_ && now >= lastEliciting_ + probeDelay()) {
        // Silence. Ask again, with what has waited longest.
        if (++silences_ == 3) congestion_.onSilence();
        probes_ = 2;
        for (const Packet& p : packets_) {
            if (p.state != Packet::State::InFlight) continue;
            if (p.grant) grantNow_ = true;
            if (p.pieceCount == 0) continue;
            for (int i = p.pieceCount; i-- > 0;) again_.push_front(p.pieces[i]);
            break;
        }
    }
    while (!unreliable_.empty() && now - unreliable_.front().at > kStale) {
        unreliableBytes_ -= unreliable_.front().data.size() - unreliable_.front().sent;
        unreliable_.pop_front();
    }
    std::erase_if(partial_, [&](const auto& p) { return now - p.second.at > kStale; });
}

bool Link::hasData() const {
    return !again_.empty() || !unreliable_.empty() || (streamWaiting_ > 0 && streamSent_ < streamLimit_);
}

bool Link::holdForMore(Micros now) const {
    return again_.empty() && now < flushAt_ && streamWaiting_ + unreliableBytes_ < kBody;
}

size_t Link::next(uint8_t* out, Micros now) {
    tick(now);
    Writer w(out + kHeader, kBody);
    Packet packet;

    if (state_ == State::Closed) {
        size_t size = 0;
        if (goodbyes_ > 0 && now >= goodbyeAt_) {
            w.byte(kClose);
            w.varint(static_cast<uint32_t>(reason_));
            --goodbyes_;
            goodbyeAt_ = now + 50 * kMillisecond;
            size = seal(out, w.size(), packet, now);
        }
        wake_ = goodbyes_ > 0 ? goodbyeAt_ : forgetAt_;
        return size;
    }

    const bool room = inFlight_ < congestion_.window();
    const bool mayData = (room && paceAt_ <= now) || probes_ > 0;
    if (!urgent_.empty() && inFlight_ >= congestion_.window() * 5 / 4 + 10 * kMaxDatagram) urgent_.clear();

    const bool ackDue = ackNow_ || (ackAt_ && now >= ackAt_);
    const bool dataDue = mayData && hasData() && !holdForMore(now);
    const bool pingDue = probes_ > 0 || now - lastEliciting_ >= kKeepAlive;
    if (!ackDue && !dataDue && !pingDue && !grantNow_ && urgent_.empty()) {
        setWake(now);
        return 0;
    }

    if (unacked_ > 0) writeAck(w, now);
    if (grantNow_) {
        grant_ = std::max(grant_, streamTaken_ + kWindow - std::min<uint64_t>(kWindow, inboxReliable_));
        w.byte(kGrant);
        w.varint(grant_);
        grantNow_ = false;
        packet.grant = packet.eliciting = true;
    }
    writeUnreliable(w, urgent_, packet);
    if (mayData) {
        writePieces(w, packet);
        writeUnreliable(w, unreliable_, packet);
        writeStreams(w, packet);
    }
    if (pingDue && !packet.eliciting) {
        w.byte(kPing);
        packet.eliciting = true;
    }
    if (w.size() == 0) {  // what was queued had been acknowledged already
        setWake(now);
        return 0;
    }

    packet.size = static_cast<uint16_t>(kHeader + w.size() + PacketCipher::kTag);
    packet.at = now;
    if (packet.eliciting) {
        packet.congestion = congestion_.onSend(packet.size, inFlight_, now);
        inFlight_ += packet.size;
        lastEliciting_ = now;
        // Up to a millisecond late is made up for: threads do not wake on the dot.
        paceAt_ = std::max(paceAt_, now - kMillisecond) + congestion_.pacing(packet.size);
        if (probes_ > 0) --probes_;
        if (!hasData()) {
            flushAt_ = 0;
            if (inFlight_ < congestion_.window()) congestion_.onNothingToSend(inFlight_);
        }
    }
    wake_ = now;
    return seal(out, w.size(), packet, now);
}

size_t Link::seal(uint8_t* out, size_t size, const Packet& packet, Micros now) {
    const uint64_t number = nextNumber_++;
    const uint32_t low = static_cast<uint32_t>(number);
    out[0] = static_cast<uint8_t>(PacketType::Data);
    std::memcpy(out + 1, &peerId_, 4);
    std::memcpy(out + 5, &low, 4);
    seal_.seal(number, {out, kHeader}, {out + kHeader, size}, out + kHeader + size);
    if (packets_.empty()) firstPacket_ = number;
    packets_.push_back(packet);
    if (!packet.eliciting) packets_.back().state = Packet::State::Acked;
    while (!packets_.empty() && packets_.front().state == Packet::State::Acked) {
        packets_.pop_front();
        ++firstPacket_;
    }
    const size_t total = kHeader + size + PacketCipher::kTag;
    sentRate_.add(total, now);
    return total;
}

void Link::writeAck(Writer& w, Micros now) {
    const auto& ranges = seen_.ranges();
    const size_t more = std::min(ranges.size(), kAckRanges) - 1;
    auto it = ranges.rbegin();
    w.byte(kAck);
    w.varint(it->second - 1);
    w.varint(static_cast<uint64_t>(std::max<Micros>(now - largestAt_, 0)));
    w.varint(more);
    w.varint(it->second - 1 - it->first);
    for (size_t i = 0; i < more; ++i) {
        const uint64_t above = it->first;
        ++it;
        w.varint(above - it->second - 1);
        w.varint(it->second - 1 - it->first);
    }
    unacked_ = 0;
    ackNow_ = false;
    ackAt_ = 0;
}

void Link::writePieces(Writer& w, Packet& packet) {
    while (!again_.empty() && packet.pieceCount < std::size(packet.pieces) && w.left() >= 64) {
        Piece piece = again_.front();
        again_.pop_front();
        const OutStream& s = out_[piece.channel];
        if (piece.offset < s.base) {
            const uint64_t skip = std::min<uint64_t>(s.base - piece.offset, piece.size);
            piece.offset += skip;
            piece.size -= static_cast<uint32_t>(skip);
        }
        if (piece.size == 0 || s.acked.contains(piece.offset, piece.offset + piece.size)) continue;
        const size_t fits = w.left() - 1 - varintSize(piece.offset) - 2;
        if (piece.size > fits) {
            again_.push_front({piece.offset + fits, piece.size - static_cast<uint32_t>(fits), piece.channel});
            piece.size = static_cast<uint32_t>(fits);
        }
        w.byte(static_cast<uint8_t>(kStream | piece.channel << 4));
        w.varint(piece.offset);
        w.varint(piece.size);
        w.bytes(s.bytes.data() + s.head + (piece.offset - s.base), piece.size);
        packet.pieces[packet.pieceCount++] = piece;
        packet.eliciting = true;
    }
}

void Link::writeUnreliable(Writer& w, std::deque<Unreliable>& queue, Packet& packet) {
    while (!queue.empty() && w.left() >= 64) {
        Unreliable& m = queue.front();
        const size_t size = m.data.size();
        const uint8_t channel = static_cast<uint8_t>(m.channel << 4);
        size_t n = size;
        if (m.sent == 0 && 1 + varintSize(size) + size <= w.left()) {
            w.byte(kWhole | channel);
            w.varint(size);
            w.bytes(m.data.data(), size);
        } else {
            // One that a packet of its own would hold is not cut in two.
            if (m.sent == 0 && size + 3 <= kBody && w.size() > 0) break;
            const size_t head = 1 + varintSize(m.id) + varintSize(size) + varintSize(m.sent) + 2;
            n = std::min(size - m.sent, w.left() - head);
            w.byte(kPart | channel);
            w.varint(m.id);
            w.varint(size);
            w.varint(m.sent);
            w.varint(n);
            w.bytes(m.data.data() + m.sent, n);
        }
        packet.eliciting = true;
        m.sent += n;
        if (&queue == &unreliable_) unreliableBytes_ -= n;
        if (m.sent >= size) queue.pop_front();
    }
}

void Link::writeStreams(Writer& w, Packet& packet) {
    const int first = turn_;
    for (int i = 0; i < kNetLaneCount; ++i) {
        const int channel = (first + i) % kNetLaneCount;
        OutStream& s = out_[channel];
        if (s.end() == s.sent) continue;
        if (packet.pieceCount == std::size(packet.pieces) || w.left() < 32 || streamSent_ >= streamLimit_) break;
        const uint64_t fits = w.left() - 1 - varintSize(s.sent) - 2;
        const size_t n = static_cast<size_t>(std::min({s.end() - s.sent, fits, streamLimit_ - streamSent_}));
        w.byte(static_cast<uint8_t>(kStream | channel << 4));
        w.varint(s.sent);
        w.varint(n);
        w.bytes(s.bytes.data() + s.head + (s.sent - s.base), n);
        packet.pieces[packet.pieceCount++] = {s.sent, static_cast<uint32_t>(n), static_cast<uint8_t>(channel)};
        packet.eliciting = true;
        s.sent += n;
        streamSent_ += n;
        streamWaiting_ -= n;
        turn_ = (channel + 1) % kNetLaneCount;
    }
}

void Link::setWake(Micros now) {
    wake_ = std::min(lastHeard_ + kTimeout + 1, lastEliciting_ + kKeepAlive);
    const auto by = [&](Micros at) { wake_ = std::min(wake_, at); };
    if (ackAt_) by(ackAt_);
    if (lossAt_) by(lossAt_);
    else if (inFlight_ > 0) by(lastEliciting_ + probeDelay());
    if (state_ == State::Closing) by(closeBy_);
    if (hasData() && inFlight_ < congestion_.window()) by(std::max(paceAt_, holdForMore(now) ? flushAt_ : now));
}

}  // namespace bro::net
