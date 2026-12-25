#pragma once

#include <cstdint>

namespace bro::util {

/// What a picture's Y, U and V mean.
struct YuvColour {
    enum class Matrix : uint8_t { Bt601, Bt709, Bt2020 };
    enum class Transfer : uint8_t { Sdr, Pq, Hlg };
    Matrix matrix = Matrix::Bt601;
    Transfer transfer = Transfer::Sdr;
    bool wide = false;    // BT.2020's primaries, else BT.709's
    bool full = false;    // black at 0 and white at the top, else 16 to 235 (of eight bits)
    uint8_t depth = 8;    // more: a sample is a uint16_t, its bits the low ones
    int bytes() const { return depth > 8 ? 2 : 1; }
    bool operator==(const YuvColour&) const = default;
};

// An I420 (YUV 4:2:0 planar) frame as tightly-packed RGBA8, in sRGB. `dst`
// must have capacity for width*height*4 bytes. Strides are in bytes.
//
// HDR comes out as SDR: its reference white (203 nits, ITU-R BT.2408) near
// SDR's white, and what is brighter, to 1000 nits, rolled off above it.
// gfx/shaders/video.bk does the same on the GPU, and is what a <video> on the
// page goes through; this is for whoever needs the pixels themselves: a canvas
// or WebGL reading a video, thumbnails, the CPU renderer.
void i420ToRgba(const uint8_t* y, const uint8_t* u, const uint8_t* v,
                int strideY, int strideU, int strideV,
                int width, int height,
                uint8_t* dst, int dstStride, const YuvColour& colour);

// The same of planes whose U and V are halved across and down by the shifts
// given: 1, 0 is 4:2:2 and 0, 0 is 4:4:4.
void yuvToRgba(const uint8_t* y, const uint8_t* u, const uint8_t* v,
               int strideY, int strideU, int strideV,
               int width, int height, int acrossShift, int downShift,
               uint8_t* dst, int dstStride, const YuvColour& colour);

// Same conversion, box-filtered down to dstW x dstH on the way out. For
// thumbnails: converting a 1440p frame in full and then shrinking it costs
// 5 ms and 15 MB per thumbnail, while averaging straight out of the planes
// touches each source pixel once and writes only what is kept.
//
// Downscale only — enlarging works but is a blocky nearest-neighbour result,
// which is not what this is for.
//
// `rotationDegrees` is TrackInfo::rotationDegrees: how far the stored frame
// has to be turned CLOCKWISE to be the right way up. It is applied here, so
// dstW/dstH are the size of the picture the RIGHT WAY UP — at a quarter turn
// that is the swapped pair, and a caller asking for a 128x72 box out of a
// sideways phone clip wants 72x128. Anything that is not a quarter turn is
// treated as no rotation, matching every reader that fills the field.
//
// Applied to the SAMPLING box rather than by a second pass over the output:
// each destination pixel is an unweighted average of a source rectangle, and
// an average does not care which order it walks, so turning the rectangle is
// exact. Rotating the scaled image afterwards would be a second resampling
// and would soften every thumbnail on a phone clip to buy nothing.
void i420ToRgbaScaled(const uint8_t* y, const uint8_t* u, const uint8_t* v,
                      int strideY, int strideU, int strideV,
                      int srcW, int srcH,
                      uint8_t* dst, int dstStride, int dstW, int dstH,
                      int rotationDegrees, const YuvColour& colour);

} // namespace bro::util
