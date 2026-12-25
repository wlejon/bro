#pragma once
// Transport-wide congestion control: every packet of a transport has a number,
// whatever stream it is of, and the receiver tells when each one came
// (draft-holmer-rmcat-transport-wide-cc-extensions-01).

#include "net/link.h"
#include "net/rtc/transport/wire.h"

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <vector>

namespace bro::net::rtc {

/// One feedback packet. The statuses are of `base`, `base` + 1 and so on;
/// times are the receiver's, in steps of 250 µs, and begin again every 12 days.
struct TwccFeedback {
    uint32_t sender = 0, media = 0;
    uint16_t base = 0;
    uint8_t number = 0;
    std::vector<std::optional<Micros>> arrivals;

    ByteBuffer write() const;
    /// Those in a compound packet; ones that are not well formed are left out.
    static std::vector<TwccFeedback> parse(ByteView compound);
};

/// The receiving end: notes what comes and says so every so often.
class TwccReceiver {
public:
    static constexpr Micros kEvery = 50'000;

    void received(uint16_t sequence, Micros now);
    /// What is to be sent now, in order; `sender` is a source of ours, `media`
    /// one of the peer's.
    std::vector<TwccFeedback> feedback(uint32_t sender, uint32_t media, Micros now);
    Micros wake() const;  // the largest number when nothing came

private:
    wire::Unwrapper<uint16_t> sequences_;
    std::map<int64_t, Micros> arrivals_;
    std::optional<int64_t> next_;  // the first not told of
    bool fresh_ = false;
    Micros at_ = 0;
    uint8_t number_ = 0;
};

/// What became of one packet that was sent.
struct PacketResult {
    int64_t sequence = 0;
    size_t bytes = 0;
    Micros sentAt = 0;
    std::optional<Micros> arrivedAt;  // by the receiver's clock; nothing when it is lost
    int probe = 0;                    // the probe it was part of; 0 for none
    bool again = false;               // it was told to be lost before
};

/// The sending end: numbers packets, and reads what came of them.
class TwccSender {
public:
    /// The number of a packet of `bytes` that goes out now.
    uint16_t sent(size_t bytes, int probe, Micros now);
    /// In the order they were sent. A packet that was told to be missing and
    /// came after all is told of a second time.
    std::vector<PacketResult> heard(const TwccFeedback& feedback, Micros now);

    size_t inFlight() const { return inFlight_; }  // bytes nothing is known of
    Micros rtt() const { return rtt_; }            // 0 until measured
    /// When the first was sent after the last that was told of; 0 when they
    /// are too few to mean anything.
    Micros oldestUnheard() const;

private:
    struct Sent {
        size_t bytes;
        Micros at;
        int probe;
        bool told = false;     // of its fate
        bool arrived = false;
    };
    std::deque<Sent> sent_;  // from `first_` on
    int64_t first_ = 0;
    uint16_t next_ = 1;
    int64_t nextWhole_ = 1;
    int64_t heardTo_ = 0;  // the first after the last that was told of
    size_t inFlight_ = 0;
    std::optional<Micros> lastTime_;  // of the receiver's, unwrapped
    Micros rtt_ = 0;
};

}  // namespace bro::net::rtc
