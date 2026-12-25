#pragma once
// Holds audio packets back just long enough that they can be played in order
// and on time, however unevenly they arrive.
//
// The delay follows the network: enough for all but one in fifty of the late
// packets. It grows at once when packets come later than it allows for, and
// shrinks slowly.

#include "net/link.h"
#include "net/rtc/transport/wire.h"

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>

namespace bro::net::rtc {

struct JitterConfig {
    uint32_t clockRate = 48000;
    Micros leastDelay = 10'000;
    Micros mostDelay = 400'000;
    size_t mostPackets = 256;
};

struct JitterStats {
    uint64_t played = 0;
    uint64_t lost = 0;    // given up when their time came
    uint64_t late = 0;    // came after that
    uint64_t repeated = 0;
    Micros delay = 0;     // what is allowed for now
};

class AudioJitterBuffer {
public:
    struct Output {
        /// Lost has no payload: the decoder fills in for one packet.
        enum class Kind : uint8_t { Packet, Lost } kind = Kind::Packet;
        uint16_t sequence = 0;
        uint32_t timestamp = 0;
        Micros playAt = 0;
        ByteBuffer payload;
    };

    explicit AudioJitterBuffer(const JitterConfig& config = {});

    void insert(uint16_t sequence, uint32_t timestamp, ByteView payload, Micros now);
    /// The next one whose time has come; ask until there is none.
    std::optional<Output> next(Micros now);
    Micros wake() const;  // when next() will have one, if nothing arrives

    const JitterStats& stats() const { return stats_; }
    size_t size() const { return packets_.size(); }
    void clear();

private:
    struct Packet {
        int64_t timestamp;
        ByteBuffer payload;
    };
    static constexpr Micros kBin = 5'000;

    Micros lengthOf(int64_t ticks) const;
    Micros playAt(int64_t timestamp) const { return base_ + lengthOf(timestamp) + delay_; }
    void measure(int64_t timestamp, Micros now);
    std::optional<int64_t> timestampOfNext() const;

    JitterConfig config_;
    JitterStats stats_;
    wire::Unwrapper<uint16_t> sequences_;
    wire::Unwrapper<uint32_t> timestamps_;
    std::map<int64_t, Packet> packets_;
    std::optional<int64_t> expected_;  // the sequence number to be played next
    int64_t playedTimestamp_ = 0;
    int64_t frame_;  // ticks from one packet to the next

    // Arrival, less the time by the timestamp. The least of late is that of a
    // packet which did not have to wait anywhere.
    std::deque<std::pair<Micros, Micros>> leasts_;  // (arrival, least), rising
    Micros base_ = 0;
    std::array<float, 128> lateness_{};  // how many came how late, fading
    Micros target_;
    Micros delay_;
};

}  // namespace bro::net::rtc
