#pragma once

// The spaces a surface's numbers can be in, and going from one to another.
//
// A surface is 8 bits a channel, or `wide`: half floats, which hold what lies
// below 0 and above 1 too. Its colours are mixed as the numbers they are, so
// its space says what blending and gradients look like as well. sRGB numbers
// outside 0..1 name the colours beyond sRGB: the curve goes on below 0 as it
// does above, turned about it.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace bro::gfx {

/// Display P3 has sRGB's curve and white. (shaders/draw.bk has these numbers.)
enum class Space : uint8_t { Srgb, DisplayP3, SrgbLinear, DisplayP3Linear };

constexpr bool isLinear(Space s) { return s == Space::SrgbLinear || s == Space::DisplayP3Linear; }
constexpr bool isP3(Space s) { return s == Space::DisplayP3 || s == Space::DisplayP3Linear; }

/// What a surface's pixels are.
struct PixelFormat {
    Space space = Space::Srgb;
    bool wide = false;
    bool operator==(const PixelFormat&) const = default;
    /// RGBA8 in sRGB, as nearly everything is.
    bool plain() const { return space == Space::Srgb && !wide; }
    size_t bytes() const { return wide ? 8 : 4; }   // of a pixel
};

/// The curve undone, and put on again.
inline float decoded(float c) {
    const float v = std::fabs(c);
    return std::copysign(v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f), c);
}
inline float encoded(float c) {
    const float v = std::fabs(c);
    return std::copysign(v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f, c);
}

/// Colours of one format's as another's. To 8 bits they are brought within 0..1.
struct Conversion {
    PixelFormat from, to;

    bool needed() const { return from.space != to.space || (from.wide && !to.wide); }
    /// Three channels not multiplied by alpha.
    void straight(float* rgb) const;
    /// Four, the first three multiplied by the last.
    void multiplied(float* rgba) const {
        const float a = rgba[3];
        if (!(a > 0)) return;
        for (int k = 0; k < 3; ++k) rgba[k] /= a;
        straight(rgba);
        rgba[3] = to.wide ? a : std::min(a, 1.0f);
        for (int k = 0; k < 3; ++k) rgba[k] *= rgba[3];
    }
    /// As shaders/draw.bk's `converted` reads it; 0 when there is nothing to do.
    uint32_t code() const {
        return needed() ? 1u | uint32_t(from.space) << 1 | uint32_t(to.space) << 3 | (to.wide ? 0u : 32u) : 0;
    }
};

// ---- Half floats -------------------------------------------------------------

inline float fromHalf(uint16_t h) {
    // The exponent moved to its place, and put right by a multiplication, which
    // the small ones with none need.
    float v = std::bit_cast<float>(uint32_t(h & 0x7fff) << 13) * 0x1p112f;
    if ((h & 0x7c00) == 0x7c00) v = std::bit_cast<float>(0x7f800000u | uint32_t(h & 0x3ff) << 13);
    return h & 0x8000 ? -v : v;
}

/// The nearest, to an even one between two; what is larger than all is the largest.
inline uint16_t toHalf(float f) {
    uint32_t u = std::bit_cast<uint32_t>(f);
    const uint32_t sign = u >> 16 & 0x8000;
    u &= 0x7fffffff;
    uint32_t out;
    if (u >= 0x477ff000) {
        out = u > 0x7f800000 ? 0x7e00 : 0x7bff;
    } else if (u < 0x38800000) {
        // Too small for an exponent: added to a half, its bits are the last of the sum's.
        out = std::bit_cast<uint32_t>(std::bit_cast<float>(u) + 0.5f) - std::bit_cast<uint32_t>(0.5f);
    } else {
        out = (u - (112u << 23) + 0xfff + (u >> 13 & 1)) >> 13;
    }
    return uint16_t(out | sign);
}

/// `pixels` of four, one after another, as they are.
void toHalves(const float* from, uint16_t* to, size_t pixels);
void fromHalves(const uint16_t* from, float* to, size_t pixels);

/// Pixels multiplied by alpha, RGBA8 or half floats as `format` says, to
/// floats that are not, in the space `to`; and back.
void readStraight(const void* from, PixelFormat format, float* to, Space space, size_t pixels);
void writeMultiplied(const float* from, Space space, void* to, PixelFormat format, size_t pixels);

} // namespace bro::gfx
