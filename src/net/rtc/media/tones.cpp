#include "net/rtc/media/tones.h"

#include <algorithm>
#include <limits>

namespace bro::net::rtc {

namespace {

constexpr uint32_t kVolume = 10;  // dB below the loudest

}  // namespace

void ToneSender::start(uint8_t key, Micros lasts, Micros now) {
    key_ = key;
    began_ = now;
    lasts_ = std::max(lasts, kEvery);
    at_ = now + kEvery;
    first_ = true;
    ends_ = 0;
}

std::optional<TonePacket> ToneSender::next(uint32_t clockRate, Micros now) {
    if (!sounding() || now < at_) return std::nullopt;
    const Micros been = std::min(at_ - began_, lasts_);
    const bool end = been == lasts_;
    TonePacket p;
    p.began = began_;
    p.marker = first_;
    first_ = false;
    wire::add8(p.payload, key_);
    wire::add8(p.payload, (end ? 0x80u : 0u) | kVolume);
    // (Sixteen bits hold 1.3 s at 48 kHz; a longer tone stays at the most.)
    wire::add16(p.payload, static_cast<uint32_t>(std::min<int64_t>(been * clockRate / 1'000'000, 0xFFFF)));
    if (end) ++ends_;
    else at_ = std::min(at_ + kEvery, began_ + lasts_);
    return p;
}

Micros ToneSender::wake() const { return sounding() ? at_ : std::numeric_limits<Micros>::max(); }

}  // namespace bro::net::rtc
