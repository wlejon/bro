#pragma once

#include "net/rtc/transport/wire.h"

#include <cstddef>
#include <cstdint>

namespace bro::net::rtc {

/// Bits, the highest of each byte first; zeros past the end.
class Bits {
public:
    explicit Bits(ByteView bytes) : bytes_(bytes) {}
    uint32_t take(int count) {
        uint32_t v = 0;
        for (; count > 0; --count, ++at_) {
            const uint32_t bit = at_ / 8 < bytes_.size() ? bytes_[at_ / 8] >> (7 - at_ % 8) & 1u : 0u;
            v = v << 1 | bit;
        }
        return v;
    }
    bool flag() { return take(1) != 0; }
    /// Exp-Golomb, as H.264 has it: ue(v), and se(v).
    uint32_t golomb() {
        int zeros = 0;
        while (zeros < 32 && !past() && !flag()) ++zeros;
        return zeros == 0 ? 0 : zeros > 31 ? UINT32_MAX : (uint32_t{1} << zeros) - 1 + take(zeros);
    }
    int32_t signedGolomb() {
        const uint32_t v = golomb();
        return (v & 1) != 0 ? static_cast<int32_t>(v / 2 + 1) : -static_cast<int32_t>(v / 2);
    }
    /// One of `n` values, the first of them a bit shorter where `n` is no power of two.
    uint32_t oneOf(uint32_t n) {
        int w = 0;
        for (uint32_t x = n; x != 0; x >>= 1) ++w;
        if (w < 2) return 0;
        const uint32_t shorter = (uint32_t{1} << w) - n, v = take(w - 1);
        return v < shorter ? v : (v << 1) - shorter + take(1);
    }
    bool past() const { return at_ > bytes_.size() * 8; }

private:
    ByteView bytes_;
    size_t at_ = 0;
};

}  // namespace bro::net::rtc
