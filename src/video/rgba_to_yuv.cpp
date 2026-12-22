#include "video/rgba_to_yuv.h"

#include <algorithm>

namespace bro::video {

namespace {
inline uint8_t clip(int v) {
    return static_cast<uint8_t>(std::clamp(v, 0, 255));
}
}

void rgbaToI420(const uint8_t* rgba, int srcStride,
                int width, int height,
                uint8_t* y, int strideY,
                uint8_t* u, int strideU,
                uint8_t* v, int strideV) {
    if (!rgba || !y || !u || !v || width <= 0 || height <= 0) return;
    if (srcStride <= 0) srcStride = width * 4;
    if (strideY <= 0) strideY = width;
    if (strideU <= 0) strideU = width / 2;
    if (strideV <= 0) strideV = width / 2;
    const int chromaW = width / 2;
    const int chromaH = height / 2;
    if (srcStride < width * 4 || strideY < width || strideU < chromaW || strideV < chromaW) return;

    // Y plane: per-pixel BT.709 limited-range luma.
    // Coefficients * 65536: at * 256 a pure colour's zero comes back as 2.
    for (int row = 0; row < height; ++row) {
        const uint8_t* src = rgba + static_cast<size_t>(row) * srcStride;
        uint8_t* dst = y + static_cast<size_t>(row) * strideY;
        for (int col = 0; col < width; ++col) {
            const int r = src[0], g = src[1], b = src[2];
            // Y = 0.183 R + 0.614 G + 0.062 B + 16
            const int yi = (11966 * r + 40254 * g + 4064 * b + 32768) >> 16;
            dst[col] = clip(yi + 16);
            src += 4;
        }
    }

    // U / V planes: box-average each 2x2 RGB block, then apply chroma matrix.
    // Odd trailing row/col is just dropped — width/height are required even
    // by the contract.
    for (int row = 0; row < chromaH; ++row) {
        const uint8_t* r0 = rgba + static_cast<size_t>(row * 2) * srcStride;
        const uint8_t* r1 = rgba + static_cast<size_t>(row * 2 + 1) * srcStride;
        uint8_t* uOut = u + static_cast<size_t>(row) * strideU;
        uint8_t* vOut = v + static_cast<size_t>(row) * strideV;
        for (int col = 0; col < chromaW; ++col) {
            const int idx0 = col * 8;     // 2 pixels * 4 bytes
            const int idx1 = idx0 + 4;
            const int rAvg = (r0[idx0] + r0[idx1] + r1[idx0] + r1[idx1] + 2) >> 2;
            const int gAvg = (r0[idx0+1] + r0[idx1+1] + r1[idx0+1] + r1[idx1+1] + 2) >> 2;
            const int bAvg = (r0[idx0+2] + r0[idx1+2] + r1[idx0+2] + r1[idx1+2] + 2) >> 2;
            // U = -0.101 R - 0.339 G + 0.439 B + 128
            // V =  0.439 R - 0.399 G - 0.040 B + 128
            const int ui = (-6596 * rAvg - 22189 * gAvg + 28785 * bAvg + 32768) >> 16;
            const int vi = (28785 * rAvg - 26145 * gAvg - 2640 * bAvg + 32768) >> 16;
            uOut[col] = clip(ui + 128);
            vOut[col] = clip(vi + 128);
        }
    }
}

} // namespace bro::video
