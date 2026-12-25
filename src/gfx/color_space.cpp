#include "gfx/color_space.h"

namespace bro::gfx {

namespace {

using Rows = float[3][3];
constexpr Rows kToP3 = {{0.8224620f, 0.1775380f, 0}, {0.0331942f, 0.9668058f, 0}, {0.0170826f, 0.0723974f, 0.9105199f}};
constexpr Rows kFromP3 = {{1.2249402f, -0.2249402f, 0}, {-0.0420570f, 1.0420570f, 0}, {-0.0196376f, -0.0786360f, 1.0982736f}};

} // namespace

void Conversion::straight(float* rgb) const {
    if (from.space != to.space) {
        const bool turned = isP3(from.space) != isP3(to.space);
        if (!isLinear(from.space) && (turned || isLinear(to.space)))
            for (int k = 0; k < 3; ++k) rgb[k] = decoded(rgb[k]);
        if (turned) {
            const Rows& m = isP3(to.space) ? kToP3 : kFromP3;
            const float c[3] = {rgb[0], rgb[1], rgb[2]};
            for (int k = 0; k < 3; ++k) rgb[k] = m[k][0] * c[0] + m[k][1] * c[1] + m[k][2] * c[2];
        }
        if (!isLinear(to.space) && (turned || isLinear(from.space)))
            for (int k = 0; k < 3; ++k) rgb[k] = encoded(rgb[k]);
    }
    if (!to.wide)
        for (int k = 0; k < 3; ++k) rgb[k] = std::clamp(rgb[k], 0.0f, 1.0f);
}

void toHalves(const float* from, uint16_t* to, size_t pixels) {
    for (size_t k = 0; k < pixels * 4; ++k) to[k] = toHalf(from[k]);
}

void fromHalves(const uint16_t* from, float* to, size_t pixels) {
    for (size_t k = 0; k < pixels * 4; ++k) to[k] = fromHalf(from[k]);
}

void readStraight(const void* from, PixelFormat format, float* to, Space space, size_t pixels) {
    const Conversion change{format, {space, true}};
    const bool needed = change.needed();
    const auto* const bytes = static_cast<const uint8_t*>(from);
    const auto* const halves = static_cast<const uint16_t*>(from);
    for (size_t p = 0; p < pixels; ++p, to += 4) {
        for (size_t k = 0; k < 4; ++k) to[k] = format.wide ? fromHalf(halves[p * 4 + k]) : float(bytes[p * 4 + k]) / 255;
        if (!(to[3] > 0)) {
            to[0] = to[1] = to[2] = to[3] = 0;
            continue;
        }
        for (size_t k = 0; k < 3; ++k) to[k] /= to[3];
        if (needed) change.straight(to);
    }
}

void writeMultiplied(const float* from, Space space, void* to, PixelFormat format, size_t pixels) {
    // (From wide: into 8 bits it is brought within them.)
    const Conversion change{{space, true}, format};
    const bool needed = change.needed();
    auto* const bytes = static_cast<uint8_t*>(to);
    auto* const halves = static_cast<uint16_t*>(to);
    for (size_t p = 0; p < pixels; ++p, from += 4) {
        const float a = std::isnan(from[3]) ? 0 : std::clamp(from[3], 0.0f, 1.0f);
        float c[3];
        for (int k = 0; k < 3; ++k) c[k] = std::isfinite(from[k]) ? from[k] : 0;
        if (needed) change.straight(c);
        for (size_t k = 0; k < 4; ++k) {
            const float v = k < 3 ? c[k] * a : a;
            if (format.wide) halves[p * 4 + k] = toHalf(v);
            else bytes[p * 4 + k] = uint8_t(v * 255 + 0.5f);
        }
    }
}

} // namespace bro::gfx
