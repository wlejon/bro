#pragma once

// AV1's block transforms. The inverse is the one every decoder runs, to the
// bit; the forward is its transpose, taken from the inverse itself.
//
// Coefficients of an n x n block are stored by column: index x * n + y, x the
// horizontal frequency.

#include <cstdint>

namespace bro::render::av1 {

enum class TxType : uint8_t {   // vertical, then horizontal
    DctDct,
    AdstDct,
    DctAdst,
    AdstAdst,
    Identity,
};

// Sizes are 0..3 for 4, 8, 16, 32.
// `scale` out: what one unit of squared error in a coefficient is in the
// squared error of pixels.
void forwardTransform(const int16_t* residual, int stride, int size, TxType type, float* coefs);
float coefErrorScale(int size, TxType type);

// Adds the picture of `coefs` (dequantised) to dst. `last` is the greatest x
// and y with a coefficient in them.
void inverseTransformAdd(const int32_t* coefs, int size, TxType type, int lastX, int lastY, uint16_t* dst, int stride,
                         int bitDepth);

// The lossless 4x4 Walsh-Hadamard transform and its exact inverse.
void forwardWht(const int16_t* residual, int stride, int32_t* levels);

}  // namespace bro::render::av1
