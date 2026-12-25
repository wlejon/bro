#include "render/av1_still_predict.h"

#include "render/av1_still_tables.h"

#include <algorithm>
#include <bit>
#include <cstdlib>

namespace bro::render::av1 {

namespace {

void fill(uint16_t* dst, int stride, int n, int v) {
    for (int y = 0; y < n; ++y) std::fill_n(dst + y * stride, n, uint16_t(v));
}

void dc(const Edges& e, int n, int bitDepth, uint16_t* dst, int stride) {
    const uint16_t* c = e.corner();
    const int log = std::countr_zero(unsigned(n));
    int top = 0, left = 0;
    for (int i = 0; i < n; ++i) {
        top += c[1 + i];
        left += c[-1 - i];
    }
    int v;
    if (e.left && e.top) v = (top + left + n) >> (log + 1);
    else if (e.left) v = (left + n / 2) >> log;
    else if (e.top) v = (top + n / 2) >> log;
    else v = 1 << (bitDepth - 1);
    fill(dst, stride, n, v);
}

void vertical(const Edges& e, int n, uint16_t* dst, int stride) {
    for (int y = 0; y < n; ++y) std::copy_n(e.corner() + 1, n, dst + y * stride);
}

void horizontal(const Edges& e, int n, uint16_t* dst, int stride) {
    for (int y = 0; y < n; ++y) std::fill_n(dst + y * stride, n, e.corner()[-1 - y]);
}

// Below 90 degrees: along the top edge, away to the right.
void fromTopRight(const Edges& e, int angle, int n, uint16_t* dst, int stride) {
    const uint16_t* top = e.corner() + 1;
    const int dx = kAngleStep[angle >> 1];
    const int end = 2 * n - 1;
    for (int y = 0; y < n; ++y) {
        const int pos = (y + 1) * dx;
        const int f = pos & 0x3E;
        const int base = pos >> 6;
        uint16_t* row = dst + y * stride;
        for (int x = 0; x < n; ++x) {
            const int b = base + x;
            row[x] = b < end ? uint16_t((top[b] * (64 - f) + top[b + 1] * f + 32) >> 6) : top[end];
        }
    }
}

// Between 90 and 180: from both edges and the corner.
void fromTopLeft(const Edges& e, int angle, int n, uint16_t* dst, int stride) {
    const uint16_t* corner = e.corner();
    const uint16_t* left = corner - 1;
    const int dy = kAngleStep[(angle - 90) >> 1];
    const int dx = kAngleStep[(180 - angle) >> 1];
    for (int y = 0; y < n; ++y) {
        const int pos = 64 - (y + 1) * dx;
        const int fx = pos & 0x3E;
        const int base = pos >> 6;
        uint16_t* row = dst + y * stride;
        for (int x = 0; x < n; ++x) {
            const int b = base + x;
            if (b >= 0) {
                row[x] = uint16_t((corner[b] * (64 - fx) + corner[b + 1] * fx + 32) >> 6);
            } else {
                const int down = (y << 6) - (x + 1) * dy;
                const int by = down >> 6;
                const int fy = down & 0x3E;
                row[x] = uint16_t((left[-by] * (64 - fy) + left[-(by + 1)] * fy + 32) >> 6);
            }
        }
    }
}

// Above 180: along the left edge, away downwards.
void fromBottomLeft(const Edges& e, int angle, int n, uint16_t* dst, int stride) {
    const uint16_t* left = e.corner() - 1;
    const int dy = kAngleStep[(270 - angle) >> 1];
    const int end = 2 * n - 1;
    for (int x = 0; x < n; ++x) {
        const int pos = (x + 1) * dy;
        const int f = pos & 0x3E;
        const int base = pos >> 6;
        for (int y = 0; y < n; ++y) {
            const int b = base + y;
            dst[y * stride + x] =
                b < end ? uint16_t((left[-b] * (64 - f) + left[-(b + 1)] * f + 32) >> 6) : left[-end];
        }
    }
}

void smooth(const Edges& e, int mode, int n, uint16_t* dst, int stride) {
    const uint16_t* c = e.corner();
    const uint8_t* w = kSmoothWeights[std::countr_zero(unsigned(n)) - 2];
    const int right = c[n];
    const int bottom = c[-n];
    for (int y = 0; y < n; ++y) {
        uint16_t* row = dst + y * stride;
        const int l = c[-1 - y];
        for (int x = 0; x < n; ++x) {
            const int v = w[y] * c[1 + x] + (256 - w[y]) * bottom;
            const int h = w[x] * l + (256 - w[x]) * right;
            row[x] = uint16_t(mode == kSmooth    ? (v + h + 256) >> 9
                              : mode == kSmoothV ? (v + 128) >> 8
                                                 : (h + 128) >> 8);
        }
    }
}

void paeth(const Edges& e, int n, uint16_t* dst, int stride) {
    const uint16_t* c = e.corner();
    const int tl = c[0];
    for (int y = 0; y < n; ++y) {
        const int l = c[-1 - y];
        for (int x = 0; x < n; ++x) {
            const int t = c[1 + x];
            const int base = l + t - tl;
            const int dl = std::abs(l - base), dt = std::abs(t - base), dc = std::abs(tl - base);
            dst[y * stride + x] = uint16_t(dl <= dt && dl <= dc ? l : dt <= dc ? t : tl);
        }
    }
}

}  // namespace

void readEdges(Edges& e, const uint16_t* block, int stride, int n, bool haveLeft, bool haveTop, bool topRight,
               bool bottomLeft, int toRight, int below, int bitDepth) {
    uint16_t* c = e.corner();
    const uint16_t* above = block - stride;
    const int middle = 1 << (bitDepth - 1);
    e.left = haveLeft;
    e.top = haveTop;
    if (haveLeft) {
        const int have = std::min(bottomLeft ? 2 * n : n, below);
        for (int i = 0; i < have; ++i) c[-1 - i] = block[i * stride - 1];
        for (int i = have; i < 2 * n; ++i) c[-1 - i] = c[-have];
    } else {
        const uint16_t v = haveTop ? above[0] : uint16_t(middle + 1);
        for (int i = 0; i < 2 * n; ++i) c[-1 - i] = v;
    }
    if (haveTop) {
        const int have = std::min(topRight ? 2 * n : n, toRight);
        for (int i = 0; i < have; ++i) c[1 + i] = above[i];
        for (int i = have; i < 2 * n; ++i) c[1 + i] = c[have];
    } else {
        const uint16_t v = haveLeft ? block[-1] : uint16_t(middle - 1);
        for (int i = 0; i < 2 * n; ++i) c[1 + i] = v;
    }
    c[0] = haveLeft ? (haveTop ? above[-1] : block[-1]) : haveTop ? above[0] : uint16_t(middle);
}

void predict(const Edges& e, int mode, int delta, int n, int bitDepth, uint16_t* dst, int stride) {
    static constexpr int kAngles[8] = {90, 180, 45, 135, 113, 157, 203, 67};
    if (isDirectional(mode)) {
        const int angle = kAngles[mode - kV] + 3 * delta;
        if (angle < 90 && e.top) fromTopRight(e, angle, n, dst, stride);
        else if (angle <= 90) vertical(e, n, dst, stride);
        else if (angle < 180) fromTopLeft(e, angle, n, dst, stride);
        else if (angle > 180 && e.left) fromBottomLeft(e, angle, n, dst, stride);
        else horizontal(e, n, dst, stride);
        return;
    }
    switch (mode) {
        case kSmooth:
        case kSmoothV:
        case kSmoothH: smooth(e, mode, n, dst, stride); break;
        case kPaeth:
            if (e.left && e.top) paeth(e, n, dst, stride);
            else if (e.top) vertical(e, n, dst, stride);
            else if (e.left) horizontal(e, n, dst, stride);
            else fill(dst, stride, n, 1 << (bitDepth - 1));
            break;
        default: dc(e, n, bitDepth, dst, stride); break;
    }
}

void lumaForChroma(const uint16_t* luma, int stride, int n, bool halved, int16_t* ac) {
    int sum = 0;
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            int v;
            if (halved) {
                const uint16_t* p = luma + 2 * y * stride + 2 * x;
                v = (p[0] + p[1] + p[stride] + p[stride + 1]) << 1;
            } else {
                v = luma[y * stride + x] << 3;
            }
            ac[y * n + x] = int16_t(v);
            sum += v;
        }
    }
    const int log = 2 * std::countr_zero(unsigned(n));
    const int mean = (sum + ((1 << log) >> 1)) >> log;
    for (int i = 0; i < n * n; ++i) ac[i] = int16_t(ac[i] - mean);
}

void addLuma(const int16_t* ac, int alpha, int n, int bitDepth, uint16_t* dst, int stride) {
    const int top = (1 << bitDepth) - 1;
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const int d = alpha * ac[y * n + x];
            const int by = (std::abs(d) + 32) >> 6;
            dst[y * stride + x] = uint16_t(std::clamp(dst[y * stride + x] + (d < 0 ? -by : by), 0, top));
        }
    }
}

}  // namespace bro::render::av1
