#include "render/av1_still_entropy.h"

#include "render/av1_still_tables.h"

#include <array>
#include <bit>
#include <cmath>

namespace bro::render::av1 {

namespace {

const std::array<float, 1025>& bitTable() {
    static const std::array<float, 1025> table = [] {
        std::array<float, 1025> t{};
        for (int i = 0; i <= 1024; ++i) t[std::size_t(i)] = std::log2(1024.0f / (float(i) + (i < 1024 ? 0.5f : 0.0f)));
        return t;
    }();
    return table;
}

// `count` distributions of n thresholds each, as the tables list them, one
// after another.
template <std::size_t N>
void load(uint16_t (*to)[N], const uint16_t* from, int count) {
    for (int i = 0; i < count; ++i) {
        for (std::size_t k = 0; k + 1 < N; ++k) to[i][k] = uint16_t(32768 - *from++);
        to[i][N - 1] = 0;
    }
}

}  // namespace

const float* const kBitsByProbability = bitTable().data();

void RangeEncoder::encode(int from, int to, int s, int n) {
    const uint32_t r = range_;
    const uint32_t v = (((r >> 8) * uint32_t(to >> 6)) >> 1) + uint32_t(4 * (n - s));
    if (s > 0) {
        const uint32_t u = (((r >> 8) * uint32_t(from >> 6)) >> 1) + uint32_t(4 * (n - s + 1));
        low_ += r - u;
        range_ = u - v;
    } else {
        range_ = r - v;
    }
    const int d = 16 - std::bit_width(range_);
    int c = count_;
    int left = c + d;
    if (left >= 0) {
        c += 16;
        uint64_t mask = (uint64_t(1) << c) - 1;
        if (left >= 8) {
            out_.push_back(uint16_t(low_ >> c));
            low_ &= mask;
            c -= 8;
            mask >>= 8;
        }
        out_.push_back(uint16_t(low_ >> c));
        left = c + d - 24;
        low_ &= mask;
    }
    low_ <<= d;
    range_ <<= d;
    count_ = left;
}

std::vector<uint8_t> RangeEncoder::finish() {
    // The fewest bits that decode right whatever follows them; the last one
    // set is the tile's trailing bit.
    int c = count_;
    int left = c + 10;
    const uint64_t m = 0x3FFF;
    uint64_t e = ((low_ + m) & ~m) | (m + 1);
    uint64_t mask = (uint64_t(1) << (c + 16)) - 1;
    while (left > 0) {
        out_.push_back(uint16_t(e >> (c + 16)));
        e &= mask;
        left -= 8;
        c -= 8;
        mask >>= 8;
    }
    std::vector<uint8_t> bytes(out_.size());
    uint32_t carry = 0;
    for (std::size_t i = out_.size(); i-- > 0;) {
        carry += out_[i];
        bytes[i] = uint8_t(carry);
        carry >>= 8;
    }
    out_.clear();
    low_ = 0;
    range_ = 0x8000;
    count_ = -9;
    return bytes;
}

void startCdfs(Cdfs& c, int qIndex) {
    for (int i = 0; i < 3; ++i) load(&c.skip[i], &kSkipCdf[i], 1);
    for (int i = 0; i < 3; ++i) load(c.partition[i], kPartitionCdf[i][0], 4);
    load(c.partition8, kPartition8Cdf[0], 4);
    for (int i = 0; i < 5; ++i) load(c.yMode[i], kYModeCdf[i][0], 5);
    load(c.uvMode, kUvModeCdf[0], 13);
    load(c.uvModeCfl, kUvModeCflCdf[0], 13);
    load(c.angle, kAngleCdf[0], 8);
    load(&c.cflSign, kCflSignCdf, 1);
    load(c.cflAlpha, kCflAlphaCdf[0], 6);
    for (int i = 0; i < 2; ++i) load(c.txType7[i], kTxType7Cdf[i][0], 13);
    load(c.txType5, kTxType5Cdf[0], 13);

    const CoefDefaults& d = qIndex <= 20    ? kCoefDefaults0
                            : qIndex <= 60  ? kCoefDefaults1
                            : qIndex <= 120 ? kCoefDefaults2
                                            : kCoefDefaults3;
    load(c.eob16, d.eob16[0], 2);
    load(c.eob64, d.eob64[0], 2);
    load(c.eob256, d.eob256[0], 2);
    load(c.eob1024, d.eob1024[0], 2);
    for (int p = 0; p < 2; ++p) load(c.dcSign[p], d.dcSign[p], 3);
    for (int t = 0; t < 4; ++t) {
        load(c.coefSkip[t], d.skip[t], 13);
        for (int p = 0; p < 2; ++p) {
            load(c.eobHi[t][p], d.eobHi[t][p], 9);
            load(c.eobBase[t][p], d.eobBase[t][p], 4);
            load(c.base[t][p], d.base[t][p], 26);
            load(c.br[t][p], d.br[t][p], 21);
        }
    }
}

}  // namespace bro::render::av1
