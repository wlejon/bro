#include "render/pixel_convert.h"

#include <include/core/SkPixmap.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace bro::render {

namespace {

float halfToFloat(uint16_t h) {
    const uint32_t sign = static_cast<uint32_t>(h & 0x8000u) << 16;
    uint32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x3FFu;
    uint32_t bits;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {  // subnormal
            exp = 127 - 15 + 1;
            while (!(mant & 0x400u)) {
                mant <<= 1;
                --exp;
            }
            bits = sign | (exp << 23) | ((mant & 0x3FFu) << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 127 - 15) << 23) | (mant << 13);
    }
    float f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

// The PQ signal at 4096 levels to light relative to SDR white (present.bk's
// pq_decode / 203), and linear 0..1 at 4096 levels to sRGB bytes.
constexpr int kLevels = 4096;
struct PqTables {
    std::array<float, kLevels> pqToRel{};
    std::array<uint8_t, kLevels> linToSrgb{};
    PqTables() {
        constexpr double m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
        for (int i = 0; i < kLevels; ++i) {
            const double e = i / double(kLevels - 1);
            const double p = std::pow(e, 1.0 / m2);
            const double y = std::pow(std::max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
            pqToRel[i] = static_cast<float>(y * 10000.0 / 203.0);
            const double l = i / double(kLevels - 1);
            const double s = l <= 0.0031308 ? l * 12.92 : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055;
            linToSrgb[i] = static_cast<uint8_t>(std::clamp(s * 255.0 + 0.5, 0.0, 255.0));
        }
    }
};

int level(float v) { return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * (kLevels - 1) + 0.5f); }

}  // namespace

void pqHalfToRgba8(uint8_t* dst, const void* src, size_t pixels) {
    static const PqTables t;
    const auto* s = static_cast<const uint16_t*>(src);
    for (size_t i = 0; i < pixels; ++i, s += 4, dst += 4) {
        const float a = std::clamp(halfToFloat(s[3]), 0.0f, 1.0f);
        const float inv = a > 0.0f ? 1.0f / a : 0.0f;
        const float r = t.pqToRel[level(halfToFloat(s[0]) * inv)];
        const float g = t.pqToRel[level(halfToFloat(s[1]) * inv)];
        const float b = t.pqToRel[level(halfToFloat(s[2]) * inv)];
        // BT.2020 to BT.709 (present.bk's bt2020_to_bt709), premultiplied again.
        const float r7 = 1.6604910f * r - 0.5876411f * g - 0.0728499f * b;
        const float g7 = -0.1245505f * r + 1.1328999f * g - 0.0083494f * b;
        const float b7 = -0.0181508f * r - 0.1005789f * g + 1.1187297f * b;
        dst[0] = static_cast<uint8_t>(t.linToSrgb[level(r7)] * a + 0.5f);
        dst[1] = static_cast<uint8_t>(t.linToSrgb[level(g7)] * a + 0.5f);
        dst[2] = static_cast<uint8_t>(t.linToSrgb[level(b7)] * a + 0.5f);
        dst[3] = static_cast<uint8_t>(a * 255.0f + 0.5f);
    }
}

void copyPixels32(void* dst, size_t dstStride, const void* src, size_t srcStride,
                  uint32_t width, uint32_t height, bool swapRB) {
    const size_t rowBytes = static_cast<size_t>(width) * 4;
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    if (!swapRB) {
        if (dstStride == rowBytes && srcStride == rowBytes) {
            std::memcpy(d, s, rowBytes * height);
            return;
        }
        for (uint32_t y = 0; y < height; ++y)
            std::memcpy(d + y * dstStride, s + y * srcStride, rowBytes);
        return;
    }
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* rs = s + y * srcStride;
        uint8_t* rd = d + y * dstStride;
        for (uint32_t x = 0; x < width; ++x) {
            rd[0] = rs[2];
            rd[1] = rs[1];
            rd[2] = rs[0];
            rd[3] = rs[3];
            rs += 4;
            rd += 4;
        }
    }
}

std::vector<uint8_t> pixmapToRgba(const SkPixmap& pixmap) {
    const bool bgra = pixmap.colorType() == kBGRA_8888_SkColorType;
    if (!bgra && pixmap.colorType() != kRGBA_8888_SkColorType) return {};
    const auto w = static_cast<uint32_t>(pixmap.width());
    const auto h = static_cast<uint32_t>(pixmap.height());
    std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4);
    copyPixels32(rgba.data(), static_cast<size_t>(w) * 4, pixmap.addr(), pixmap.rowBytes(),
                 w, h, bgra);
    return rgba;
}

} // namespace bro::render
