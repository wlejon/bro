#pragma once
// How much a path carries, by what became of the packets sent over it.
//
// Three things are watched, and the least of what they say is what may be sent:
//   delay   packets that come further apart than they were sent stand in a
//           queue, which is growing (draft-ietf-rmcat-gcc)
//   loss    more of it than the path has at a lower rate is of our making. What
//           it has always, as radio does, is not answered by sending less.
//   probes  a short burst says at once what growing step by step would take
//           half a minute to find
//
// A peer that has no transport-wide feedback is judged by its receiver reports.

#include "net/link.h"
#include "net/rtc/media/twcc.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <vector>

namespace bro::net::rtc {

/// Bytes over the last while, as a rate.
class RateWindow {
public:
    explicit RateWindow(Micros length) : length_(length) {}
    void add(size_t bytes, Micros at);
    /// kbit/s; nullopt before there is enough of it.
    std::optional<double> kbps(Micros now) const;
    void clear();

private:
    struct One {
        Micros at;
        size_t bytes;
    };
    Micros length_;
    std::deque<One> all_;
    size_t bytes_ = 0;
};

/// Whether a queue grows on the way, from when packets were sent and came.
class DelayTrend {
public:
    enum class State : uint8_t { Normal, Overusing, Underusing };

    State add(Micros sentAt, Micros arrivedAt);
    State state() const { return state_; }
    double slope() const { return slope_; }  // ms of delay for a ms of time
    void reset();

private:
    struct Group {
        Micros firstSent = 0, lastSent = 0, lastArrived = 0;
        bool any = false;
    };
    struct Point {
        double at, delay;  // ms
    };
    void grown(double sentApart, double delay, Micros arrivedAt);

    Group group_, before_;
    std::deque<Point> points_;
    Micros begun_ = 0;
    double sum_ = 0, smooth_ = 0;
    int count_ = 0;
    double slope_ = 0, lastSlope_ = 0;
    double threshold_ = 12.5;
    Micros thresholdAt_ = 0;
    double overFor_ = 0;
    int overCount_ = 0;
    State state_ = State::Normal;
};

/// Loss that is there whatever is sent, told apart from loss by sending too much.
class LossJudge {
public:
    void add(const std::vector<PacketResult>& results, Micros now);
    /// The share lost beyond the path's own, as far as it is surely so.
    double excess() const { return excess_; }
    double share() const { return share_; }      // of all, of the last two seconds
    double burst() const { return burst_; }      // packets lost in a row, usually

private:
    struct Second {
        Micros from = 0;
        int packets = 0, lost = 0, runs = 0;
    };
    std::deque<Second> seconds_;
    bool lastLost_ = false;
    double excess_ = 0, share_ = 0, burst_ = 1;
};

/// A burst to be sent at `kbps`, by packets marked with `id`.
struct ProbePlan {
    int id = 0;
    double kbps = 0;
    size_t leastBytes = 0;
    int leastPackets = 5;
};

struct BandwidthLimits {
    double least = 30, first = 300, most = 20'000;  // kbit/s
};

class Bandwidth {
public:
    explicit Bandwidth(BandwidthLimits limits = {});

    /// `most`: more than this nobody would send.
    void setMost(double kbps);
    /// `used`: what is being sent is as much as may be, or near it.
    void setUsed(bool used) { used_ = used; }

    void feedback(const std::vector<PacketResult>& results, Micros rtt, Micros now);
    /// Of a receiver report: counted only until there is feedback.
    void report(double lost, Micros rtt, double sentKbps);
    /// `oldest`: when the oldest packet was sent of which nothing was heard, 0 for none.
    void tick(Micros oldest, Micros now);
    /// Another way was taken, of which nothing is known.
    void routeChanged(Micros now);

    double kbps() const { return kbps_; }
    double loss() const { return heard_ ? loss_.share() : reportedLoss_; }
    double lossBurst() const { return loss_.burst(); }
    Micros rtt() const { return rtt_; }
    std::optional<double> received(Micros now) const { return acked_.kbps(now + shift_); }
    DelayTrend::State state() const { return trend_.state(); }
    /// The queue on the way is full, or fills.
    bool full() const;
    bool heard() const { return heard_; }

    /// Bursts to send, when there is padding to make them of.
    std::vector<ProbePlan> probes(Micros now);

private:
    struct Probe {
        int id;
        double kbps;
        size_t leastBytes;
        size_t bytes = 0, firstArrivedBytes = 0, lastSentBytes = 0;
        int packets = 0;
        Micros at = 0;
        Micros firstSent = 0, lastSent = 0, firstArrived = 0, lastArrived = 0;
        bool done = false;
    };
    void plan(double kbps, Micros now);
    void probed(const PacketResult& result, Micros now);
    void byDelay(Micros now);
    void byLoss(Micros now);
    void settle();

    BandwidthLimits limits_;
    double kbps_, delayKbps_, lossKbps_;
    DelayTrend trend_;
    LossJudge loss_;
    RateWindow acked_{500'000};
    Micros shift_ = 0;       // from our clock to the receiver's
    Micros rtt_ = 0;
    bool heard_ = false, used_ = true;

    // The rate by delay
    Micros raisedAt_ = 0, loweredAt_ = 0, lossAt_ = 0;
    double capacity_ = 0;     // where it was too much before; 0 when unknown
    double before_ = 0;       // the last fall
    Micros unsureSince_ = 0;  // loss that is neither little nor much
    Micros silentAt_ = 0;     // when it was last lowered because nothing comes back

    // Probing
    std::vector<ProbePlan> plans_;
    std::deque<Probe> probes_;
    int nextProbe_ = 1;
    Micros probedAt_ = 0;
    bool searching_ = true;     // at the start: on, as long as each finds more

    // By reports alone
    double reportedLoss_ = 0;
    Micros leastRtt_ = 0;
};

}  // namespace bro::net::rtc
