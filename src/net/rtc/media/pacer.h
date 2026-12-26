#pragma once
// When packets go out. A picture's packets are spread over part of the time to
// the next one, for a burst of them is lost where a queue is short; sound does
// not wait; and what is sent again goes ahead of what is new.

#include "net/link.h"
#include "net/rtc/media/bandwidth.h"
#include "net/rtc/transport/wire.h"

#include <array>
#include <cstdint>
#include <deque>
#include <optional>

namespace bro::net::rtc {

/// What goes first.
enum class PaceClass : uint8_t { Sound, Again, Picture, Repair };

struct PacedPacket {
    PaceClass kind = PaceClass::Picture;
    uint32_t transceiver = 0;
    uint8_t encoding = 0;
    uint32_t ssrc = 0;
    uint8_t payloadType = 0;
    uint32_t timestamp = 0;
    bool marker = false;
    bool key = false;        // of a key picture
    bool last = false;       // of its picture, when repair packets may follow
    uint16_t again = 0;      // of Again: the number it had
    double priority = 1;     // among pictures
    ByteBuffer payload;
    Micros queuedAt = 0;
    size_t bytes = 0;        // about, with its headers
};

class Pacer {
public:
    /// Faster than the estimate by this much, or a picture would take until
    /// the next one to get out.
    static constexpr double kFaster = 2.5;

    /// `full`: the queue on the way is, and what goes faster than the path
    /// takes it would be lost.
    void setRate(double kbps, bool full) {
        kbps_ = kbps;
        full_ = full;
    }
    void push(PacedPacket packet, Micros now);
    void probe(const ProbePlan& plan);

    struct Next {
        std::optional<PacedPacket> packet;
        size_t padding = 0;  // or bytes that are missing for a probe
        int probe = 0;
    };
    /// What may go now; nothing in it when nothing may. Say with sent() how
    /// large it was, and ask again.
    Next next(Micros now);
    void sent(size_t bytes, int probe, Micros now);
    /// There was nothing to pad with: the probe waits for what comes next.
    void noPadding();
    Micros wake() const;  // the largest number for never

    size_t queued() const { return bytes_; }
    /// How long the queue takes at the rate it goes out.
    Micros queueTime() const;
    void clear(uint32_t transceiver);
    /// What is queued of the pictures before the newest key picture here goes,
    /// or of all when there is none or `keyToo`. Whether it was of all.
    bool dropPictures(uint32_t transceiver, uint8_t encoding, bool keyToo);
    double totalDelay() const { return waited_; }  // seconds, of all packets

private:
    struct Probing {
        ProbePlan plan;
        size_t sent = 0;
        int packets = 0;
        bool begun = false;
    };
    static constexpr size_t kClasses = 4;
    std::deque<PacedPacket>& queueOf(PaceClass c) { return queues_[static_cast<size_t>(c)]; }
    bool empty() const;
    double rate() const;
    template <typename Which> void remove(const Which& which);

    std::array<std::deque<PacedPacket>, kClasses> queues_;
    std::deque<Probing> probes_;
    size_t bytes_ = 0;
    double kbps_ = 300;
    bool full_ = false;
    Micros at_ = 0;       // when the next may go
    double waited_ = 0;
    bool starved_ = false;  // a probe waits for something to send
};

}  // namespace bro::net::rtc
