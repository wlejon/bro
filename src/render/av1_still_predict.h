#pragma once

// AV1's intra predictors, as a decoder makes them, with the edge filter off.

#include <cstdint>

namespace bro::render::av1 {

enum Mode : uint8_t {
    kDc,
    kV,
    kH,
    kD45,
    kD135,
    kD113,
    kD157,
    kD203,
    kD67,
    kSmooth,
    kSmoothV,
    kSmoothH,
    kPaeth,
    kCfl,   // chroma from luma; chroma blocks only
};
constexpr int kLumaModes = 13;
inline bool isDirectional(int mode) { return mode >= kV && mode <= kD67; }

// The pixels round a block: corner()[1 + i] along the top and to the right of
// it, corner()[-1 - i] down the left side and below it, 2n each way.
struct Edges {
    uint16_t pixels[64 + 1 + 64];
    bool left = false;
    bool top = false;

    uint16_t* corner() { return pixels + 64; }
    const uint16_t* corner() const { return pixels + 64; }
};

// `block` is the block's first pixel. toRight and below are how many pixels
// may be read from the block's own left and top edges on (the tile's end);
// past them the last one repeats.
void readEdges(Edges& e, const uint16_t* block, int stride, int n, bool haveLeft, bool haveTop, bool topRight,
               bool bottomLeft, int toRight, int below, int bitDepth);

// Any mode but kCfl; `delta` is -3..3, for a directional mode.
void predict(const Edges& e, int mode, int delta, int n, int bitDepth, uint16_t* dst, int stride);

// Luma less its mean, in eighths, at a chroma block's own resolution.
void lumaForChroma(const uint16_t* luma, int stride, int n, bool halved, int16_t* ac);
// The DC prediction already in dst, moved with luma by alpha / 8.
void addLuma(const int16_t* ac, int alpha, int n, int bitDepth, uint16_t* dst, int stride);

}  // namespace bro::render::av1
