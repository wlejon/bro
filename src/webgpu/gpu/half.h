#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::webgpu {

/// IEEE half of `v`, rounded to nearest even; `v` finite and within its range.
inline uint16_t toHalf(double v) {
    const uint16_t sign = std::signbit(v) ? 0x8000 : 0;
    const double a = std::fabs(v);
    if (a == 0.0) return sign;
    int exponent = 0;
    std::frexp(a, &exponent);
    exponent = std::max(exponent - 1, -14);
    const auto bits = static_cast<uint32_t>(std::nearbyint(std::ldexp(a, 10 - exponent)));   // 10 fraction bits
    // A normal number's leading one adds itself to the exponent field, as a round up to the next power does.
    return static_cast<uint16_t>(sign + (static_cast<uint32_t>(exponent + 14) << 10) + bits);
}

inline float fromHalf(uint16_t h) {
    const int exponent = (h >> 10) & 0x1F;
    const float fraction = static_cast<float>(h & 0x3FF);
    const float sign = h & 0x8000 ? -1.0f : 1.0f;
    if (exponent == 31) return fraction == 0.0f ? sign * INFINITY : NAN;
    return sign * (exponent == 0 ? std::ldexp(fraction, -24) : std::ldexp(fraction + 1024.0f, exponent - 25));
}

} // namespace bro::webgpu
