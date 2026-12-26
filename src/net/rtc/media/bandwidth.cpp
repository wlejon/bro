#include "net/rtc/media/bandwidth.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kBurst = 5'000;       // packets sent within it are one group
constexpr Micros kLongestGroup = 100'000;
constexpr size_t kPoints = 20;
constexpr double kSmoothing = 0.9, kGain = 4.0;
constexpr double kOveruseFor = 10.0;   // ms

constexpr double kLowered = 0.85;      // of what arrives, once a queue grows
constexpr double kRaised = 0.08;       // in a second
constexpr double kPacketBits = 9'600;
constexpr double kMuchLoss = 0.05, kLittleLoss = 0.02;
constexpr Micros kSecond = 1'000'000;
constexpr size_t kSeconds = 10;
constexpr int kTelling = 20;           // packets that say something of loss

constexpr double kProbeSeconds = 0.015;
constexpr Micros kProbeEvery = 8'000'000, kProbeIdleEvery = 5'000'000;
constexpr Micros kProbeFor = 5'000'000;

double kbpsOf(size_t bytes, Micros over) { return static_cast<double>(bytes) * 8000.0 / static_cast<double>(over); }

}  // namespace

// --- A rate ---

void RateWindow::add(size_t bytes, Micros at) {
    all_.push_back({at, bytes});
    bytes_ += bytes;
    while (all_.front().at < at - length_) {
        bytes_ -= all_.front().bytes;
        all_.pop_front();
    }
}

std::optional<double> RateWindow::kbps(Micros now) const {
    if (all_.empty()) return std::nullopt;
    const Micros span = now - all_.front().at;
    if (span < length_ / 4) return std::nullopt;
    if (span <= length_) return kbpsOf(bytes_, std::max(span, length_ / 2));
    size_t bytes = 0;
    for (auto it = all_.rbegin(); it != all_.rend() && it->at >= now - length_; ++it) bytes += it->bytes;
    return kbpsOf(bytes, length_);
}

void RateWindow::clear() {
    all_.clear();
    bytes_ = 0;
}

// --- The delay ---

void DelayTrend::reset() { *this = DelayTrend(); }

DelayTrend::State DelayTrend::add(Micros sentAt, Micros arrivedAt) {
    if (!group_.any) {
        group_ = {sentAt, sentAt, arrivedAt, true};
        return state_;
    }
    if (sentAt < group_.firstSent) return state_;  // of a group that is over
    const Micros apart = arrivedAt - group_.lastArrived;
    const bool together = sentAt - group_.firstSent <= kBurst;
    // Held back somewhere and let go at once: it says nothing of the queue.
    const bool released = apart <= kBurst && apart < sentAt - group_.lastSent && arrivedAt - group_.lastArrived >= 0 &&
                          sentAt - group_.firstSent < kLongestGroup;
    if (together || released) {
        group_.lastSent = std::max(group_.lastSent, sentAt);
        group_.lastArrived = std::max(group_.lastArrived, arrivedAt);
        return state_;
    }
    if (before_.any) {
        const double sent = static_cast<double>(group_.lastSent - before_.lastSent) / 1000.0;
        const double arrived = static_cast<double>(group_.lastArrived - before_.lastArrived) / 1000.0;
        // (After a long silence the way is another.)
        if (sent > 3000 || arrived < -100) {
            points_.clear();
            count_ = 0;
            sum_ = smooth_ = 0;
        } else {
            grown(sent, arrived - sent, group_.lastArrived);
        }
    }
    before_ = group_;
    group_ = {sentAt, sentAt, arrivedAt, true};
    return state_;
}

void DelayTrend::grown(double sentApart, double delay, Micros arrivedAt) {
    if (count_ == 0) begun_ = arrivedAt;
    count_ = std::min(count_ + 1, 1000);
    sum_ += delay;
    smooth_ = kSmoothing * smooth_ + (1 - kSmoothing) * sum_;
    points_.push_back({static_cast<double>(arrivedAt - begun_) / 1000.0, smooth_});
    if (points_.size() > kPoints) points_.pop_front();
    if (points_.size() == kPoints) {
        double x = 0, y = 0;
        for (const Point& p : points_) {
            x += p.at;
            y += p.delay;
        }
        x /= kPoints;
        y /= kPoints;
        double above = 0, below = 0;
        for (const Point& p : points_) {
            above += (p.at - x) * (p.delay - y);
            below += (p.at - x) * (p.at - x);
        }
        if (below > 0) slope_ = above / below;
    }

    const double trend = std::min(count_, 60) * slope_ * kGain;
    if (trend > threshold_) {
        overFor_ += count_ > 1 && overCount_ == 0 ? sentApart / 2 : sentApart;
        ++overCount_;
        if (overFor_ > kOveruseFor && overCount_ > 1 && slope_ >= lastSlope_) {
            overFor_ = 0;
            overCount_ = 0;
            state_ = State::Overusing;
        }
    } else {
        overFor_ = 0;
        overCount_ = 0;
        state_ = trend < -threshold_ ? State::Underusing : State::Normal;
    }
    lastSlope_ = slope_;

    // The threshold follows the trend, or a flow beside this one that fills
    // the queue would leave it nothing.
    const double size = std::fabs(trend);
    if (size <= threshold_ + 15) {
        const double k = size < threshold_ ? 0.039 : 0.0087;
        const double time = thresholdAt_ ? std::clamp(static_cast<double>(arrivedAt - thresholdAt_) / 1000.0, 0.0, 100.0) : 0;
        threshold_ = std::clamp(threshold_ + k * (size - threshold_) * time, 6.0, 600.0);
    }
    thresholdAt_ = arrivedAt;
}

// --- Loss ---

void LossJudge::add(const std::vector<PacketResult>& results, Micros now) {
    if (seconds_.empty() || now - seconds_.back().from >= kSecond) {
        seconds_.push_back({now});
        if (seconds_.size() > kSeconds) seconds_.pop_front();
    }
    Second& s = seconds_.back();
    for (const PacketResult& r : results) {
        if (r.again) {
            // It was only overtaken.
            if (r.arrivedAt && s.lost > 0) --s.lost;
            continue;
        }
        ++s.packets;
        const bool lost = !r.arrivedAt;
        if (lost) {
            ++s.lost;
            if (!lastLost_) ++s.runs;
        }
        lastLost_ = lost;
    }

    int packets = 0, lost = 0, runs = 0;
    for (const Second& each : seconds_) {
        lost += each.lost;
        runs += each.runs;
    }
    burst_ = runs > 0 ? std::max(1.0, static_cast<double>(lost) / runs) : 1.0;
    // Packets lost together are fewer witnesses.
    const double together = 2 * burst_ - 1;
    const auto unsure = [&](int l, int n) {
        const double p = (l + 0.5) / (n + 1.0);
        return std::sqrt(p * (1 - p) * together / n);
    };
    double own = 1;
    for (size_t i = 0; i < seconds_.size(); ++i) {
        packets = seconds_[i].packets;
        lost = seconds_[i].lost;
        if (i + 1 < seconds_.size()) {
            packets += seconds_[i + 1].packets;
            lost += seconds_[i + 1].lost;
        }
        if (packets < kTelling) continue;
        own = std::min(own, static_cast<double>(lost) / packets + unsure(lost, packets));
    }
    packets = lost = 0;
    for (size_t i = seconds_.size() > 2 ? seconds_.size() - 2 : 0; i < seconds_.size(); ++i) {
        packets += seconds_[i].packets;
        lost += seconds_[i].lost;
    }
    if (packets < kTelling) return;
    share_ = static_cast<double>(lost) / packets;
    excess_ = own < 1 ? std::max(0.0, share_ - own - 2 * unsure(lost, packets)) / (1 - own) : 0;
}

// --- The whole ---

Bandwidth::Bandwidth(BandwidthLimits limits)
    : limits_(limits), kbps_(limits.first), delayKbps_(limits.first), lossKbps_(limits.most) {
    plans_.push_back({nextProbe_++, limits.first * 3, 0, 5});
    plans_.push_back({nextProbe_++, limits.first * 6, 0, 5});
}

void Bandwidth::setMost(double kbps) {
    limits_.most = std::max(kbps, limits_.least);
    settle();
}

void Bandwidth::settle() {
    delayKbps_ = std::clamp(delayKbps_, limits_.least, limits_.most);
    lossKbps_ = std::clamp(lossKbps_, limits_.least, limits_.most);
    kbps_ = std::min(delayKbps_, lossKbps_);
}

void Bandwidth::routeChanged(Micros now) {
    trend_.reset();
    loss_ = {};
    acked_.clear();
    rtt_ = leastRtt_ = 0;
    capacity_ = before_ = 0;
    searching_ = true;
    probes_.clear();
    plans_.clear();
    plan(kbps_ * 2, now);
}

void Bandwidth::feedback(const std::vector<PacketResult>& results, Micros rtt, Micros now) {
    if (results.empty()) return;
    if (!heard_) {
        heard_ = true;
        raisedAt_ = lossAt_ = now;
    }
    if (rtt > 0) rtt_ = rtt;
    silentAt_ = 0;
    std::vector<const PacketResult*> came;
    for (const PacketResult& r : results)
        if (r.arrivedAt) came.push_back(&r);
    for (const PacketResult* r : came) trend_.add(r->sentAt, *r->arrivedAt);
    // What arrives is counted in the order it does.
    std::stable_sort(came.begin(), came.end(), [](const auto* a, const auto* b) { return *a->arrivedAt < *b->arrivedAt; });
    for (const PacketResult* r : came) {
        acked_.add(r->bytes, *r->arrivedAt);
        if (r->probe) probed(*r, now);
    }
    if (!came.empty()) shift_ = *came.back()->arrivedAt - now;
    loss_.add(results, now);
    byDelay(now);
    byLoss(now);
    settle();
}

void Bandwidth::byDelay(Micros now) {
    const std::optional<double> arriving = received(now);
    const Micros response = std::max<Micros>(rtt_, 10'000) + 100'000;
    const double seconds = static_cast<double>(std::clamp<Micros>(now - raisedAt_, 0, kSecond)) / 1e6;
    raisedAt_ = now;
    switch (trend_.state()) {
        case DelayTrend::State::Overusing: {
            if (now - loweredAt_ < response) return;
            const double to = kLowered * arriving.value_or(delayKbps_);
            if (arriving) capacity_ = capacity_ == 0 ? *arriving : capacity_ + 0.2 * (*arriving - capacity_);
            before_ = kbps_;
            if (to < kbps_) delayKbps_ = to;
            loweredAt_ = now;
            searching_ = false;
            return;
        }
        case DelayTrend::State::Underusing: return;  // the queue empties; let it
        case DelayTrend::State::Normal: break;
    }
    if (arriving && capacity_ > 0 && *arriving > capacity_ * 1.15) capacity_ = 0;
    const bool careful = capacity_ > 0 && delayKbps_ > capacity_ * 0.7;
    double to = careful ? delayKbps_ + std::max(4.0, kPacketBits / 1000.0 / (static_cast<double>(response) / 1e6)) * seconds
                     : delayKbps_ * std::pow(1 + kRaised, seconds) + (delayKbps_ < 100 ? seconds : 0);
    // Only what is used shows that more would pass.
    if (arriving) to = std::min(to, std::max(delayKbps_, 1.5 * *arriving + 10));
    if (!used_ && !arriving) to = delayKbps_;
    delayKbps_ = to;
}

void Bandwidth::byLoss(Micros now) {
    const Micros time = now - lossAt_;
    if (time < std::max<Micros>(rtt_ + 100'000, 300'000)) return;
    lossAt_ = now;
    const double excess = loss_.excess();
    if (excess > kMuchLoss) {
        before_ = std::max(before_, kbps_);
        // What still arrives is carried, however much is lost beside it: of a
        // queue that is full, that is what the path takes.
        lossKbps_ = std::min(kbps_, std::max(kbps_ * (1 - 0.5 * std::min(excess, 1.0)), kLowered * received(now).value_or(0)));
        loweredAt_ = now;
        unsureSince_ = 0;
        searching_ = false;
    } else if (excess > kLittleLoss) {
        // As it is; but not for long, or it would come to be taken for the path's own.
        if (unsureSince_ == 0) unsureSince_ = now;
        if (now - unsureSince_ > 2 * kSecond) {
            lossKbps_ = kbps_ * 0.95;
            unsureSince_ = now;
        }
    } else {
        unsureSince_ = 0;
        lossKbps_ = std::max(lossKbps_, kbps_) * std::pow(1.1, static_cast<double>(std::min(time, kSecond)) / 1e6);
    }
}

void Bandwidth::report(double lost, Micros rtt, double sentKbps) {
    if (rtt > 0 && !heard_) rtt_ = rtt;
    reportedLoss_ = lost;
    if (heard_) return;
    bool queues = false;
    if (rtt > 0) {
        // The least of late is the way without a queue; it is let rise, for a
        // way may change.
        leastRtt_ = leastRtt_ == 0 ? rtt : std::min(rtt, leastRtt_ + leastRtt_ / 50 + 200);
        queues = rtt > leastRtt_ * 3 / 2 + 40'000;
    }
    if (lost > 0.1) delayKbps_ *= 1 - 0.5 * std::min(lost, 1.0);
    else if (queues) delayKbps_ = std::min(delayKbps_, std::max(sentKbps, delayKbps_ / 2)) * kLowered;
    else if (lost < kLittleLoss && sentKbps > delayKbps_ * 0.6) delayKbps_ = delayKbps_ * 1.12 + 10;
    settle();
}

bool Bandwidth::full() const { return trend_.state() == DelayTrend::State::Overusing || loss_.excess() > kMuchLoss; }

void Bandwidth::tick(Micros oldest, Micros now) {
    if (!heard_) return;
    // Nothing comes back: the way is blocked, or its queue is seconds long.
    const Micros patience = std::max<Micros>(rtt_ * 3, 500'000);
    if (oldest != 0 && now - oldest > patience && now - silentAt_ > patience) {
        if (silentAt_ == 0) before_ = std::max(before_, kbps_);
        silentAt_ = loweredAt_ = now;
        delayKbps_ = kbps_ * 0.5;
        settle();
        return;
    }
    while (!probes_.empty() && now - probes_.front().at > kProbeFor) probes_.pop_front();
    if (trend_.state() != DelayTrend::State::Normal || loss_.excess() > kLittleLoss || kbps_ >= limits_.most || silentAt_)
        return;
    if (before_ > kbps_ * 1.3 && now - loweredAt_ > 2 * kSecond) {
        // What made it fall may be over.
        plan(before_ * kLowered, now);
        before_ = 0;
    } else if (now - probedAt_ > (used_ ? kProbeEvery : kProbeIdleEvery)) {
        plan(kbps_ * 2, now);
    }
}

// --- Probes ---

void Bandwidth::plan(double kbps, Micros now) {
    probedAt_ = now;
    plans_.push_back({nextProbe_++, std::min(kbps, limits_.most * 1.5), 0, 5});
}

std::vector<ProbePlan> Bandwidth::probes(Micros now) {
    std::vector<ProbePlan> out = std::exchange(plans_, {});
    for (ProbePlan& p : out) {
        p.leastBytes = static_cast<size_t>(p.kbps * 1000 / 8 * kProbeSeconds);
        Probe probe{};
        probe.id = p.id;
        probe.kbps = p.kbps;
        probe.leastBytes = p.leastBytes;
        probe.at = now;
        probes_.push_back(probe);
        probedAt_ = now;
    }
    return out;
}

void Bandwidth::probed(const PacketResult& r, Micros now) {
    const auto it = std::find_if(probes_.begin(), probes_.end(), [&](const Probe& p) { return p.id == r.probe; });
    if (it == probes_.end() || it->done) return;
    Probe& p = *it;
    if (p.packets == 0 || r.sentAt < p.firstSent) p.firstSent = r.sentAt;
    if (p.packets == 0 || r.sentAt > p.lastSent) {
        p.lastSent = r.sentAt;
        p.lastSentBytes = r.bytes;
    }
    if (p.packets == 0 || *r.arrivedAt < p.firstArrived) {
        p.firstArrived = *r.arrivedAt;
        p.firstArrivedBytes = r.bytes;
    }
    p.lastArrived = p.packets == 0 ? *r.arrivedAt : std::max(p.lastArrived, *r.arrivedAt);
    p.bytes += r.bytes;
    ++p.packets;
    if (p.packets < 4 || p.bytes * 5 < p.leastBytes * 4) return;
    const Micros sending = p.lastSent - p.firstSent, arriving = p.lastArrived - p.firstArrived;
    if (sending <= 0 || arriving <= 0 || sending > kSecond || arriving > kSecond) return;
    p.done = true;
    const double sent = kbpsOf(p.bytes - p.lastSentBytes, sending), got = kbpsOf(p.bytes - p.firstArrivedBytes, arriving);
    if (got > 2 * sent) return;  // it was held back and let go: that says nothing
    const double found = got < 0.9 * sent ? 0.95 * got : std::min(sent, got);
    if (found > delayKbps_) {
        delayKbps_ = found;
        if (capacity_ > 0 && found > capacity_ * 1.15) capacity_ = 0;
    }
    if (loss_.excess() <= kLittleLoss) lossKbps_ = std::max(lossKbps_, found);
    const bool more = std::any_of(probes_.begin(), probes_.end(), [&](const Probe& o) { return !o.done && o.kbps > p.kbps; });
    if (found < 0.7 * p.kbps) {
        searching_ = false;
    } else if (searching_ && !more && found < limits_.most) {
        plan(found * 2, now);
    }
}

}  // namespace bro::net::rtc
