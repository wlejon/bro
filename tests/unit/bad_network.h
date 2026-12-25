#pragma once
// A path through a bad network, made up: loss, loss in bursts, delay, jitter,
// and a narrow place with a queue before it. No socket and no clock of its own.

#include "net/link.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <random>

namespace bro::net::test {

struct PathLimits {
    double loss = 0;       // of 1
    double burst = 1;      // packets lost in a row, on average
    Micros delay = 20'000;
    Micros jitter = 0;     // up to so much more, another for each packet
    double kbps = 0;       // 0: as much as one likes
    Micros queue = 300'000;   // before the narrow place; what finds it full is lost
    bool cut = false;
};

class BadPath {
public:
    PathLimits limits;
    Micros silent = 0;   // the longest time in which all that was sent was lost by chance

    /// When a packet that is sent now arrives, or nothing.
    std::optional<Micros> pass(size_t bytes, Micros now, std::mt19937& random) {
        const auto chance = [&] { return std::uniform_real_distribution<double>(0, 1)(random); };
        if (limits.cut) return std::nullopt;
        Micros out = now;
        if (limits.kbps > 0) {
            const Micros from = std::max(free_, now);
            if (from - now > limits.queue) {
                ++full_;
                return std::nullopt;
            }
            free_ = out = from + static_cast<Micros>(static_cast<double>(bytes) * 8000.0 / limits.kbps);
        }
        if (limits.burst <= 1) {
            losing_ = chance() < limits.loss;
        } else {
            // Two states (Gilbert), so many packets long that the shares come out.
            const double begins = limits.loss / (limits.burst * (1 - limits.loss));
            losing_ = losing_ ? chance() >= 1 / limits.burst : chance() < begins;
        }
        if (losing_) {
            if (!since_) since_ = now;
            return std::nullopt;
        }
        if (since_) silent = std::max(silent, now - *since_);
        since_.reset();
        return out + limits.delay + static_cast<Micros>(chance() * static_cast<double>(limits.jitter));
    }
    uint64_t full() const { return full_; }

private:
    Micros free_ = 0;
    bool losing_ = false;
    std::optional<Micros> since_;   // the first of those lost in a row
    uint64_t full_ = 0;
};

}  // namespace bro::net::test
