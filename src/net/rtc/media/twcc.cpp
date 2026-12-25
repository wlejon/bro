#include "net/rtc/media/twcc.h"

#include <algorithm>
#include <cstdlib>
#include <limits>

namespace bro::net::rtc {

using namespace wire;

namespace {

constexpr Micros kNever = std::numeric_limits<Micros>::max();
constexpr Micros kStep = 250;             // of a delta
constexpr Micros kReference = 64'000;     // of the time they begin at
constexpr Micros kRound = kReference << 24;
constexpr int64_t kMostTold = 400;        // packets in one feedback
constexpr Micros kKeep = 500'000;         // an arrival, for packets that overtake
constexpr size_t kMostSent = 8192;
constexpr Micros kSentFor = 10'000'000;
constexpr int64_t kTelling = 8;           // packets of which nothing is heard; fewer may be lost by chance

enum Symbol : uint8_t { Missing = 0, Small = 1, Large = 2 };

/// Whole steps between two times, rounded down.
int64_t stepsOf(Micros t) { return t >= 0 ? t / kStep : -((-t + kStep - 1) / kStep); }

}  // namespace

// --- The packet ---

ByteBuffer TwccFeedback::write() const {
    const auto first = std::find_if(arrivals.begin(), arrivals.end(), [](const auto& a) { return a.has_value(); });
    const int64_t reference = first == arrivals.end() ? 0 : **first / kReference;
    int64_t at = reference * (kReference / kStep);
    std::vector<uint8_t> symbols;
    ByteBuffer deltas;
    for (const std::optional<Micros>& a : arrivals) {
        if (!a) {
            symbols.push_back(Missing);
            continue;
        }
        const int64_t steps = stepsOf(*a), delta = std::clamp<int64_t>(steps - at, -32768, 32767);
        at += delta;
        if (delta >= 0 && delta <= 255) {
            symbols.push_back(Small);
            add8(deltas, static_cast<uint32_t>(delta));
        } else {
            symbols.push_back(Large);
            add16(deltas, static_cast<uint16_t>(static_cast<int16_t>(delta)));
        }
    }

    ByteBuffer out;
    add8(out, 0x80 | 15);
    add8(out, 205);
    add16(out, 0);
    add32(out, sender);
    add32(out, media);
    add16(out, base);
    add16(out, static_cast<uint32_t>(symbols.size()));
    add24(out, static_cast<uint32_t>(reference) & 0xFFFFFF);
    add8(out, number);
    for (size_t i = 0; i < symbols.size();) {
        size_t run = 1;
        while (i + run < symbols.size() && run < 8191 && symbols[i + run] == symbols[i]) ++run;
        if (run >= 14 || i + run == symbols.size()) {
            add16(out, static_cast<uint32_t>(symbols[i]) << 13 | static_cast<uint32_t>(run));
            i += run;
            continue;
        }
        // Fourteen of one bit, or seven of two where one of them is large.
        const size_t left = symbols.size() - i;
        const auto from = symbols.begin() + static_cast<std::ptrdiff_t>(i);
        const auto to = from + static_cast<std::ptrdiff_t>(std::min<size_t>(left, 14));
        uint32_t chunk;
        if (std::find(from, to, uint8_t{Large}) == to) {
            chunk = 0x8000;
            for (size_t k = 0; k < std::min<size_t>(left, 14); ++k) chunk |= static_cast<uint32_t>(symbols[i + k]) << (13 - k);
            i += std::min<size_t>(left, 14);
        } else {
            chunk = 0xC000;
            for (size_t k = 0; k < std::min<size_t>(left, 7); ++k) chunk |= static_cast<uint32_t>(symbols[i + k]) << (12 - 2 * k);
            i += std::min<size_t>(left, 7);
        }
        add16(out, chunk);
    }
    addBytes(out, deltas);
    const size_t padding = (4 - out.size() % 4) % 4;
    if (padding) {
        out.insert(out.end(), padding - 1, uint8_t{0});
        add8(out, static_cast<uint32_t>(padding));
        out[0] |= 0x20;
    }
    put16(out.data() + 2, static_cast<uint32_t>(out.size() / 4 - 1));
    return out;
}

namespace {

std::optional<TwccFeedback> readFeedback(ByteView p) {
    if (p.size() < 16) return std::nullopt;
    TwccFeedback f;
    f.sender = get32(p.data());
    f.media = get32(p.data() + 4);
    f.base = get16(p.data() + 8);
    const size_t count = get16(p.data() + 10);
    uint32_t reference = get24(p.data() + 12);
    f.number = p[15];
    if (count == 0) return std::nullopt;
    std::vector<uint8_t> symbols;
    size_t at = 16;
    while (symbols.size() < count) {
        if (p.size() - at < 2) return std::nullopt;
        const uint16_t chunk = get16(p.data() + at);
        at += 2;
        const size_t left = count - symbols.size();
        if (!(chunk & 0x8000)) {
            const size_t run = chunk & 0x1FFF;
            if (run == 0) return std::nullopt;
            symbols.insert(symbols.end(), std::min(run, left), static_cast<uint8_t>(chunk >> 13 & 3));
        } else if (!(chunk & 0x4000)) {
            for (size_t k = 0; k < std::min<size_t>(left, 14); ++k) symbols.push_back(static_cast<uint8_t>(chunk >> (13 - k) & 1));
        } else {
            for (size_t k = 0; k < std::min<size_t>(left, 7); ++k) symbols.push_back(static_cast<uint8_t>(chunk >> (12 - 2 * k) & 3));
        }
    }
    Micros time = static_cast<Micros>(reference) * kReference;
    f.arrivals.reserve(count);
    for (const uint8_t s : symbols) {
        if (s == Missing) {
            f.arrivals.emplace_back();
            continue;
        }
        const size_t size = s == Small ? 1 : 2;
        if (s > Large || p.size() - at < size) return std::nullopt;
        const int64_t delta = s == Small ? int64_t{p[at]} : int64_t{static_cast<int16_t>(get16(p.data() + at))};
        at += size;
        time += delta * kStep;
        f.arrivals.emplace_back(time);
    }
    return f;
}

}  // namespace

std::vector<TwccFeedback> TwccFeedback::parse(ByteView p) {
    std::vector<TwccFeedback> out;
    while (p.size() >= 4 && p[0] >> 6 == 2) {
        const size_t size = (size_t{get16(p.data() + 2)} + 1) * 4;
        if (size > p.size()) break;
        if (p[1] == 205 && (p[0] & 0x1F) == 15) {
            ByteView body = p.subspan(4, size - 4);
            const size_t padding = (p[0] & 0x20) && !body.empty() ? body.back() : 0;
            if (padding <= body.size())
                if (auto f = readFeedback(body.first(body.size() - padding))) out.push_back(std::move(*f));
        }
        p = p.subspan(size);
    }
    return out;
}

// --- The receiving end ---

void TwccReceiver::received(uint16_t sequence16, Micros now) {
    const int64_t sequence = sequences_.take(sequence16);
    if (next_ && sequence < *next_ - 1000) return;
    if (!arrivals_.emplace(sequence, now).second) return;
    // One that was told to be missing: from it on it is told again.
    if (!next_ || sequence < *next_) next_ = sequence;
    if (!fresh_) at_ = std::max(at_, now);
    fresh_ = true;
}

std::vector<TwccFeedback> TwccReceiver::feedback(uint32_t sender, uint32_t media, Micros now) {
    std::vector<TwccFeedback> out;
    if (!fresh_ || now < at_) return out;
    at_ = now + kEvery;
    fresh_ = false;
    auto it = arrivals_.lower_bound(*next_);
    while (it != arrivals_.end()) {
        TwccFeedback f;
        f.sender = sender;
        f.media = media;
        f.number = number_++;
        // (After a long gap it goes on where there is something again.)
        const int64_t base = it->first - *next_ >= kMostTold ? it->first : *next_;
        f.base = static_cast<uint16_t>(base);
        Micros last = it->second;
        for (; it != arrivals_.end() && it->first - base < kMostTold && std::abs(it->second - last) < 8'000'000; ++it) {
            f.arrivals.resize(static_cast<size_t>(it->first - base) + 1);
            f.arrivals.back() = last = it->second;
        }
        next_ = base + static_cast<int64_t>(f.arrivals.size());
        out.push_back(std::move(f));
    }
    while (!arrivals_.empty() && arrivals_.begin()->first < *next_ && now - arrivals_.begin()->second > kKeep)
        arrivals_.erase(arrivals_.begin());
    return out;
}

Micros TwccReceiver::wake() const { return fresh_ ? at_ : kNever; }

// --- The sending end ---

uint16_t TwccSender::sent(size_t bytes, int probe, Micros now) {
    if (sent_.empty()) first_ = nextWhole_;
    sent_.push_back({bytes, now, probe});
    inFlight_ += bytes;
    ++nextWhole_;
    while (sent_.size() > kMostSent || now - sent_.front().at > kSentFor) {
        if (!sent_.front().told) inFlight_ -= sent_.front().bytes;
        sent_.pop_front();
        ++first_;
    }
    return next_++;
}

std::vector<PacketResult> TwccSender::heard(const TwccFeedback& f, Micros now) {
    std::vector<PacketResult> out;
    const auto newest = static_cast<uint16_t>(next_ - 1);
    const auto back = static_cast<uint16_t>(newest - f.base);
    const int64_t base = nextWhole_ - 1 - back;

    // The receiver's clock, from one packet to the next.
    std::optional<Micros> shift;
    std::optional<Micros> lastArrival;
    Micros lastSentAt = 0;
    for (size_t i = 0; i < f.arrivals.size(); ++i) {
        const int64_t sequence = base + static_cast<int64_t>(i);
        if (sequence < first_ || sequence >= nextWhole_) continue;
        heardTo_ = std::max(heardTo_, sequence + 1);
        Sent& s = sent_[static_cast<size_t>(sequence - first_)];
        std::optional<Micros> arrival = f.arrivals[i];
        if (arrival) {
            if (!shift) {
                shift = 0;
                if (lastTime_) {
                    const Micros apart = *arrival - *lastTime_;
                    shift = -((apart + (apart >= 0 ? kRound / 2 : -kRound / 2)) / kRound) * kRound;
                }
            }
            arrival = *arrival + *shift;
            if (!lastArrival || *arrival >= *lastArrival) {
                lastArrival = arrival;
                lastSentAt = s.at;
            }
        }
        if (s.arrived || (s.told && !arrival)) continue;
        const bool again = s.told;
        if (!again) inFlight_ -= s.bytes;
        s.told = true;
        s.arrived = arrival.has_value();
        out.push_back({sequence, s.bytes, s.at, arrival, s.probe, again});
    }
    if (lastArrival) {
        lastTime_ = *lastArrival;
        // (With up to one interval of the feedback's in it.)
        const Micros rtt = std::max<Micros>(now - lastSentAt, 1);
        rtt_ = rtt_ == 0 ? rtt : (rtt_ * 7 + rtt) / 8;
    }
    return out;
}

Micros TwccSender::oldestUnheard() const {
    // Of one before the last that was told of, only the telling was lost.
    const int64_t from = std::max(heardTo_, first_);
    if (nextWhole_ - from < kTelling || sent_.empty()) return 0;
    return sent_[static_cast<size_t>(from - first_)].at;
}

}  // namespace bro::net::rtc
