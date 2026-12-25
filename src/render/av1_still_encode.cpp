#include "render/av1_still_encode.h"

#include "render/av1_still_tables.h"
#include "render/av1_still_tile.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <thread>

namespace bro::render::av1 {

namespace {

class Bits {
public:
    void put(uint32_t v, int n) {
        while (n-- > 0) {
            if (!used_) bytes.push_back(0);
            bytes.back() |= uint8_t((v >> n & 1) << (7 - used_));
            used_ = (used_ + 1) & 7;
        }
    }
    void align() { used_ = 0; }
    std::vector<uint8_t> bytes;

private:
    int used_ = 0;
};

int log2Up(int unit, int target) {
    int k = 0;
    while ((unit << k) < target) ++k;
    return k;
}

int levelOf(const Still& s) {
    struct Limit {
        int level;
        int64_t area;
        int w, h;
    };
    static constexpr Limit kLimits[] = {{0, 147456, 2048, 1152},      {1, 278784, 2816, 1584},   {4, 665856, 4352, 2448},
                                        {5, 1065024, 5504, 3096},     {8, 2359296, 6144, 3456},  {12, 8912896, 8192, 4352},
                                        {16, 35651584, 16384, 8704}};
    for (const Limit& l : kLimits)
        if (int64_t(s.width) * s.height <= l.area && s.width <= l.w && s.height <= l.h) return l.level;
    return 31;   // no level's limits
}

int profileOf(const Still& s) { return s.mono || s.halved ? 0 : 1; }

struct Tiling {
    int log2Cols = 0, log2Rows = 0;
    int minCols = 0, maxCols = 0, minRows = 0, maxRows = 0;
    int colWidth = 0, rowHeight = 0;   // in superblocks
};

// Tiles are cut from the size alone, so a picture's bytes are the same on
// every machine; each is at least 512 pixels wide and high.
Tiling tilingOf(int sbw, int sbh) {
    Tiling t;
    t.minCols = log2Up(64, sbw);
    t.maxCols = log2Up(1, std::min(sbw, 64));
    t.maxRows = log2Up(1, std::min(sbh, 64));
    const int minTiles = std::max(log2Up(4096 * 2304 >> 12, sbw * sbh), t.minCols);
    t.log2Cols = t.minCols;
    while (t.log2Cols < std::min(t.maxCols, 3) && (sbw >> (t.log2Cols + 1)) >= 8) ++t.log2Cols;
    t.minRows = std::max(minTiles - t.log2Cols, 0);
    t.log2Rows = t.minRows;
    while (t.log2Rows < std::min(t.maxRows, 3) && (sbh >> (t.log2Rows + 1)) >= 8) ++t.log2Rows;
    t.colWidth = 1 + ((sbw - 1) >> t.log2Cols);
    t.rowHeight = 1 + ((sbh - 1) >> t.log2Rows);
    return t;
}

std::vector<uint8_t> sequenceHeader(const Still& s) {
    Bits b;
    b.put(uint32_t(profileOf(s)), 3);
    b.put(1, 1);   // still_picture
    b.put(1, 1);   // reduced_still_picture_header
    b.put(uint32_t(levelOf(s)), 5);
    const int wb = std::bit_width(unsigned(std::max(s.width - 1, 1)));
    const int hb = std::bit_width(unsigned(std::max(s.height - 1, 1)));
    b.put(uint32_t(wb - 1), 4);
    b.put(uint32_t(hb - 1), 4);
    b.put(uint32_t(s.width - 1), wb);
    b.put(uint32_t(s.height - 1), hb);
    b.put(0, 1);                    // 128x128 superblocks
    b.put(0, 1);                    // filter intra
    b.put(0, 1);                    // intra edge filter
    b.put(0, 1);                    // super-resolution
    b.put(s.qIndex ? 1 : 0, 1);     // the directional enhancement filter
    b.put(0, 1);                    // loop restoration
    b.put(s.bitDepth > 8, 1);
    if (profileOf(s) != 1) b.put(s.mono, 1);
    b.put(1, 1);                    // colour description follows
    b.put(uint32_t(s.primaries), 8);
    b.put(uint32_t(s.transfer), 8);
    b.put(uint32_t(s.matrix), 8);
    if (s.mono) {
        b.put(s.fullRange, 1);
    } else {
        const bool rgb = s.primaries == 1 && s.transfer == 13 && s.matrix == 0;
        if (!rgb) {
            b.put(s.fullRange, 1);
            if (s.halved) b.put(0, 2);   // where chroma lies: not said, the middle
        }
        b.put(0, 1);                // separate U and V quantisers
    }
    b.put(0, 1);                    // film grain
    b.put(1, 1);                    // trailing bits
    return std::move(b.bytes);
}

// How strongly the decoder smooths block edges at this quantiser, for a key
// frame.
int deblockLevel(const Still& s) {
    const int step = kQuant[s.bitDepth > 8][s.qIndex][1];
    const int level = s.bitDepth > 8 ? ((step * 20723 + 1015158 + (1 << 19)) >> 20) - 4
                                     : (step * 17563 - 421574 + (1 << 17)) >> 18;
    return std::clamp(level, 0, 63);
}

// The directional filter's strengths, main then second, for luma or chroma.
uint32_t enhanceStrength(const Still& s, bool chroma) {
    const float q = float(kQuant[s.bitDepth > 8][s.qIndex][1] >> (s.bitDepth - 8));
    const auto at = [q](float a, float b, float c, int top) {
        return uint32_t(std::clamp(int(std::lround(q * q * a + q * b + c)), 0, top));
    };
    return chroma ? at(-0.0000130790995f, 0.012892405f, -0.00748388f, 15) << 2 |
                        at(0.0000032651783f, 0.00035520183f, 0.00228092f, 3)
                  : at(0.0000033731974f, 0.008070594f, 0.0187634f, 15) << 2 |
                        at(0.0000029167343f, 0.0027798624f, 0.0079405f, 3);
}

void frameHeader(Bits& b, const Still& s, const Tiling& t) {
    b.put(0, 1);   // disable_cdf_update
    b.put(0, 1);   // allow_screen_content_tools
    b.put(0, 1);   // a render size of its own
    b.put(1, 1);   // uniform tiles
    for (int i = t.minCols; i < t.maxCols; ++i) {
        b.put(i < t.log2Cols, 1);
        if (i >= t.log2Cols) break;
    }
    for (int i = t.minRows; i < t.maxRows; ++i) {
        b.put(i < t.log2Rows, 1);
        if (i >= t.log2Rows) break;
    }
    if (t.log2Cols || t.log2Rows) {
        b.put(0, t.log2Cols + t.log2Rows);   // context_update_tile_id
        b.put(3, 2);                         // tile sizes in four bytes
    }
    b.put(uint32_t(s.qIndex), 8);
    b.put(0, 1);                    // Y DC delta
    if (!s.mono) b.put(0, 2);       // U and V, DC and AC
    b.put(0, 1);                    // quantiser matrices
    b.put(0, 1);                    // segmentation
    if (s.qIndex) {
        b.put(0, 1);                // delta_q_present
        const uint32_t level = uint32_t(deblockLevel(s));
        b.put(level, 6);
        b.put(level, 6);
        if (!s.mono && level) {
            b.put(level, 6);
            b.put(level, 6);
        }
        b.put(0, 3);                // sharpness
        b.put(0, 1);                // deltas by reference and mode
        b.put(uint32_t(s.qIndex >> 6), 2);   // damping, less 3
        b.put(0, 2);                // one strength for the whole frame
        b.put(enhanceStrength(s, false), 6);
        if (!s.mono) b.put(enhanceStrength(s, true), 6);
        b.put(0, 1);                // the largest transform each block takes
    }
    b.put(0, 1);                    // reduced_tx_set
}

void putObu(std::vector<uint8_t>& out, int type, const std::vector<uint8_t>& body) {
    out.push_back(uint8_t(type << 3 | 2));   // with its size
    std::size_t n = body.size();
    do {
        out.push_back(uint8_t((n & 0x7F) | (n > 0x7F ? 0x80 : 0)));
        n >>= 7;
    } while (n);
    out.insert(out.end(), body.begin(), body.end());
}

// A plane with its last column and row repeated out to the coded size.
void padPlane(const std::vector<uint16_t>& from, int w, int h, std::vector<uint16_t>& to, int stride, int rows) {
    to.resize(std::size_t(stride) * std::size_t(rows));
    for (int y = 0; y < rows; ++y) {
        const uint16_t* s = from.data() + std::size_t(std::min(y, h - 1)) * std::size_t(w);
        uint16_t* d = to.data() + std::size_t(y) * std::size_t(stride);
        std::copy_n(s, w, d);
        std::fill(d + w, d + stride, s[w - 1]);
    }
}

}  // namespace

bool encodeStill(const Still& s, CodedStill& out, std::string* why) {
    const auto refuse = [why](const char* reason) {
        if (why) *why = reason;
        return false;
    };
    out = CodedStill{};
    if (s.width < 1 || s.height < 1) return refuse("an AV1 picture has at least one pixel");
    if (s.width > 65536 || s.height > 65536 || int64_t(s.width) * s.height > (int64_t(1) << 28))
        return refuse("the picture is larger than the AV1 encoder takes");
    if (s.bitDepth != 8 && s.bitDepth != 10) return refuse("the AV1 encoder makes 8 and 10 bit pictures");
    if (s.qIndex < 0 || s.qIndex > 255) return refuse("the quantiser index is 0 to 255");

    Frame f;
    f.bitDepth = s.bitDepth;
    f.planes = s.mono ? 1 : 3;
    f.halved = !s.mono && s.halved ? 1 : 0;
    f.qIndex = s.qIndex;
    f.lossless = s.qIndex == 0;
    f.w4 = ((s.width + 7) >> 3) << 1;
    f.h4 = ((s.height + 7) >> 3) << 1;
    for (int p = 0; p < f.planes; ++p) {
        const int half = p ? f.halved : 0;
        const int w = (s.width + half) >> half, h = (s.height + half) >> half;
        if (s.planes[p].size() != std::size_t(w) * std::size_t(h)) return refuse("a plane is not the picture's size");
        f.stride[p] = f.w4 * 4 >> half;
        padPlane(s.planes[p], w, h, f.source[p], f.stride[p], f.h4 * 4 >> half);
        f.recon[p] = f.source[p];
    }

    const int sbw = (f.w4 + 15) >> 4, sbh = (f.h4 + 15) >> 4;
    const Tiling tiling = tilingOf(sbw, sbh);
    struct Area {
        int x0, y0, x1, y1;
    };
    std::vector<Area> areas;
    for (int y = 0; y < sbh; y += tiling.rowHeight)
        for (int x = 0; x < sbw; x += tiling.colWidth)
            areas.push_back({x * 16, y * 16, std::min((x + tiling.colWidth) * 16, f.w4),
                             std::min((y + tiling.rowHeight) * 16, f.h4)});

    std::vector<std::vector<uint8_t>> tiles(areas.size());
    std::atomic<std::size_t> next{0};
    const auto work = [&] {
        for (std::size_t i = next++; i < areas.size(); i = next++) {
            const Area& a = areas[i];
            tiles[i] = TileEncoder(f, a.x0, a.y0, a.x1, a.y1).run();
        }
    };
    const std::size_t hands = std::min<std::size_t>(areas.size(), std::clamp(std::thread::hardware_concurrency(), 1u, 8u));
    std::vector<std::thread> threads;
    for (std::size_t i = 1; i < hands; ++i) threads.emplace_back(work);
    work();
    for (std::thread& t : threads) t.join();

    putObu(out.obus, 1, sequenceHeader(s));
    Bits b;
    frameHeader(b, s, tiling);
    b.align();
    if (tiles.size() > 1) {
        b.put(0, 1);   // every tile is in this group
        b.align();
    }
    std::vector<uint8_t> frame = std::move(b.bytes);
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        if (i + 1 < tiles.size()) {
            const std::size_t n = tiles[i].size() - 1;
            for (int k = 0; k < 4; ++k) frame.push_back(uint8_t(n >> (8 * k)));
        }
        frame.insert(frame.end(), tiles[i].begin(), tiles[i].end());
    }
    putObu(out.obus, 6, frame);

    const int halved = s.mono || s.halved ? 1 : 0;
    out.config[0] = 0x81;
    out.config[1] = uint8_t(profileOf(s) << 5 | levelOf(s));
    out.config[2] = uint8_t((s.bitDepth > 8 ? 0x40 : 0) | (s.mono ? 0x10 : 0) | halved << 3 | halved << 2);
    out.config[3] = 0;
    return true;
}

}  // namespace bro::render::av1
