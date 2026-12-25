#pragma once

// AV1's adaptive arithmetic coder, writing side: a range coder over symbols
// whose probabilities follow what was coded. A CostCounter takes the same
// calls and only adds up what they would cost, so one piece of code both
// writes a block and prices it.
//
// A distribution of n + 1 symbols is n falling values, 32768 times the chance
// that the symbol is a later one, then a count of how often it was used.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace bro::render::av1 {

// The bits a symbol of probability p / 32768 takes.
extern const float* const kBitsByProbability;   // index p >> 5
inline float bitsOf(int p) { return kBitsByProbability[p >> 5]; }

inline float symbolBits(const uint16_t* cdf, int s, int n) {
    const int from = s > 0 ? cdf[s - 1] : 32768;
    const int to = s < n ? cdf[s] : 0;
    return bitsOf(from - to);
}

class RangeEncoder {
public:
    void symbol(uint16_t* cdf, int s, int n) {
        encode(s > 0 ? cdf[s - 1] : 32768, s < n ? cdf[s] : 0, s, n);
        const int rate = 4 + (cdf[n] >> 4) + (n > 2);
        for (int i = 0; i < s; ++i) cdf[i] = uint16_t(cdf[i] + ((32768 - cdf[i]) >> rate));
        for (int i = s; i < n; ++i) cdf[i] = uint16_t(cdf[i] - (cdf[i] >> rate));
        if (cdf[n] < 32) ++cdf[n];
    }
    // One bit that is 1 with probability p / 32768; nothing adapts.
    void bit(int p, int v) {
        if (v) encode(p, 0, 1, 1);
        else encode(32768, p, 0, 1);
    }
    // The low `n` bits of v, the highest first, each as likely 0 as 1.
    void literal(uint32_t v, int n) {
        while (n-- > 0) bit(16384, int(v >> n & 1));
    }

    std::vector<uint8_t> finish();

private:
    void encode(int from, int to, int s, int n);

    uint64_t low_ = 0;
    uint32_t range_ = 0x8000;
    int count_ = -9;
    std::vector<uint16_t> out_;   // bytes, with a carry above some of them
};

class CostCounter {
public:
    void symbol(const uint16_t* cdf, int s, int n) { bits += symbolBits(cdf, s, n); }
    void bit(int p, int v) { bits += bitsOf(v ? p : 32768 - p); }
    void literal(uint32_t, int n) { bits += float(n); }

    float bits = 0;
};

// Every distribution a tile adapts.
struct Cdfs {
    uint16_t skip[3][2];
    uint16_t partition[3][4][10];    // 64x64, 32x32, 16x16
    uint16_t partition8[4][4];
    uint16_t yMode[5][5][13];
    uint16_t uvMode[13][13];
    uint16_t uvModeCfl[13][14];
    uint16_t angle[8][7];
    uint16_t cflSign[8];
    uint16_t cflAlpha[6][16];
    uint16_t txType7[2][13][7];
    uint16_t txType5[13][5];

    uint16_t coefSkip[4][13][2];
    uint16_t eob16[2][5];
    uint16_t eob64[2][7];
    uint16_t eob256[2][9];
    uint16_t eob1024[2][11];
    uint16_t eobHi[4][2][9][2];
    uint16_t eobBase[4][2][4][3];
    uint16_t base[4][2][26][4];
    uint16_t dcSign[2][3][2];
    uint16_t br[4][2][21][4];
};

// What a frame starts from at this base quantiser index.
void startCdfs(Cdfs& c, int qIndex);

}  // namespace bro::render::av1
