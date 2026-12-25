#pragma once
// The keys of a telephone as packets of a stream of sound (RFC 4733): one that
// is held is told of every 20 ms, with how long it has been by then, and its
// end is told three times.

#include "net/link.h"
#include "net/rtc/transport/wire.h"

#include <cstdint>
#include <optional>

namespace bro::net::rtc {

struct TonePacket {
    ByteBuffer payload;
    Micros began = 0;     // what its timestamp is of: the same for all of one tone
    bool marker = false;  // its first
};

class ToneSender {
public:
    static constexpr Micros kEvery = 20'000;
    static constexpr int kEnds = 3;

    /// `key`: 0 to 9, 10 for *, 11 for #, 12 to 15 for A to D. One that is
    /// under way ends here.
    void start(uint8_t key, Micros lasts, Micros now);
    /// What is to go out now; ask until there is nothing.
    std::optional<TonePacket> next(uint32_t clockRate, Micros now);
    /// While it sounds, no other sound is sent.
    bool sounding() const { return ends_ < kEnds; }
    void stop() { ends_ = kEnds; }
    Micros wake() const;  // the largest number for never

private:
    uint8_t key_ = 0;
    Micros began_ = 0, lasts_ = 0, at_ = 0;
    bool first_ = false;
    int ends_ = kEnds;  // told so often
};

}  // namespace bro::net::rtc
