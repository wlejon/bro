#include "net/rtc/transport/jitter_buffer.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kRemember = 10'000'000;  // the least transit, against clocks that drift
constexpr float kFade = 0.998f;
constexpr float kOnTime = 0.98f;
constexpr Micros kShrink = 500;  // with each packet played
constexpr int64_t kNewStream = 1000;    // packets
constexpr int64_t kNewStreamSeconds = 30;
constexpr Micros kNever = std::numeric_limits<Micros>::max();

}  // namespace

AudioJitterBuffer::AudioJitterBuffer(const JitterConfig& config)
    : config_(config), frame_(std::max<int64_t>(config.clockRate / 50, 1)), target_(config.leastDelay),
      delay_(config.leastDelay) {
    config_.clockRate = std::max<uint32_t>(config_.clockRate, 1);
    config_.mostPackets = std::max<size_t>(config_.mostPackets, 2);
    config_.mostDelay = std::max(config_.mostDelay, config_.leastDelay);
}

void AudioJitterBuffer::clear() {
    packets_.clear();
    sequences_.reset();
    timestamps_.reset();
    expected_.reset();
    leasts_.clear();
    lateness_.fill(0);
    target_ = delay_ = config_.leastDelay;
}

Micros AudioJitterBuffer::lengthOf(int64_t ticks) const {
    const int64_t rate = config_.clockRate;
    return ticks / rate * 1'000'000 + ticks % rate * 1'000'000 / rate;
}

// How late this packet is beside the quickest of late, and what delay would
// have let nearly all of them play.
void AudioJitterBuffer::measure(int64_t timestamp, Micros now) {
    const Micros transit = now - lengthOf(timestamp);
    while (!leasts_.empty() && leasts_.back().second >= transit) leasts_.pop_back();
    leasts_.emplace_back(now, transit);
    while (now - leasts_.front().first > kRemember) leasts_.pop_front();
    base_ = leasts_.front().second;

    for (float& n : lateness_) n *= kFade;
    const auto bin = static_cast<size_t>(std::max<Micros>(transit - base_, 0) / kBin);
    lateness_[std::min(bin, lateness_.size() - 1)] += 1;
    float all = 0, below = 0;
    for (const float n : lateness_) all += n;
    size_t enough = 0;
    while (enough + 1 < lateness_.size() && (below += lateness_[enough]) < all * kOnTime) ++enough;
    target_ = std::clamp(static_cast<Micros>(enough + 1) * kBin, config_.leastDelay, config_.mostDelay);
    delay_ = std::max(delay_, target_);
    stats_.delay = delay_;
}

void AudioJitterBuffer::insert(uint16_t sequence, uint32_t timestamp, ByteView payload, Micros now) {
    if (expected_) {
        const int64_t step = sequences_.peek(sequence) - *expected_;
        const int64_t ticks = timestamps_.peek(timestamp) - playedTimestamp_;
        const int64_t most = kNewStreamSeconds * config_.clockRate;
        // The sender has started over.
        if (step > kNewStream || step < -kNewStream || ticks > most || ticks < -most) clear();
    }
    const int64_t s = sequences_.take(sequence), t = timestamps_.take(timestamp);
    if (packets_.contains(s)) {
        ++stats_.repeated;
        return;
    }
    measure(t, now);
    if (expected_ && s < *expected_) {
        ++stats_.late;
        return;
    }
    if (const auto before = packets_.find(s - 1); before != packets_.end()) {
        const int64_t ticks = t - before->second.timestamp;
        if (ticks > 0 && ticks <= int64_t{config_.clockRate} / 5) frame_ = ticks;  // more is a silence
    }
    packets_.emplace(s, Packet{t, ByteBuffer(payload.begin(), payload.end())});
    if (packets_.size() > config_.mostPackets) {
        // Nobody is taking them.
        playedTimestamp_ = packets_.begin()->second.timestamp;
        expected_ = packets_.begin()->first + 1;
        packets_.erase(packets_.begin());
        ++stats_.lost;
    }
}

// Of the packet to be played next, or of the one missing in its place.
std::optional<int64_t> AudioJitterBuffer::timestampOfNext() const {
    if (packets_.empty()) return std::nullopt;
    const auto& [sequence, packet] = *packets_.begin();
    if (!expected_ || sequence <= *expected_) return packet.timestamp;
    // Counted back from the first there is, but not to before the last played.
    return std::max(packet.timestamp - (sequence - *expected_) * frame_, playedTimestamp_ + 1);
}

std::optional<AudioJitterBuffer::Output> AudioJitterBuffer::next(Micros now) {
    const auto timestamp = timestampOfNext();
    if (!timestamp || now < playAt(*timestamp)) return std::nullopt;
    Output out;
    out.playAt = playAt(*timestamp);
    out.timestamp = static_cast<uint32_t>(*timestamp);
    const auto first = packets_.begin();
    if (!expected_ || first->first <= *expected_) {
        out.sequence = static_cast<uint16_t>(first->first);
        out.payload = std::move(first->second.payload);
        expected_ = first->first + 1;
        packets_.erase(first);
        ++stats_.played;
    } else {
        out.kind = Output::Kind::Lost;
        out.sequence = static_cast<uint16_t>(*expected_);
        ++*expected_;
        ++stats_.lost;
    }
    playedTimestamp_ = *timestamp;
    if (delay_ > target_) delay_ = std::max(target_, delay_ - kShrink);
    stats_.delay = delay_;
    return out;
}

Micros AudioJitterBuffer::wake() const {
    const auto timestamp = timestampOfNext();
    return timestamp ? playAt(*timestamp) : kNever;
}

}  // namespace bro::net::rtc
