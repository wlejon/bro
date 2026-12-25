#pragma once

// The arithmetic of a pixel on the CPU: what colour a shader has at a point and
// how a blend mixes two. shaders/draw.bk says the same for the GPU.

#include "gfx/display_list.h"

#include <utility>
#include <vector>

namespace bro::gfx {

struct Px {
    float r = 0, g = 0, b = 0, a = 0;   // multiplied by a
    Px operator*(float k) const { return {r * k, g * k, b * k, a * k}; }
    Px operator+(const Px& o) const { return {r + o.r, g + o.g, b + o.b, a + o.a}; }
};
inline Px mix(const Px& p, const Px& q, float t) { return p * (1 - t) + q * t; }
inline Px premultiplied(const Color& c) { return {c.r * c.a, c.g * c.a, c.b * c.a, c.a}; }

inline Px converted(const Conversion& change, const Px& p) {
    float v[4] = {p.r, p.g, p.b, p.a};
    change.multiplied(v);
    return {v[0], v[1], v[2], v[3]};
}

/// `s` put onto `d` where all of the pixel is covered; `wide` where colours may
/// be outside 0..1.
Px blend(Blend mode, const Px& s, const Px& d, bool wide = false);

/// A fill made ready to be read along rows of pixels.
class Shading {
public:
    /// `format`: of the list the fill is in, which an image is converted to.
    explicit Shading(const Fill& fill, PixelFormat format = {});
    /// The colour everywhere, if it has but one.
    bool flat() const { return flat_; }
    Px color() const { return color_; }
    /// The colours at the centres of `n` pixels from (x, y).
    void row(int x, int y, int n, Px* out) const;
    /// Those of an image laid down as it is, a whole pixel for a pixel: its own
    /// bytes, multiplied by alpha. Null when it is laid any other way.
    const uint8_t* bytes(int x, int y, int n) const;

private:
    void unconverted(int x, int y, int n, Px* out) const;   // row() of what is not flat
    template <typename Texel> void along(const Texel* pixels, int x, int y, int n, Px* out) const;
    std::pair<int, int> ends(bool down) const;
    Px at(Point p) const;
    Px gradient(float t) const;
    Px sample(Point p) const;
    Px texel(int x, int y) const;

    const Fill& fill_;
    bool flat_ = true;
    Px color_;
    std::vector<Px> stops_;   // as they are mixed
    // The image, or the level of its chain that is read.
    const uint8_t* pixels_ = nullptr;
    const uint16_t* halves_ = nullptr;   // or these, of a wide one
    Conversion change_;
    bool changed_ = false;
    int width_ = 0, height_ = 0;
    bool premultiplied_ = true;
    float kx_ = 1, ky_ = 1;   // from the image's pixels to the level's
    std::shared_ptr<const void> hold_;
};

/// The Gaussian's integral from minus infinity.
inline float gaussian(float x) { return 0.5f * std::erfc(-x * 0.70710678f); }
/// How far along [0, 1) `t` is under a tile rule; negative where there is nothing.
float tiled(Tile tile, float t);

} // namespace bro::gfx
