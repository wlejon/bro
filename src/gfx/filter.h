#pragma once

// Pictures made from pictures: what a layer passes through on its way back
// (CSS filter and backdrop-filter, SVG <filter>, canvas shadows). A filter is a
// node with the nodes it reads; a null one is the layer itself. Lengths are in
// the units of the layer's transform.

#include "gfx/paint.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <vector>

namespace bro::gfx {

constexpr float kMaxBlurSigma = 256.0f;

inline float sanitizeBlurSigma(float s) {
    return (std::isfinite(s) && s >= 1e-3f) ? std::min(s, kMaxBlurSigma) : 0.0f;
}

struct Filter;
using FilterRef = std::shared_ptr<const Filter>;

struct Filter {
    enum class Kind : uint8_t {
        Blur,           // p0, p1: the deviations in x and y; tile: beyond the edge
        Offset,         // p0, p1
        ColorMatrix,    // values: 4 rows of 5, on colours not multiplied by alpha, offsets in 0..1
        Table,          // table: 256 entries for each of r, g, b, a, on colours not multiplied by alpha
        ToLinear,       // sRGB decoded
        ToSrgb,         // and encoded
        Flood,          // color
        Paint,          // shader
        Merge,          // in: any number, the first at the bottom
        Blend,          // in: the backdrop, then what goes on it; blend
        Arithmetic,     // in: the same two; p0..p3: k1 (both), k2 (what goes on it), k3 (the backdrop), k4
        Shadow,         // p0, p1: offset; p2, p3: deviations; color; only: without the picture itself
        Erode,          // p0, p1: radii
        Dilate,
        Turbulence,     // p0, p1: frequencies; p2: octaves; p3: seed; p4, p5: the size it repeats by, or 0; only: fractal noise
        Repeat,         // from: the part of `in` repeated over all there is
        Displace,       // in: the picture, then the map; p0: scale; p1, p2: the map's channel for x and y
        Diffuse,        // light; p0: surface scale; p1: the constant; color
        Specular,       // and p2: the exponent
        Crop,           // only what lies in `crop`
        Convolve,       // values: a kernel of p0 by p1, turned half round over the pixel at p2, p3 of it; p4: what the sum is
                        // multiplied by; p5: added, by the alpha; tile: beyond the edges of `from`; only: alpha as it was
    };
    struct Light {
        enum class Kind : uint8_t { Distant, Point, Spot };
        Kind kind = Kind::Distant;
        std::array<float, 3> at{};       // Distant: the direction to it
        std::array<float, 3> target{};   // Spot
        float exponent = 1;
        float cone = 90;                 // degrees
    };

    Kind kind = Kind::Offset;
    std::vector<FilterRef> in;           // nothing: the layer
    std::optional<Rect> crop;            // the result cut to this
    std::array<float, 6> p{};
    Tile tile = Tile::None;
    Color color;
    bool linear = false;                 // `color` is sRGB decoded, as a filter that works so reads it
    gfx::Blend blend = gfx::Blend::SrcOver;
    bool only = false;
    std::vector<float> values;
    std::vector<uint8_t> table;
    ShaderRef shader;
    Rect from;
    Light light;

    /// Where it draws, given a source that covers `r`.
    Rect reach(const Rect& r) const;
    /// What it reads of the source to draw `r`. `pixel` is the size of one.
    Rect needs(Rect r, float pixel) const;
};

} // namespace bro::gfx
