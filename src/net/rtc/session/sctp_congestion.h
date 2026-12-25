#pragma once
// How much of an association's data may be on its way at once.
//
// The path is measured: how fast it delivers, and how long its round trip is
// with no queue in it. The window is what fits between the two, and now and
// then a little more, to see whether the path has become faster, and a little
// less, so that the queue this made goes away and the round trip is seen
// again. A packet lost by chance therefore changes nothing. Many lost in one
// round, or some while there is a queue, make the window smaller.
//
// Times are in milliseconds, amounts in bytes.

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace bro::net::rtc {

class SctpCongestion {
public:
    /// What was so when a chunk was sent; it stays with the chunk.
    struct Sent {
        double at = 0;
        double first = 0;        // when the one was sent that was then the newest delivered
        double deliveredAt = 0;
        uint64_t delivered = 0;  // in all
        bool limited = false;    // there was less to send than the window let through
    };
    /// What one SACK told.
    struct Told {
        size_t acked = 0, lost = 0;
        const Sent* newest = nullptr;   // the newest chunk it was the first to tell of, if that was sent once
        double roundTrip = -1;          // of the same one
    };

    explicit SctpCongestion(size_t mtu) : mtu_(mtu), window_(10.0 * static_cast<double>(mtu)) {}

    size_t window() const { return static_cast<size_t>(window_); }
    Sent sent(size_t inFlight, double now);
    void told(const Told& told, double now);
    /// All that is to be sent is on its way, and more would have been let through.
    void nothingMore(size_t inFlight) { limitedUntil_ = delivered_ + inFlight; }
    /// Nothing was sent for a while.
    void rested();
    void timedOut();

    /// Of the path, in bytes a millisecond; 0 before it is known.
    double rate() const;
    double leastRoundTrip() const { return least_ < leastWas_ ? least_ : leastWas_; }

private:
    static constexpr double kUnknown = std::numeric_limits<double>::infinity();

    void measure(const Told& told, double now);
    void endRound(bool limited);

    size_t mtu_;
    double window_;
    double most_ = kUnknown;    // after too much was lost

    uint64_t delivered_ = 0;
    double deliveredAt_ = 0, firstAt_ = 0;
    uint64_t limitedUntil_ = 0;

    std::array<double, 10> rates_{};   // the best of each of the last rounds that say anything
    size_t slot_ = 0;
    uint64_t slotRound_ = 0;
    double least_ = kUnknown, leastWas_ = kUnknown, leastSince_ = 0;

    uint64_t round_ = 0, roundEnd_ = 0;
    size_t roundAcked_ = 0, roundLost_ = 0;
    double roundLeast_ = kUnknown;

    bool full_ = false;         // the path has been filled once
    double fullRate_ = 0;
    int fullRounds_ = 0;
    size_t phase_ = 0;
    int timeouts_ = 0;
};

}  // namespace bro::net::rtc
