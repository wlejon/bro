#include "render/av1_still_tile.h"

#include "render/av1_still_tables.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace bro::render::av1 {

namespace {

constexpr uint8_t kModeContext[13] = {0, 1, 2, 3, 4, 4, 4, 4, 3, 0, 1, 2, 0};

// A chroma block's transform follows from its prediction.
constexpr TxType kChromaTx[14] = {
    TxType::DctDct,  TxType::AdstDct, TxType::DctAdst, TxType::DctDct,   TxType::AdstAdst, TxType::AdstDct, TxType::DctAdst,
    TxType::DctAdst, TxType::AdstDct, TxType::AdstAdst, TxType::AdstDct, TxType::DctAdst,  TxType::AdstAdst, TxType::DctDct};

// How a luma transform is named in the bitstream: 4 and 8, then 16.
int txSymbol(int size, TxType t) {
    static constexpr uint8_t kSeven[5] = {1, 5, 6, 4, 0};
    static constexpr uint8_t kFive[5] = {1, 3, 4, 2, 0};
    return size < 2 ? kSeven[int(t)] : kFive[int(t)];
}

constexpr uint8_t kLumaSkipContext[5][5] = {
    {1, 2, 2, 2, 3}, {2, 4, 4, 4, 5}, {2, 4, 4, 4, 5}, {2, 4, 4, 4, 5}, {3, 5, 5, 5, 6}};

constexpr int kPartNone[4] = {0x10, 0x18, 0x1c, 0x1e};

// The sum of a residual's 4x4 Hadamard coefficients: near what it costs.
int hadamard(const uint16_t* a, int strideA, const uint16_t* b, int strideB, int n) {
    int total = 0;
    for (int by = 0; by < n; by += 4) {
        for (int bx = 0; bx < n; bx += 4) {
            int m[16];
            for (int y = 0; y < 4; ++y) {
                const uint16_t* pa = a + (by + y) * strideA + bx;
                const uint16_t* pb = b + (by + y) * strideB + bx;
                const int d0 = pa[0] - pb[0], d1 = pa[1] - pb[1], d2 = pa[2] - pb[2], d3 = pa[3] - pb[3];
                const int s0 = d0 + d1, s1 = d0 - d1, s2 = d2 + d3, s3 = d2 - d3;
                m[y * 4] = s0 + s2;
                m[y * 4 + 1] = s1 + s3;
                m[y * 4 + 2] = s0 - s2;
                m[y * 4 + 3] = s1 - s3;
            }
            for (int x = 0; x < 4; ++x) {
                const int s0 = m[x] + m[4 + x], s1 = m[x] - m[4 + x];
                const int s2 = m[8 + x] + m[12 + x], s3 = m[8 + x] - m[12 + x];
                total += std::abs(s0 + s2) + std::abs(s1 + s3) + std::abs(s0 - s2) + std::abs(s1 - s3);
            }
        }
    }
    return total;
}

void clearSide(uint8_t* skip, uint8_t* mode, uint8_t* part, uint8_t* coef) {
    std::memset(skip, 0, 16);
    std::memset(mode, 0, 16);
    std::memset(part, 0, 8);
    std::memset(coef, 0x40, 48);
}

}  // namespace

TileEncoder::TileEncoder(Frame& frame, int x0, int y0, int x1, int y1)
    : f_(frame), x0_(x0), y0_(y0), x1_(x1), y1_(y1) {
    startCdfs(cdfs_, f_.qIndex);
    aboveRow_.resize(std::size_t((x1 - x0 + 15) / 16));
    for (Side& s : aboveRow_) clearSide(s.skip, s.mode, s.part, s.coef[0]);
    clearSide(around_.above.skip, around_.above.mode, around_.above.part, around_.above.coef[0]);
    clearSide(around_.left.skip, around_.left.mode, around_.left.part, around_.left.coef[0]);
    // A step of the quantiser is an eighth of what the table says, in pixels.
    // At that step D(R) falls by about this much a bit.
    const float step = float(kQuant[f_.bitDepth > 8][f_.qIndex][1]) / 8;
    lambda_ = f_.lossless ? 1.0f : 0.13f * step * step;
    scoreLambda_ = f_.lossless ? 1.0f : 2 * std::sqrt(lambda_);
    for (int level = 0; level < 5; ++level) {
        blocks_[level].resize(std::size_t(1) << (2 * level));
        kept_[level].resize(std::size_t(3) * (64 >> level) * (64 >> level));
    }
    for (auto& l : levels_) l.resize(32 * 32);
}

std::vector<uint8_t> TileEncoder::run() {
    for (int by = y0_; by < y1_; by += 16) {
        Side& left = around_.left;
        clearSide(left.skip, left.mode, left.part, left.coef[0]);
        for (int bx = x0_; bx < x1_; bx += 16) {
            Side& above = aboveRow_[std::size_t((bx - x0_) / 16)];
            around_.above = above;
            const Around before = around_;
            search(0, 0, bx, by, true, false);
            around_ = before;
            write(0, 0, bx, by, true, false);
            above = around_.above;
        }
    }
    return out_.finish();
}

// ---- Places and contexts ------------------------------------------------------

bool TileEncoder::hasChroma(int size4, int bx, int by) const {
    if (f_.planes == 1) return false;
    return size4 > f_.halved || ((bx & 1) && (by & 1));
}

bool TileEncoder::cflAllowed(int size4) const { return !f_.lossless || (size4 >> f_.halved) <= 1; }

TileEncoder::Place TileEncoder::placeOf(int plane, int size4, int bx, int by, const Reach& reach) const {
    Place p;
    const int half = plane ? f_.halved : 0;
    p.plane = plane;
    p.x = bx >> half;
    p.y = by >> half;
    p.n4 = std::max(1, size4 >> half);
    p.txSize = f_.lossless || p.n4 == 1 ? 0 : p.n4 == 2 ? 1 : p.n4 == 4 ? 2 : 3;
    p.topRight = plane ? reach.uvTopRight : reach.topRight;
    p.bottomLeft = plane ? reach.uvBottomLeft : reach.bottomLeft;
    return p;
}

// The edges of the transform block at (tx, ty) inside the place.
Edges TileEncoder::edgesAt(const Place& p, int tx, int ty) const {
    const int half = p.plane ? f_.halved : 0;
    const int t4 = 1 << p.txSize;
    const int x = p.x + tx, y = p.y + ty;
    const int stride = f_.stride[p.plane];
    const bool topRight = !((ty > 0 || !p.topRight) && tx + t4 >= p.n4);
    const bool bottomLeft = !(tx > 0 || (!p.bottomLeft && ty + t4 >= p.n4));
    Edges e;
    readEdges(e, f_.recon[p.plane].data() + y * 4 * stride + x * 4, stride, t4 * 4, x > (x0_ >> half),
              y > (y0_ >> half), topRight, bottomLeft, ((x1_ >> half) - x) * 4, ((y1_ >> half) - y) * 4, f_.bitDepth);
    return e;
}

CoefContext TileEncoder::contextAt(const Block& b, const Place& p, int size4, int tx, int ty) {
    const int t4 = 1 << p.txSize;
    const int mask = 15 >> (p.plane ? f_.halved : 0);
    const uint8_t* a = around_.above.coef[p.plane] + ((p.x + tx) & mask);
    const uint8_t* l = around_.left.coef[p.plane] + ((p.y + ty) & mask);
    CoefContext c;
    c.size = p.txSize;
    c.chroma = p.plane ? 1 : 0;
    int anyA = 0, anyL = 0, signs = -2 * t4;
    for (int i = 0; i < t4; ++i) {
        anyA |= a[i] != 0x40;
        anyL |= l[i] != 0x40;
        signs += (a[i] >> 6) + (l[i] >> 6);
    }
    c.dcSign = (signs != 0) + (signs > 0);
    if (p.plane) {
        c.skip = 7 + (p.n4 > t4 ? 3 : 0) + anyA + anyL;
        return c;
    }
    if (size4 != t4) c.skip = kLumaSkipContext[std::min(a[0] & 63, 4)][std::min(l[0] & 63, 4)];   // 4x4 only
    if (!f_.lossless && p.txSize < 3) {
        c.txCdf = p.txSize < 2 ? cdfs_.txType7[p.txSize][b.mode] : cdfs_.txType5[b.mode];
        c.txCount = p.txSize < 2 ? 6 : 4;
        c.txSymbol = txSymbol(p.txSize, b.tx);
    }
    return c;
}

int TileEncoder::skipContext(int bx, int by) const {
    return around_.above.skip[bx & 15] + around_.left.skip[by & 15];
}

void TileEncoder::leaveBlock(int size4, int bx, int by, int mode, bool skip, int part) {
    for (int i = 0; i < size4; ++i) {
        around_.above.skip[(bx & 15) + i] = around_.left.skip[(by & 15) + i] = skip;
        around_.above.mode[(bx & 15) + i] = around_.left.mode[(by & 15) + i] = uint8_t(mode);
    }
    for (int i = 0; i < std::max(1, size4 / 2); ++i) {
        around_.above.part[((bx & 15) >> 1) + i] = around_.left.part[((by & 15) >> 1) + i] = uint8_t(part);
    }
}

// ---- Coding one plane of a block ----------------------------------------------

// Predicts, transforms and quantises every transform block of a plane, leaves
// the decoder's picture of it in recon and its contexts in around_, and says
// what it cost. `keep` adds its levels to coded_.
TileEncoder::Trial TileEncoder::codePlane(const Block& b, const Place& p, int size4, bool keep) {
    Trial t;
    CostCounter cost;
    const int t4 = 1 << p.txSize;
    const int n = 4 * t4;
    const int stride = f_.stride[p.plane];
    const int mask = 15 >> (p.plane ? f_.halved : 0);
    const int mode = p.plane ? b.uvMode : b.mode;
    const int delta = p.plane ? b.uvDelta : b.delta;
    const TxType type = p.txSize == 3 ? TxType::DctDct : p.plane ? kChromaTx[mode] : b.tx;
    int32_t* at = levels_[p.plane].data();
    QuantSteps q;
    int dq[2] = {4, 4};
    const int down = p.txSize == 3 ? 1 : 0;
    if (!f_.lossless) {
        for (int i = 0; i < 2; ++i) dq[i] = kQuant[f_.bitDepth > 8][f_.qIndex][i];
        q.dc = float(dq[0]) / float(1 << down);
        q.ac = float(dq[1]) / float(1 << down);
        q.errorScale = coefErrorScale(p.txSize, type);
        q.lambda = lambda_;
    }
    for (int ty = 0; ty < p.n4; ty += t4) {
        for (int tx = 0; tx < p.n4; tx += t4) {
            const std::size_t offset = std::size_t((p.y + ty) * 4 * stride + (p.x + tx) * 4);
            uint16_t* r = f_.recon[p.plane].data() + offset;
            const uint16_t* s = f_.source[p.plane].data() + offset;
            const Edges e = edgesAt(p, tx, ty);
            predict(e, mode == kCfl ? int(kDc) : mode, delta, n, f_.bitDepth, r, stride);
            if (mode == kCfl && b.alpha[p.plane - 1]) addLuma(ac_, b.alpha[p.plane - 1], n, f_.bitDepth, r, stride);

            int16_t residual[32 * 32];
            for (int y = 0; y < n; ++y)
                for (int x = 0; x < n; ++x) residual[y * n + x] = int16_t(s[y * stride + x] - r[y * stride + x]);

            const CoefContext context = contextAt(b, p, size4, tx, ty);
            Levels lv;
            lv.at = at;
            if (f_.lossless) {
                forwardWht(residual, n, lv.at);
                lv.eob = lastLevel(lv.at, 0);
                for (int y = 0; y < n; ++y) std::copy_n(s + y * stride, n, r + y * stride);
            } else {
                float coefs[32 * 32];
                forwardTransform(residual, n, p.txSize, type, coefs);
                quantise(coefs, cdfs_, context, q, lv);
                if (lv.eob >= 0) {
                    int32_t back[32 * 32];
                    int lastX = 0, lastY = 0;
                    const int most = (1 << (f_.bitDepth + 7)) - 1;
                    for (int x = 0; x < n; ++x) {
                        for (int y = 0; y < n; ++y) {
                            const int rc = x * n + y;
                            const int v = lv.at[rc];
                            if (!v) {
                                back[rc] = 0;
                                continue;
                            }
                            const int64_t mag = (int64_t(dq[rc ? 1 : 0]) * std::abs(v) & 0xffffff) >> down;
                            back[rc] = v < 0 ? -int(std::min<int64_t>(mag, most + 1)) : int(std::min<int64_t>(mag, most));
                            lastX = x;
                            lastY = std::max(lastY, y);
                        }
                    }
                    inverseTransformAdd(back, p.txSize, type, lastX, lastY, r, stride, f_.bitDepth);
                }
                int64_t error = 0;
                for (int y = 0; y < n; ++y) {
                    int row = 0;
                    for (int x = 0; x < n; ++x) {
                        const int d = s[y * stride + x] - r[y * stride + x];
                        row += d * d;
                    }
                    error += row;
                }
                t.error += float(error);
            }
            codeLevels(cost, cdfs_, context, lv);
            if (lv.eob >= 0) t.empty = false;
            const uint8_t seen = levelContext(lv, p.txSize);
            std::memset(around_.above.coef[p.plane] + ((p.x + tx) & mask), seen, std::size_t(t4));
            std::memset(around_.left.coef[p.plane] + ((p.y + ty) & mask), seen, std::size_t(t4));
            if (keep) coded_.push_back({context, lv});
            at += n * n;
        }
    }
    t.bits = cost.bits;
    return t;
}

// Adds to each candidate how far its prediction is from the plane.
void TileEncoder::score(const Place& p, std::vector<Candidate>& list) const {
    const int t4 = 1 << p.txSize;
    const int n = 4 * t4;
    const int stride = f_.stride[p.plane];
    uint16_t made[32 * 32];
    for (int ty = 0; ty < p.n4; ty += t4) {
        for (int tx = 0; tx < p.n4; tx += t4) {
            const Edges e = edgesAt(p, tx, ty);
            const uint16_t* s = f_.source[p.plane].data() + (p.y + ty) * 4 * stride + (p.x + tx) * 4;
            for (Candidate& c : list) {
                predict(e, c.mode, c.delta, n, f_.bitDepth, made, n);
                c.score += 0.5f * float(hadamard(s, stride, made, n, n));
            }
        }
    }
}

// ---- Modes ----------------------------------------------------------------------

template <class Out>
void TileEncoder::codeLumaMode(Out& out, Cdfs& c, const Block& b, int size4, int bx, int by) const {
    const int a = kModeContext[around_.above.mode[bx & 15]];
    const int l = kModeContext[around_.left.mode[by & 15]];
    out.symbol(c.yMode[a][l], b.mode, 12);
    if (size4 >= 2 && isDirectional(b.mode)) out.symbol(c.angle[b.mode - kV], b.delta + 3, 6);
}

template <class Out>
void TileEncoder::codeChromaMode(Out& out, Cdfs& c, const Block& b, int size4) const {
    if (cflAllowed(size4)) out.symbol(c.uvModeCfl[b.mode], b.uvMode, 13);
    else out.symbol(c.uvMode[b.mode], b.uvMode, 12);
    if (b.uvMode == kCfl) {
        const auto signOf = [](int v) { return v == 0 ? 0 : v < 0 ? 1 : 2; };
        const int u = signOf(b.alpha[0]), v = signOf(b.alpha[1]);
        out.symbol(c.cflSign, u * 3 + v - 1, 7);
        if (u) out.symbol(c.cflAlpha[(u == 2) * 3 + v], std::abs(b.alpha[0]) - 1, 15);
        if (v) out.symbol(c.cflAlpha[(v == 2) * 3 + u], std::abs(b.alpha[1]) - 1, 15);
    } else if (size4 >= 2 && isDirectional(b.uvMode)) {
        out.symbol(c.angle[b.uvMode - kV], b.uvDelta + 3, 6);
    }
}

float TileEncoder::lumaModeBits(const Block& b, int size4, int bx, int by) const {
    CostCounter cost;
    codeLumaMode(cost, const_cast<Cdfs&>(cdfs_), b, size4, bx, by);   // counting changes nothing
    return cost.bits;
}

float TileEncoder::chromaModeBits(const Block& b, int size4) const {
    CostCounter cost;
    codeChromaMode(cost, const_cast<Cdfs&>(cdfs_), b, size4);
    return cost.bits;
}

// Leaves the block's best luma prediction in b, its picture in recon and its
// contexts in around_.
void TileEncoder::searchLuma(Block& b, const Place& p, int size4, Trial& best, float& bestBits) {
    std::vector<Candidate> list;
    list.reserve(32);
    for (int m = 0; m < kLumaModes; ++m) list.push_back({uint8_t(m), 0, 0});
    const auto price = [&](std::vector<Candidate>& of) {
        for (Candidate& c : of) {
            Block t;
            t.mode = c.mode;
            t.delta = c.delta;
            c.score = scoreLambda_ * lumaModeBits(t, size4, p.x, p.y);
        }
        score(p, of);
    };
    const auto better = [](const Candidate& a, const Candidate& c) { return a.score < c.score; };
    price(list);
    std::sort(list.begin(), list.end(), better);
    if (size4 >= 2) {
        std::vector<Candidate> turned;
        int from = 0;
        for (const Candidate& c : list) {
            if (!isDirectional(c.mode)) continue;
            for (int d = -3; d <= 3; ++d)
                if (d) turned.push_back({c.mode, int8_t(d), 0});
            if (++from == 2) break;
        }
        price(turned);
        list.insert(list.end(), turned.begin(), turned.end());
        std::sort(list.begin(), list.end(), better);
    }

    const Around before = around_;
    float bestJ = 0;
    bool have = false, last = false;
    const auto attempt = [&](const Candidate& c, TxType tx) {
        Block t = b;
        t.mode = c.mode;
        t.delta = c.delta;
        t.tx = tx;
        around_ = before;
        const float modeBits = lumaModeBits(t, size4, p.x, p.y);
        const Trial trial = codePlane(t, p, size4, false);
        const float j = trial.error + lambda_ * (trial.bits + modeBits);
        last = !have || j < bestJ;
        if (last) {
            have = true;
            bestJ = j;
            best = trial;
            bestBits = modeBits;
            b = t;
        }
    };
    const bool choice = !f_.lossless && p.txSize < 3;
    const int tries = f_.lossless ? 2 : 3;
    for (int i = 0; i < tries; ++i) {
        const Candidate& c = list[std::size_t(i)];
        const TxType likely = kChromaTx[c.mode];
        attempt(c, choice ? likely : TxType::DctDct);
        if (choice && likely != TxType::DctDct) attempt(c, TxType::DctDct);
    }
    if (choice && !best.empty) {
        const Candidate c{b.mode, b.delta, 0};
        const TxType likely = kChromaTx[c.mode];
        for (TxType t : {TxType::AdstAdst, TxType::AdstDct, TxType::DctAdst, TxType::Identity})
            if (t != likely) attempt(c, t);
    }
    if (!last) {
        around_ = before;
        best = codePlane(b, p, size4, false);
    }
}

// The slope of a chroma block's distance from its DC prediction against luma,
// in eighths, -16..16; ac_ is the luma.
int TileEncoder::alphaFor(const Place& p) const {
    const int n = p.n4 * 4;
    const int stride = f_.stride[p.plane];
    const uint16_t* s = f_.source[p.plane].data() + p.y * 4 * stride + p.x * 4;
    uint16_t dc[32 * 32];
    predict(edgesAt(p, 0, 0), kDc, 0, n, f_.bitDepth, dc, n);
    double both = 0, own = 0;
    for (int y = 0; y < n; ++y) {
        int64_t rowBoth = 0, rowOwn = 0;
        for (int x = 0; x < n; ++x) {
            const int a = ac_[y * n + x];
            rowBoth += int64_t(a) * (s[y * stride + x] - dc[y * n + x]);
            rowOwn += int64_t(a) * a;
        }
        both += double(rowBoth);
        own += double(rowOwn);
    }
    if (own <= 0) return 0;
    return std::clamp(int(std::lround(64 * both / own)), -16, 16);
}

void TileEncoder::readLuma(int size4, int bx, int by) {
    const int n = std::max(1, size4 >> f_.halved) * 4;
    const int x = bx & ~f_.halved, y = by & ~f_.halved;
    lumaForChroma(f_.recon[0].data() + y * 4 * f_.stride[0] + x * 4, f_.stride[0], n, f_.halved != 0, ac_);
}

void TileEncoder::searchChroma(Block& b, const Place& u, const Place& v, int size4, int bx, int by, Trial& best,
                               float& bestBits) {
    std::vector<Candidate> list;
    list.reserve(16);
    for (int m = 0; m < kLumaModes; ++m) list.push_back({uint8_t(m), 0, 0});
    if (b.delta) list.push_back({b.mode, b.delta, 0});
    for (Candidate& c : list) {
        Block t = b;
        t.uvMode = c.mode;
        t.uvDelta = c.delta;
        c.score = scoreLambda_ * chromaModeBits(t, size4);
    }
    score(u, list);
    score(v, list);
    std::sort(list.begin(), list.end(), [](const Candidate& a, const Candidate& c) { return a.score < c.score; });

    const Around before = around_;
    const Block given = b;
    float bestJ = 0;
    bool have = false, last = false;
    const auto attempt = [&](const Block& t) {
        around_ = before;
        const float modeBits = chromaModeBits(t, size4);
        const Trial a = codePlane(t, u, size4, false);
        const Trial c = codePlane(t, v, size4, false);
        Trial both;
        both.error = a.error + c.error;
        both.bits = a.bits + c.bits;
        both.empty = a.empty && c.empty;
        const float j = both.error + lambda_ * (both.bits + modeBits);
        last = !have || j < bestJ;
        if (last) {
            have = true;
            bestJ = j;
            best = both;
            bestBits = modeBits;
            b = t;
        }
    };
    for (int i = 0; i < 2; ++i) {
        Block t = given;
        t.uvMode = list[std::size_t(i)].mode;
        t.uvDelta = list[std::size_t(i)].delta;
        attempt(t);
    }
    if (cflAllowed(size4)) {
        readLuma(size4, bx, by);
        Block t = given;
        t.uvMode = kCfl;
        t.uvDelta = 0;
        t.alpha[0] = int8_t(alphaFor(u));
        t.alpha[1] = int8_t(alphaFor(v));
        if (t.alpha[0] || t.alpha[1]) attempt(t);
    }
    if (!last) {
        around_ = before;
        codePlane(b, u, size4, false);
        codePlane(b, v, size4, false);
    }
}

// ---- Blocks ---------------------------------------------------------------------

float TileEncoder::searchBlock(Block& b, int level, int bx, int by, const Reach& reach, bool& settled) {
    const int size4 = 16 >> level;
    b = Block{};
    Trial luma, chroma;
    float modeBits = 0, uvBits = 0;
    searchLuma(b, placeOf(0, size4, bx, by, reach), size4, luma, modeBits);
    if (hasChroma(size4, bx, by))
        searchChroma(b, placeOf(1, size4, bx, by, reach), placeOf(2, size4, bx, by, reach), size4, bx, by, chroma, uvBits);
    const bool skip = luma.empty && chroma.empty;
    const float coefBits = skip ? 0 : luma.bits + chroma.bits;
    const float skipBits = symbolBits(cdfs_.skip[skipContext(bx, by)], skip, 1);
    const float error = luma.error + chroma.error;
    leaveBlock(size4, bx, by, b.mode, skip, level < 4 ? kPartNone[level] : 0x1f);
    // Cutting this up would cost more than all that is wrong with it.
    settled = !f_.lossless && (error < 6 * lambda_ || (skip && level >= 2));
    return error + lambda_ * (coefBits + skipBits + modeBits + uvBits);
}

void TileEncoder::writeBlock(const Block& b, int level, int bx, int by, const Reach& reach) {
    const int size4 = 16 >> level;
    const bool chroma = hasChroma(size4, bx, by);
    coded_.clear();
    bool empty = codePlane(b, placeOf(0, size4, bx, by, reach), size4, true).empty;
    if (chroma) {
        if (b.uvMode == kCfl) readLuma(size4, bx, by);
        for (int plane = 1; plane < 3; ++plane)
            empty = codePlane(b, placeOf(plane, size4, bx, by, reach), size4, true).empty && empty;
    }
    out_.symbol(cdfs_.skip[skipContext(bx, by)], empty, 1);
    codeLumaMode(out_, cdfs_, b, size4, bx, by);
    if (chroma) codeChromaMode(out_, cdfs_, b, size4);
    if (!empty)
        for (const Coded& c : coded_) codeLevels(out_, cdfs_, c.context, c.levels);
    leaveBlock(size4, bx, by, b.mode, empty, level < 4 ? kPartNone[level] : 0x1f);
}

template <class Out>
void TileEncoder::codePartition(Out& out, int level, int bx, int by, bool split) {
    const int half = 8 >> level;
    const bool right = f_.w4 > bx + half, below = f_.h4 > by + half;
    if (!right && !below) return;
    const int a = around_.above.part[(bx & 15) >> 1] >> (3 - level) & 1;
    const int l = around_.left.part[(by & 15) >> 1] >> (3 - level) & 1;
    const int ctx = a + 2 * l;
    if (level == 3) {   // always whole: pictures end on 8 pixels
        out.symbol(cdfs_.partition8[ctx], split ? 3 : 0, 3);
        return;
    }
    uint16_t* c = cdfs_.partition[level][ctx];
    if (right && below) {
        out.symbol(c, split ? 3 : 0, 9);
        return;
    }
    // Half of it is past the picture: only whether it is cut in four or two.
    const int p = right ? c[1] - c[4] + c[5] + c[8] - c[7] : c[0] - c[1] + c[2] - c[6] + c[7] - c[8];
    out.bit(p, split);
}

void TileEncoder::copyBlock(int size4, int bx, int by, std::vector<uint16_t>& to, bool restore) {
    uint16_t* at = to.data();
    for (int plane = 0; plane < f_.planes; ++plane) {
        const int half = plane ? f_.halved : 0;
        const int n = size4 * 4 >> half;
        const int stride = f_.stride[plane];
        uint16_t* r = f_.recon[plane].data() + (by * 4 >> half) * stride + (bx * 4 >> half);
        for (int y = 0; y < n; ++y, r += stride, at += n) {
            if (restore) std::copy_n(at, n, r);
            else std::copy_n(r, n, at);
        }
    }
}

float TileEncoder::search(int level, int index, int bx, int by, bool topRight, bool bottomLeft) {
    if (bx >= f_.w4 || by >= f_.h4) return 0;
    const int size4 = 16 >> level;
    const bool whole = level > 0 && bx + size4 <= f_.w4 && by + size4 <= f_.h4;
    const Around before = around_;
    Around after;
    float alone = 0;
    if (whole) {
        CostCounter cost;
        codePartition(cost, level, bx, by, false);
        const Reach reach{topRight, bottomLeft, topRight, bottomLeft};
        bool settled = false;
        alone = lambda_ * cost.bits + searchBlock(blocks_[level][std::size_t(index)], level, bx, by, reach, settled);
        if (settled) {
            split_[level][index] = false;
            return alone;
        }
        after = around_;
        copyBlock(size4, bx, by, kept_[level], false);
        around_ = before;
    }
    CostCounter cost;
    codePartition(cost, level, bx, by, true);
    float parts = lambda_ * cost.bits;
    const int half = size4 / 2;
    for (int n = 0; n < 4 && !(whole && parts >= alone); ++n) {
        const int x = bx + (n & 1) * half, y = by + (n >> 1) * half;
        const bool tr = !(n == 3 || (n == 1 && !topRight));
        const bool bl = n == 0 || (n == 2 && bottomLeft);
        if (level < 3) {
            parts += search(level + 1, index * 4 + n, x, y, tr, bl);
        } else {
            const bool own = f_.halved == 0;
            const Reach reach{tr, bl, own ? tr : topRight, own ? bl : bottomLeft};
            bool settled = false;
            parts += searchBlock(blocks_[4][std::size_t(index * 4 + n)], 4, x, y, reach, settled);
        }
    }
    split_[level][index] = !(whole && parts >= alone);
    if (!split_[level][index]) {
        copyBlock(size4, bx, by, kept_[level], true);
        around_ = after;
        return alone;
    }
    return parts;
}

void TileEncoder::write(int level, int index, int bx, int by, bool topRight, bool bottomLeft) {
    if (bx >= f_.w4 || by >= f_.h4) return;
    const bool split = split_[level][index];
    codePartition(out_, level, bx, by, split);
    if (!split) {
        const Reach reach{topRight, bottomLeft, topRight, bottomLeft};
        writeBlock(blocks_[level][std::size_t(index)], level, bx, by, reach);
        return;
    }
    const int half = 8 >> level;
    for (int n = 0; n < 4; ++n) {
        const int x = bx + (n & 1) * half, y = by + (n >> 1) * half;
        const bool tr = !(n == 3 || (n == 1 && !topRight));
        const bool bl = n == 0 || (n == 2 && bottomLeft);
        if (level < 3) {
            write(level + 1, index * 4 + n, x, y, tr, bl);
        } else {
            const bool own = f_.halved == 0;
            const Reach reach{tr, bl, own ? tr : topRight, own ? bl : bottomLeft};
            writeBlock(blocks_[4][std::size_t(index * 4 + n)], 4, x, y, reach);
        }
    }
}

}  // namespace bro::render::av1
