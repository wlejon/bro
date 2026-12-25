#pragma once

// The constant tables AV1 still encoding needs: the starting probabilities the
// specification gives every frame, scan orders, quantiser steps and predictor
// weights. Probabilities are written as the specification writes them, rising
// towards 32768 with the last one left out.

#include <cstdint>

namespace bro::render::av1 {

// Transform sizes used: 4x4, 8x8, 16x16, 32x32 (index 0..3).
// Second index `[2]`: luma, chroma.
struct CoefDefaults {
    uint16_t skip[4][13];
    uint16_t eob16[2][4];
    uint16_t eob64[2][6];
    uint16_t eob256[2][8];
    uint16_t eob1024[2][10];
    uint16_t eobHi[4][2][9];
    uint16_t eobBase[4][2][4 * 2];   // context, then two thresholds
    uint16_t base[4][2][26 * 3];     // context, then three thresholds
    uint16_t dcSign[2][3];
    uint16_t br[4][2][21 * 3];       // context, then three thresholds
};

// By the base quantiser index: up to 20, up to 60, up to 120, above.
extern const CoefDefaults kCoefDefaults0;
extern const CoefDefaults kCoefDefaults1;
extern const CoefDefaults kCoefDefaults2;
extern const CoefDefaults kCoefDefaults3;

extern const uint16_t kSkipCdf[3];
extern const uint16_t kPartitionCdf[3][4][9];   // 64x64, 32x32, 16x16
extern const uint16_t kPartition8Cdf[4][3];
extern const uint16_t kYModeCdf[5][5][12];      // above, left
extern const uint16_t kUvModeCdf[13][12];
extern const uint16_t kUvModeCflCdf[13][13];
extern const uint16_t kAngleCdf[8][6];
extern const uint16_t kCflSignCdf[7];
extern const uint16_t kCflAlphaCdf[6][15];
extern const uint16_t kTxType7Cdf[2][13][6];    // 4x4, 8x8
extern const uint16_t kTxType5Cdf[13][4];       // 16x16

extern const uint8_t kSmoothWeights[4][32];     // 4, 8, 16, 32
extern const uint16_t kAngleStep[44];           // by angle / 2
extern const uint16_t kQuant[2][256][2];        // 8 and 10 bit; dc, ac

}  // namespace bro::render::av1
