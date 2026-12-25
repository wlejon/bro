#pragma once

// Quantising a transform block and coding its levels.

#include "render/av1_still_entropy.h"
#include "render/av1_still_transform.h"

#include <cstdint>

namespace bro::render::av1 {

// One transform block's levels, as the bitstream holds them: signed steps at
// x * n + y, up to the scan position `eob` (-1: none).
struct Levels {
    int32_t* at = nullptr;
    int eob = -1;
};

// What the blocks round a transform block say about it, and which one it is.
struct CoefContext {
    int size = 0;         // 0..3
    int chroma = 0;
    int skip = 0;         // the context of "nothing here"
    int dcSign = 0;       // the context of the first coefficient's sign
    // A luma block says which transform it took; txCdf null where it doesn't.
    uint16_t* txCdf = nullptr;
    int txSymbol = 0;
    int txCount = 0;
};

const uint16_t* scanOf(int size);

void codeLevels(RangeEncoder& out, Cdfs& c, const CoefContext& ctx, const Levels& levels);
void codeLevels(CostCounter& out, Cdfs& c, const CoefContext& ctx, const Levels& levels);

// What later blocks see of this one: how much there was, and the first sign.
uint8_t levelContext(const Levels& levels, int size);

struct QuantSteps {
    float dc = 1, ac = 1;       // between two levels, in coefficient units
    float errorScale = 1;       // coefficient error squared to pixel error squared
    float lambda = 0;           // squared pixel error a bit is worth
};

// Levels for `coefs`, each the nearest one or the one below it, and the end
// of the block, by what they cost and how far off they are.
void quantise(const float* coefs, const Cdfs& c, const CoefContext& ctx, const QuantSteps& q, Levels& out);

// The scan position after which an exact block has only zeros.
int lastLevel(const int32_t* levels, int size);

}  // namespace bro::render::av1
