#pragma once

// One tile of an AV1 key frame: which blocks it is cut into, how each is
// predicted, and the coded bytes.

#include "render/av1_still_coefs.h"
#include "render/av1_still_entropy.h"
#include "render/av1_still_predict.h"

#include <cstdint>
#include <vector>

namespace bro::render::av1 {

// The picture being coded. Planes are Y, U, V, one uint16_t a sample, filled
// out to the 8 pixel units blocks are laid on by repeating the last pixels.
struct Frame {
    int bitDepth = 8;
    int planes = 3;          // 1: luma only
    int halved = 0;          // 1: chroma has half the width and height (4:2:0)
    int qIndex = 0;
    bool lossless = false;
    int w4 = 0, h4 = 0;      // in units of 4 luma pixels, even
    int stride[3] = {};
    std::vector<uint16_t> source[3];
    std::vector<uint16_t> recon[3];   // as the decoder has it before its loop filters
};

class TileEncoder {
public:
    // The tile's area, in units of 4 luma pixels.
    TileEncoder(Frame& frame, int x0, int y0, int x1, int y1);
    std::vector<uint8_t> run();

private:
    struct Side {                 // along one edge of a superblock
        uint8_t skip[16];
        uint8_t mode[16];
        uint8_t part[8];
        uint8_t coef[3][16];
    };
    struct Around {
        Side above, left;
    };
    struct Block {
        uint8_t mode = kDc;
        int8_t delta = 0;
        TxType tx = TxType::DctDct;
        uint8_t uvMode = kDc;
        int8_t uvDelta = 0;
        int8_t alpha[2] = {0, 0};
    };
    // Which pixels past a block's top and left edges are there already: for
    // its luma, and for its chroma.
    struct Reach {
        bool topRight = false, bottomLeft = false;
        bool uvTopRight = false, uvBottomLeft = false;
    };
    // A block's place in one plane.
    struct Place {
        int plane;
        int x, y;         // in units of 4 of the plane's pixels
        int n4;           // its side in those units
        int txSize;       // 0..3
        bool topRight, bottomLeft;
    };
    struct Trial {
        float error = 0;
        float bits = 0;
        bool empty = true;
    };
    struct Candidate {
        uint8_t mode;
        int8_t delta;
        float score;
    };

    float search(int level, int index, int bx, int by, bool topRight, bool bottomLeft);
    void write(int level, int index, int bx, int by, bool topRight, bool bottomLeft);
    float searchBlock(Block& b, int level, int bx, int by, const Reach& reach, bool& settled);
    void writeBlock(const Block& b, int level, int bx, int by, const Reach& reach);

    void searchLuma(Block& b, const Place& p, int size4, Trial& best, float& bestBits);
    void searchChroma(Block& b, const Place& u, const Place& v, int size4, int bx, int by, Trial& best, float& bestBits);

    Place placeOf(int plane, int size4, int bx, int by, const Reach& reach) const;
    bool hasChroma(int size4, int bx, int by) const;
    bool cflAllowed(int size4) const;
    Edges edgesAt(const Place& p, int tx, int ty) const;
    Trial codePlane(const Block& b, const Place& p, int size4, bool keep);
    CoefContext contextAt(const Block& b, const Place& p, int size4, int tx, int ty);
    void score(const Place& p, std::vector<Candidate>& list) const;
    int alphaFor(const Place& p) const;
    void readLuma(int size4, int bx, int by);
    void copyBlock(int size4, int bx, int by, std::vector<uint16_t>& to, bool restore);

    float lumaModeBits(const Block& b, int size4, int bx, int by) const;
    float chromaModeBits(const Block& b, int size4) const;
    template <class Out>
    void codeLumaMode(Out& out, Cdfs& c, const Block& b, int size4, int bx, int by) const;
    template <class Out>
    void codeChromaMode(Out& out, Cdfs& c, const Block& b, int size4) const;
    template <class Out>
    void codePartition(Out& out, int level, int bx, int by, bool split);
    int skipContext(int bx, int by) const;
    void leaveBlock(int size4, int bx, int by, int mode, bool skip, int part);

    Frame& f_;
    int x0_, y0_, x1_, y1_;
    Cdfs cdfs_;
    RangeEncoder out_;
    std::vector<Side> aboveRow_;
    Around around_;
    float lambda_ = 0;
    float scoreLambda_ = 0;

    bool split_[4][64] = {};
    std::vector<Block> blocks_[5];
    std::vector<uint16_t> kept_[5];

    int16_t ac_[32 * 32];
    std::vector<int32_t> levels_[3];
    struct Coded {
        CoefContext context;
        Levels levels;
    };
    std::vector<Coded> coded_;
};

}  // namespace bro::render::av1
