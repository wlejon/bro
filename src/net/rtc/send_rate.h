#pragma once
// How much video to send, by what the receiver reports: less when packets are
// lost or a queue builds up on the way, carefully more otherwise.

#include "net/link.h"

#include <algorithm>

namespace bro::net::rtc {

class SendRate {
public:
    static constexpr double kLeast = 50, kFirst = 600, kMost = 20'000;  // kbit/s

    double kbps() const { return kbps_; }

    /// Of one report: the share of packets lost, the time there and back (0
    /// when not known) and what was sent since the report before.
    void report(double lost, Micros rtt, double sentKbps, double mostKbps) {
        bool queues = false;
        if (rtt > 0) {
            // The least of late is the way without a queue; it is let rise, for
            // a way may change.
            least_ = least_ == 0 ? rtt : std::min(rtt, least_ + least_ / 50 + 200);
            queues = rtt > least_ * 3 / 2 + 40'000;
        }
        if (lost > 0.1) {
            kbps_ *= 1 - 0.5 * std::min(lost, 1.0);
        } else if (queues) {
            kbps_ = std::min(kbps_, std::max(sentKbps, kbps_ / 2)) * 0.85;
        } else if (lost < 0.02 && sentKbps > kbps_ * 0.6) {
            // Only what is used shows that more would pass.
            kbps_ = kbps_ * 1.12 + 10;
        }
        kbps_ = std::clamp(kbps_, kLeast, std::max(kLeast, std::min(mostKbps, kMost)));
    }

private:
    double kbps_ = kFirst;
    Micros least_ = 0;
};

}  // namespace bro::net::rtc
