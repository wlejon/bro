#pragma once

// How two pixels mix (CSS Compositing 1), written to be read inside a loop: with
// a mode known when it is compiled, blendOf() is that mode's sum and nothing else.

#include "gfx/shade.h"

#include <algorithm>
#include <cmath>

namespace bro::gfx {

namespace mixing {

inline float lum(const float* c) { return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]; }
inline float sat(const float* c) { return std::max({c[0], c[1], c[2]}) - std::min({c[0], c[1], c[2]}); }

inline void setSat(const float* c, float s, float* out) {
    const float lo = std::min({c[0], c[1], c[2]}), hi = std::max({c[0], c[1], c[2]});
    for (int k = 0; k < 3; ++k) out[k] = hi > lo ? (c[k] - lo) * s / (hi - lo) : 0;
}

// Of colours multiplied by `a`, brought back within it.
inline void setLum(const float* c, float l, float a, float* out) {
    const float d = l - lum(c);
    for (int k = 0; k < 3; ++k) out[k] = c[k] + d;
    const float lo = std::min({out[0], out[1], out[2]}), hi = std::max({out[0], out[1], out[2]});
    for (int k = 0; k < 3; ++k) {
        if (lo < 0 && l != lo) out[k] = l + (out[k] - l) * l / (l - lo);
        if (hi > a && hi != l) out[k] = l + (out[k] - l) * (a - l) / (hi - l);
        out[k] = std::max(out[k], 0.0f);
    }
}

inline float softLight(float s, float d, float sa, float da) {
    const float rest = s * (1 - da) + d * (1 - sa);
    if (!(da > 0)) return rest;
    const float b = d / da, k = 2 * s - sa;   // the backdrop's own colour; how far the source is from middle grey
    const float to = 4 * b <= 1 ? ((16 * b - 12) * b + 4) * b : std::sqrt(b);
    return rest + d * sa + da * k * (k <= 0 ? b * (1 - b) : to - b);
}

inline float separable(Blend mode, float s, float d, float sa, float da) {
    switch (mode) {
        case Blend::Screen: return s + d - s * d;
        case Blend::Multiply: return s * (1 - da) + d * (1 - sa) + s * d;
        case Blend::Overlay:
            return s * (1 - da) + d * (1 - sa) + (2 * d <= da ? 2 * s * d : sa * da - 2 * (da - d) * (sa - s));
        case Blend::HardLight:
            return s * (1 - da) + d * (1 - sa) + (2 * s <= sa ? 2 * s * d : sa * da - 2 * (da - d) * (sa - s));
        case Blend::Darken: return s + d - std::max(s * da, d * sa);
        case Blend::Lighten: return s + d - std::min(s * da, d * sa);
        case Blend::Difference: return s + d - 2 * std::min(s * da, d * sa);
        case Blend::Exclusion: return s + d - 2 * s * d;
        case Blend::ColorDodge: {
            if (d <= 0) return s * (1 - da);
            const float k = sa - s;
            if (k <= 0) return s + d * (1 - sa);
            return sa * std::min(da, d * sa / k) + s * (1 - da) + d * (1 - sa);
        }
        case Blend::ColorBurn:
            if (d >= da) return s * (1 - da) + d;
            if (s <= 0) return d * (1 - sa);
            return sa * std::max(0.0f, da - (da - d) * sa / s) + s * (1 - da) + d * (1 - sa);
        case Blend::SoftLight: return softLight(s, d, sa, da);
        default: return s;
    }
}

} // namespace mixing

inline Px blendOf(Blend mode, const Px& s, const Px& d) {
    using namespace mixing;
    switch (mode) {
        case Blend::Clear: return {};
        case Blend::Src: return s;
        case Blend::Dst: return d;
        case Blend::SrcOver: return s + d * (1 - s.a);
        case Blend::DstOver: return d + s * (1 - d.a);
        case Blend::SrcIn: return s * d.a;
        case Blend::DstIn: return d * s.a;
        case Blend::SrcOut: return s * (1 - d.a);
        case Blend::DstOut: return d * (1 - s.a);
        case Blend::SrcATop: return s * d.a + d * (1 - s.a);
        case Blend::DstATop: return d * s.a + s * (1 - d.a);
        case Blend::Xor: return s * (1 - d.a) + d * (1 - s.a);
        case Blend::Plus: {
            const Px p = s + d;
            return {std::min(p.r, 1.0f), std::min(p.g, 1.0f), std::min(p.b, 1.0f), std::min(p.a, 1.0f)};
        }
        case Blend::Hue: case Blend::Saturation: case Blend::Color: case Blend::Luminosity: {
            const float S[3] = {s.r, s.g, s.b}, D[3] = {d.r, d.g, d.b};
            const float both = s.a * d.a;
            const float sd[3] = {s.r * d.a, s.g * d.a, s.b * d.a}, ds[3] = {d.r * s.a, d.g * s.a, d.b * s.a};
            float t[3], o[3];
            if (mode == Blend::Hue) {
                setSat(sd, sat(ds), t);
                setLum(t, lum(ds), both, o);
            } else if (mode == Blend::Saturation) {
                setSat(ds, sat(sd), t);
                setLum(t, lum(ds), both, o);
            } else if (mode == Blend::Color) {
                setLum(sd, lum(ds), both, o);
            } else {
                setLum(ds, lum(sd), both, o);
            }
            for (int k = 0; k < 3; ++k) o[k] += S[k] * (1 - d.a) + D[k] * (1 - s.a);
            return {o[0], o[1], o[2], s.a + d.a - both};
        }
        default:
            return {separable(mode, s.r, d.r, s.a, d.a), separable(mode, s.g, d.g, s.a, d.a),
                    separable(mode, s.b, d.b, s.a, d.a), s.a + d.a - s.a * d.a};
    }
}

/// The same where colours may be outside 0..1 (`wide`): a sum of two is as
/// bright as it is.
template <bool wide> inline Px blendIn(Blend mode, const Px& s, const Px& d) {
    if constexpr (wide) {
        if (mode == Blend::Plus) {
            Px p = s + d;
            p.a = std::min(p.a, 1.0f);
            return p;
        }
    }
    return blendOf(mode, s, d);
}

} // namespace bro::gfx
