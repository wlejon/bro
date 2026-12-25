#pragma once
// Sound and pictures of one source, played together: the one that would be
// early waits for the other.

#include "net/link.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::net::rtc {

class AvSync {
public:
    /// How long after it was captured a stream would be played, if it waited
    /// for the network alone. The two clocks are not the same, but they differ
    /// by the same for every stream of a source.
    struct Stream {
        uint32_t id = 0;
        std::string source;  // what is played together has the same
        Micros after = 0;
    };

    /// How much longer each has to wait, by its id. Call it a few times a
    /// second; it goes there in small steps, for a jump would be noticed.
    const std::map<uint32_t, Micros>& settle(const std::vector<Stream>& streams) {
        std::map<uint32_t, Micros> next;
        for (const Stream& s : streams) {
            Micros latest = s.after;
            // One that is a second behind is broken, and not to be waited for.
            for (const Stream& o : streams)
                if (o.source == s.source && o.after < s.after + kMost) latest = std::max(latest, o.after);
            const auto had = extra_.find(s.id);
            const Micros was = had == extra_.end() ? 0 : had->second, wanted = latest - s.after;
            // Under 30 ms nobody sees it.
            const Micros step = std::abs(wanted - was) < kUnseen ? 0 : std::clamp(wanted - was, -kStep, kStep);
            next[s.id] = was + step;
        }
        extra_ = std::move(next);
        return extra_;
    }
    Micros extra(uint32_t id) const {
        const auto it = extra_.find(id);
        return it == extra_.end() ? 0 : it->second;
    }

private:
    static constexpr Micros kMost = 1'000'000, kUnseen = 20'000, kStep = 40'000;
    std::map<uint32_t, Micros> extra_;
};

}  // namespace bro::net::rtc
