#include "net/rtc/session/sctp_congestion.h"

#include <algorithm>

namespace bro::net::rtc {

namespace {

constexpr double kBeginning = 2.9;       // times what fits, until the path is full: it doubles each round
constexpr double kGrows = 1.25;          // less than this from one round to the next is no growth
constexpr std::array<double, 8> kPhases{1.25, 0.9, 1.1, 1.1, 1.1, 1.1, 1.1, 1.1};   // a round each
constexpr double kForget = 5'000;        // of the least round trip, two windows of this
constexpr double kMuchLost = 0.15;       // of a round
constexpr double kLostInQueue = 0.02;    // with a queue there

}  // namespace

double SctpCongestion::rate() const { return *std::max_element(rates_.begin(), rates_.end()); }

SctpCongestion::Sent SctpCongestion::sent(size_t inFlight, double now) {
    if (inFlight == 0) firstAt_ = deliveredAt_ = now;
    return {now, firstAt_, deliveredAt_, delivered_, limitedUntil_ > delivered_};
}

void SctpCongestion::measure(const Told& told, double now) {
    if (told.roundTrip >= 0) {
        if (now - leastSince_ > kForget) {
            leastSince_ = now;
            leastWas_ = least_;
            least_ = kUnknown;
        }
        least_ = std::min(least_, std::max(told.roundTrip, 0.01));
        roundLeast_ = std::min(roundLeast_, told.roundTrip);
    }
    const Sent& s = *told.newest;
    // What came in together was not all delivered in that instant: the
    // sending of it took its time, too.
    const double took = std::max(s.at - s.first, now - s.deliveredAt);
    firstAt_ = s.at;
    if (took <= 0 || took < leastRoundTrip() * 0.99) return;
    const double measured = static_cast<double>(delivered_ - s.delivered) / took;
    if (s.limited && measured < rate()) return;
    if (slotRound_ != round_) {
        slotRound_ = round_;
        slot_ = (slot_ + 1) % rates_.size();
        rates_[slot_] = 0;
    }
    rates_[slot_] = std::max(rates_[slot_], measured);
}

void SctpCongestion::endRound(bool limited) {
    const double lost = static_cast<double>(roundLost_), all = lost + static_cast<double>(roundAcked_);
    const double share = all > 0 ? lost / all : 0;
    const bool queue = roundLeast_ != kUnknown && roundLeast_ > leastRoundTrip() * 1.25 + 5;
    const bool tooMuch = roundLost_ >= 3 * mtu_ && (share > kMuchLost || (queue && share > kLostInQueue));
    roundAcked_ = roundLost_ = 0;
    roundLeast_ = kUnknown;
    if (tooMuch) most_ = std::min(most_, window_) * 0.7;
    else if (most_ != kUnknown) most_ = most_ > 4 * window_ ? kUnknown : most_ * 1.15;

    if (full_) {
        phase_ = (phase_ + 1) % kPhases.size();
        return;
    }
    if (tooMuch) {
        full_ = true;
    } else if (!limited) {
        if (rate() >= fullRate_ * kGrows) {
            fullRate_ = rate();
            fullRounds_ = 0;
        } else if (++fullRounds_ >= 3) {
            full_ = true;
        }
    }
    if (full_) phase_ = 1;   // there is a queue to get rid of
}

void SctpCongestion::told(const Told& told, double now) {
    delivered_ += told.acked;
    if (told.acked > 0) {
        deliveredAt_ = now;
        timeouts_ = 0;
    }
    roundAcked_ += told.acked;
    roundLost_ += told.lost;
    if (told.newest) {
        measure(told, now);
        if (told.newest->delivered >= roundEnd_) {
            ++round_;
            roundEnd_ = delivered_;
            endRound(told.newest->limited);
        }
    }
    if (told.acked == 0) return;

    const double more = window_ + static_cast<double>(told.acked), fits = rate() * leastRoundTrip();
    if (!(fits > 0) || leastRoundTrip() == kUnknown) {
        window_ = more;
    } else if (!full_) {
        if (window_ < fits * kBeginning) window_ = more;
    } else {
        window_ = std::min(more, fits * kPhases[phase_] + 3.0 * static_cast<double>(mtu_));
    }
    window_ = std::max(std::min(window_, most_), 4.0 * static_cast<double>(mtu_));
}

void SctpCongestion::rested() {
    window_ = std::max(std::min(window_, 10.0 * static_cast<double>(mtu_)), window_ / 2);
}

void SctpCongestion::timedOut() {
    window_ = static_cast<double>(mtu_);
    if (++timeouts_ < 2) return;
    // Nothing has come through for long: what was known is of another path.
    rates_.fill(0);
    least_ = leastWas_ = most_ = kUnknown;
    full_ = false;
    fullRate_ = 0;
    fullRounds_ = 0;
}

}  // namespace bro::net::rtc
