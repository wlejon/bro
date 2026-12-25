#include "render/av1_still_coefs.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace bro::render::av1 {

namespace {

struct Scans {
    std::array<std::array<uint16_t, 1024>, 4> of{};
    Scans() {
        for (int size = 0; size < 4; ++size) {
            const int n = 4 << size;
            int at = 0;
            for (int d = 0; d <= 2 * n - 2; ++d) {
                const int from = std::max(0, d - n + 1), to = std::min(d, n - 1);
                for (int i = from; i <= to; ++i) {
                    const int x = (d & 1) ? to + from - i : i;
                    of[std::size_t(size)][std::size_t(at++)] = uint16_t(x * n + (d - x));
                }
            }
        }
    }
};

// The levels coded so far, small, with how each counts towards its
// neighbours' contexts; two empty columns past the block.
struct Seen {
    uint8_t at[32 * 34];
    int n;
    explicit Seen(int side) : n(side) { std::memset(at, 0, std::size_t(side * (side + 2))); }
    static uint8_t mark(int level) {
        const int t = std::min(level, 15);
        return uint8_t(t < 3 ? t * 0x41 : t + 0xC0);
    }
};

constexpr uint8_t kNearOffsets[5][5] = {
    {0, 1, 6, 6, 21}, {1, 6, 6, 21, 21}, {6, 6, 21, 21, 21}, {6, 21, 21, 21, 21}, {21, 21, 21, 21, 21}};

struct Near {
    int base;   // context of the level up to 3
    int more;   // context of what is above 3
};

inline Near nearOf(const Seen& seen, int rc, int x, int y) {
    const uint8_t* l = seen.at + rc;
    const int n = seen.n;
    const int close = l[1] + l[n] + l[n + 1];
    const int all = close + l[2] + l[2 * n];
    const int mag = close & 63;
    Near r;
    r.base = kNearOffsets[std::min(y, 4)][std::min(x, 4)] + (all > 512 ? 4 : (all + 64) >> 7);
    r.more = ((x | y) > 1 ? 14 : 7) + (mag > 12 ? 6 : (mag + 1) >> 1);
    if (rc == 0) {
        r.base = 0;
        r.more -= 7;
    }
    return r;
}

template <class Out>
void codeMore(Out& out, uint16_t* cdf, int level) {
    int rest = std::min(level, 15) - 3;
    for (int i = 0; i < 4; ++i) {
        const int k = std::min(rest, 3);
        out.symbol(cdf, k, 3);
        rest -= k;
        if (k < 3) break;
    }
}

template <class Out>
void codeGolomb(Out& out, int level) {
    if (level < 15) return;
    const uint32_t v = uint32_t(level - 15) + 1;
    const int len = std::bit_width(v) - 1;
    out.literal(0, len);
    out.literal(1, 1);
    out.literal(v, len);
}

template <class Out>
void codeEnd(Out& out, Cdfs& c, int size, int chroma, int eob) {
    const int k = eob < 2 ? eob : std::bit_width(unsigned(eob));
    switch (size) {
        case 0: out.symbol(c.eob16[chroma], k, 4); break;
        case 1: out.symbol(c.eob64[chroma], k, 6); break;
        case 2: out.symbol(c.eob256[chroma], k, 8); break;
        default: out.symbol(c.eob1024[chroma], k, 10); break;
    }
    if (k < 2) return;
    const int bits = k - 2;
    out.symbol(c.eobHi[size][chroma][bits], eob >> bits & 1, 1);
    out.literal(uint32_t(eob), bits);
}

int endContext(int size, int eob) {
    const int sz = 2 * size;
    return eob == 0 ? 0 : 1 + (eob > (2 << sz)) + (eob > (4 << sz));
}

template <class Out>
void code(Out& out, Cdfs& c, const CoefContext& ctx, const Levels& levels) {
    const int size = ctx.size, chroma = ctx.chroma, eob = levels.eob;
    out.symbol(c.coefSkip[size][ctx.skip], eob < 0 ? 1 : 0, 1);
    if (eob < 0) return;
    if (ctx.txCdf) out.symbol(ctx.txCdf, ctx.txSymbol, ctx.txCount);
    codeEnd(out, c, size, chroma, eob);

    const int n = 4 << size;
    const int log = 2 + size;
    const uint16_t* scan = scanOf(size);
    Seen seen(n);
    for (int i = eob; i >= 0; --i) {
        const int rc = scan[i];
        const int x = rc >> log, y = rc & (n - 1);
        const int level = std::abs(levels.at[rc]);
        int more;
        if (i == eob) {
            out.symbol(c.eobBase[size][chroma][endContext(size, eob)], std::min(level, 3) - 1, 2);
            more = eob == 0 ? 0 : (x | y) > 1 ? 14 : 7;
        } else {
            const Near near = nearOf(seen, rc, x, y);
            out.symbol(c.base[size][chroma][near.base], std::min(level, 3), 3);
            more = near.more;
        }
        if (level >= 3) codeMore(out, c.br[size][chroma][more], level);
        seen.at[rc] = Seen::mark(level);
    }
    const int first = levels.at[0];
    if (first) {
        out.symbol(c.dcSign[chroma][ctx.dcSign], first < 0, 1);
        codeGolomb(out, std::abs(first));
    }
    for (int i = 1; i <= eob; ++i) {
        const int v = levels.at[scan[i]];
        if (!v) continue;
        out.literal(v < 0 ? 1 : 0, 1);
        codeGolomb(out, std::abs(v));
    }
}

// The bits of a level above 3 and of its sign.
float moreBits(const uint16_t* cdf, int level) {
    float bits = 1;
    if (level < 3) return level ? bits : 0;
    int rest = std::min(level, 15) - 3;
    for (int i = 0; i < 4; ++i) {
        const int k = std::min(rest, 3);
        bits += symbolBits(cdf, k, 3);
        rest -= k;
        if (k < 3) break;
    }
    if (level >= 15) bits += float(2 * (std::bit_width(unsigned(level - 14)) - 1) + 1);
    return bits;
}

}  // namespace

const uint16_t* scanOf(int size) {
    static const Scans scans;
    return scans.of[std::size_t(size)].data();
}

void codeLevels(RangeEncoder& out, Cdfs& c, const CoefContext& ctx, const Levels& levels) { code(out, c, ctx, levels); }
void codeLevels(CostCounter& out, Cdfs& c, const CoefContext& ctx, const Levels& levels) { code(out, c, ctx, levels); }

uint8_t levelContext(const Levels& levels, int size) {
    if (levels.eob < 0) return 0x40;
    const uint16_t* scan = scanOf(size);
    int sum = 0;
    for (int i = 0; i <= levels.eob && sum < 63; ++i) sum += std::abs(levels.at[scan[i]]);
    const int first = levels.at[0];
    return uint8_t(std::min(sum, 63) | (first == 0 ? 0x40 : first < 0 ? 0 : 0x80));
}

int lastLevel(const int32_t* levels, int size) {
    const uint16_t* scan = scanOf(size);
    int i = (16 << (2 * size)) - 1;
    while (i >= 0 && !levels[scan[i]]) --i;
    return i;
}

void quantise(const float* coefs, const Cdfs& c, const CoefContext& ctx, const QuantSteps& q, Levels& out) {
    const int size = ctx.size, chroma = ctx.chroma;
    const int n = 4 << size;
    const int log = 2 + size;
    const uint16_t* scan = scanOf(size);
    std::fill_n(out.at, n * n, 0);
    out.eob = -1;

    int start = n * n - 1;
    const float quiet = 0.5f * std::min(q.ac, q.dc);
    while (start >= 0 && std::fabs(coefs[scan[start]]) < quiet) --start;
    if (start < 0) return;

    const float invAc = 1 / q.ac, invDc = 1 / q.dc;
    Seen seen(n);
    // With a block end chosen so far, its cost; and with everything from here
    // on dropped, the error that leaves.
    float kept = 0, dropped = 0;
    int eob = -1;
    for (int i = start; i >= 0; --i) {
        const int rc = scan[i];
        const int x = rc >> log, y = rc & (n - 1);
        const float step = i ? q.ac : q.dc;
        const float mag = std::fabs(coefs[rc]);
        const float none = mag * mag * q.errorScale;
        const int nearest = std::min(int(mag * (i ? invAc : invDc) + 0.5f), 1 << 18);
        const auto errorOf = [&](int level) {
            const float d = mag - float(level) * step;
            return d * d * q.errorScale;
        };

        int chosen = 0;
        if (eob >= 0) {
            const Near near = nearOf(seen, rc, x, y);
            const uint16_t* base = c.base[size][chroma][near.base];
            const uint16_t* br = c.br[size][chroma][near.more];
            float best = none + q.lambda * symbolBits(base, 0, 3);
            for (int level = std::max(1, nearest - 1); level <= nearest; ++level) {
                const float j = errorOf(level) + q.lambda * (symbolBits(base, std::min(level, 3), 3) + moreBits(br, level));
                if (j < best) {
                    best = j;
                    chosen = level;
                }
            }
            kept += best;
        }
        if (nearest > 0) {
            CostCounter end;
            codeEnd(end, const_cast<Cdfs&>(c), size, chroma, i);   // counting changes nothing
            const uint16_t* base = c.eobBase[size][chroma][endContext(size, i)];
            const uint16_t* br = c.br[size][chroma][i == 0 ? 0 : (x | y) > 1 ? 14 : 7];
            for (int level = std::max(1, nearest - 1); level <= nearest; ++level) {
                const float j = dropped + errorOf(level) +
                                q.lambda * (end.bits + symbolBits(base, std::min(level, 3) - 1, 2) + moreBits(br, level));
                if (eob < 0 || j < kept) {
                    for (int k = i + 1; k <= eob; ++k) {
                        out.at[scan[k]] = 0;
                        seen.at[scan[k]] = 0;
                    }
                    eob = i;
                    kept = j;
                    chosen = level;
                }
            }
        }
        dropped += none;
        out.at[rc] = coefs[rc] < 0 ? -chosen : chosen;
        seen.at[rc] = Seen::mark(chosen);
    }
    if (eob < 0) return;
    const uint16_t* skip = c.coefSkip[size][ctx.skip];
    float empty = dropped + q.lambda * symbolBits(skip, 1, 1);
    float full = kept + q.lambda * symbolBits(skip, 0, 1);
    if (ctx.txCdf) full += q.lambda * symbolBits(ctx.txCdf, ctx.txSymbol, ctx.txCount);
    if (empty <= full) {
        std::fill_n(out.at, n * n, 0);
        return;
    }
    out.eob = eob;
}

}  // namespace bro::render::av1
