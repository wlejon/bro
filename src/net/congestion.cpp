// How fast a connection sends. It measures the rate at which data arrives at
// the other end and the shortest round trip, and keeps about that much on the
// way: enough to use the whole path, too little to queue up in it. Loss by
// itself says nothing here, so a bad Wi-Fi link does not slow it to a crawl.

#include "net/link.h"

#include <algorithm>

namespace bro::net {

namespace {

constexpr double kStartupGain = 2.885;  // doubles the rate every round trip
constexpr double kWindowGain = 2.0;
constexpr double kCycle[] = {1.25, 0.75, 1, 1, 1, 1, 1, 1};
constexpr size_t kStartWindow = 16 * kMaxDatagram;
constexpr size_t kLeastWindow = 4 * kMaxDatagram;
constexpr uint64_t kBandwidthRounds = 10;
constexpr Micros kMinRttFor = 10'000'000;
constexpr Micros kProbeRttFor = 100'000;
constexpr double kMargin = 0.99;  // of the bandwidth, or a small error would build a queue
constexpr Micros kSlack = 1'000;  // for threads that are not woken on the dot

}  // namespace

Congestion::Congestion(Micros rtt)
    : minRtt_(std::max<Micros>(rtt, 50)),
      rate_(kStartupGain * static_cast<double>(kStartWindow) / static_cast<double>(std::max<Micros>(rtt, kSlack))),
      window_(kStartWindow) {}

size_t Congestion::target(double gain) const {
    return static_cast<size_t>(bandwidth_ * (gain * static_cast<double>(minRtt_) + static_cast<double>(kSlack))) + 3 * kMaxDatagram;
}

Congestion::Sent Congestion::onSend(size_t, size_t inFlight, Micros now) {
    if (inFlight == 0) deliveredAt_ = firstSentAt_ = now;
    return {delivered_, deliveredAt_, firstSentAt_, delivered_ < appLimitedUntil_, phase_ == Phase::Probe && cycle_ == 1};
}

void Congestion::onAcked(size_t bytes, Micros sentAt, const Sent& sent, Micros now) {
    delivered_ += bytes;
    roundDelivered_ += bytes;
    acked_ += bytes;
    if (sent.quiet) quietLoss_ -= quietLoss_ / 32;
    deliveredAt_ = now;
    firstSentAt_ = sentAt;
    // Over the longer of the two, or packets sent in a burst (or acknowledged
    // in one) would look like a fast path.
    const Micros took = std::max(sentAt - sent.firstSentAt, now - sent.deliveredAt);
    if (took > 0 && took >= minRtt_) {
        sample_ = static_cast<double>(delivered_ - sent.delivered) / static_cast<double>(took);
        sampleLimited_ = sent.appLimited;
    }
    if (sent.delivered >= roundEnd_) {
        roundEnd_ = delivered_;
        newRound_ = true;
    }
}

void Congestion::onLost(size_t bytes, const Sent& sent) {
    roundLost_ += bytes;
    if (sent.quiet) quietLoss_ += (1 - quietLoss_) / 32;
}

void Congestion::update(Micros rtt, size_t inFlight, Micros now) {
    if (newRound_) ++round_;
    // What an app that had nothing more to say reached is not the path's limit.
    if (sample_ > 0 && (!sampleLimited_ || sample_ > bandwidth_)) {
        while (!samples_.empty() && samples_.back().second <= sample_) samples_.pop_back();
        samples_.emplace_back(round_, sample_);
    }
    while (samples_.size() > 1 && samples_.front().first + kBandwidthRounds < round_) samples_.pop_front();
    if (!samples_.empty()) bandwidth_ = samples_.front().second;

    if (rtt > 0) {
        // Of a path that is not being filled it says nothing but how uneven it is.
        slower_ = delivered_ >= appLimitedUntil_ && rtt > minRtt_ + std::max<Micros>(minRtt_ / 8, 2 * kSlack) ? slower_ + 1 : 0;
        const bool stale = minRttMeasured_ && now - minRttAt_ > kMinRttFor;
        if (!minRttMeasured_ || rtt <= minRtt_ || stale) {
            minRtt_ = std::max<Micros>(rtt, 1);
            minRttAt_ = now;
            minRttMeasured_ = true;
            // A full pipe hides its own round trip: empty it for a moment.
            if (stale && phase_ == Phase::Probe && delivered_ >= appLimitedUntil_) {
                phase_ = Phase::ProbeRtt;
                probeRttUntil_ = now + kProbeRttFor;
            }
        }
    }

    if (phase_ == Phase::Startup && newRound_) {
        const bool lossy = roundLost_ > 8 * kMaxDatagram && roundLost_ * 4 > roundDelivered_;
        if (bandwidth_ >= fullBandwidth_ * 1.25) {
            fullBandwidth_ = bandwidth_;
            fullRounds_ = 0;
        } else if (!sampleLimited_) {
            ++fullRounds_;
        }
        if (bandwidth_ > 0 && (fullRounds_ >= 3 || (lossy && fullRounds_ >= 1))) phase_ = Phase::Drain;
    }
    // One after another took longer: the path is full and a queue is growing.
    if (phase_ == Phase::Startup && bandwidth_ > 0 && slower_ >= 8) phase_ = Phase::Drain;
    if (phase_ == Phase::Drain && inFlight <= target(1)) {
        phase_ = Phase::Probe;
        cycle_ = 2;
        cycleAt_ = now;
    }
    if (phase_ == Phase::ProbeRtt && now >= probeRttUntil_) {
        phase_ = Phase::Probe;
        minRttAt_ = now;
        cycle_ = 2;
        cycleAt_ = now;
    }
    // The slow turn lasts until what the fast one queued is gone.
    if (phase_ == Phase::Probe && now - cycleAt_ > std::max<Micros>(minRtt_, 2 * kSlack) &&
        (cycle_ != 1 || inFlight <= target(1) || now - cycleAt_ > 4 * minRtt_)) {
        cycle_ = (cycle_ + 1) % static_cast<int>(std::size(kCycle));
        cycleAt_ = now;
    }

    if (bandwidth_ > 0) {
        const double gain = phase_ == Phase::Startup ? kStartupGain
                            : phase_ == Phase::Drain ? 1 / kStartupGain
                            : phase_ == Phase::Probe ? kCycle[cycle_]
                                                     : 1;
        // Loss that is there without a queue is the path's own: send more for it.
        // (The fast turns make up for the first tenth.)
        const double rate = gain * kMargin * bandwidth_ / (1 - std::clamp(quietLoss_ - 0.1, 0.0, 0.5));
        // A first sample from a few packets says little; only a full pipe slows it.
        if (phase_ != Phase::Startup || rate > rate_) rate_ = rate;
        const size_t want = target(phase_ == Phase::Startup ? kStartupGain : kWindowGain);
        if (phase_ == Phase::ProbeRtt) window_ = kLeastWindow;
        else if (phase_ == Phase::Startup) window_ = window_ < want ? window_ + acked_ : window_;
        else window_ = std::min(window_ + acked_, want);
        window_ = std::max(window_, kLeastWindow);
    }

    if (newRound_) roundLost_ = roundDelivered_ = 0;
    newRound_ = false;
    acked_ = 0;
    sample_ = 0;
    sampleLimited_ = true;
}

void Congestion::onSilence() {
    phase_ = Phase::Startup;
    samples_.clear();
    bandwidth_ = fullBandwidth_ = 0;
    fullRounds_ = 0;
    window_ = kLeastWindow;
    rate_ = kStartupGain * static_cast<double>(window_) / static_cast<double>(std::max(minRtt_, kSlack));
}

}  // namespace bro::net
