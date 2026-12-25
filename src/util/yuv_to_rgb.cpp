#include "util/yuv_to_rgb.h"

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <vector>

namespace bro::util {

namespace {

// Saturation by table lookup rather than two compares per component.
//
// The fixed-point matrices below can produce anything in [-290, 548] after
// the >>8, so a 1024-entry table offset by 384 covers the range with
// room to spare. This matters because the conversion runs on every displayed
// frame: at 720p it is ~2.8 million lookups, and the branchy std::clamp
// version was measured at 3.3 ms a frame — a fifth of a 60 Hz budget, and
// thirty times what decoding the frame cost.
struct ClampTable {
    uint8_t v[1024];
    constexpr ClampTable() : v{} {
        for (int i = 0; i < 1024; ++i) {
            const int x = i - 384;
            v[i] = static_cast<uint8_t>(x < 0 ? 0 : (x > 255 ? 255 : x));
        }
    }
};
constexpr ClampTable kClamp{};

inline uint8_t sat(int v) { return kClamp.v[v + 384]; }

// Of eight bits, times 256: red from V, green from U and V, blue from U, and
// what luma counts for from its black.
struct Matrix { int rv, gu, gv, bu, y, black; };
constexpr Matrix kLimited[] = {{409, -100, -208, 516, 298, 16}, {459, -55, -136, 541, 298, 16}};
constexpr Matrix kFull[] = {{359, -88, -183, 454, 256, 0}, {403, -48, -120, 475, 256, 0}};

// Eight bits of BT.601 or BT.709, which is nearly every video.
struct Plain {
    using Sample = uint8_t;
    Matrix m;
    struct Chroma { int r, g, b; };

    static bool fits(const YuvColour& c) {
        return c.depth == 8 && !c.wide && c.transfer == YuvColour::Transfer::Sdr && c.matrix != YuvColour::Matrix::Bt2020;
    }
    explicit Plain(const YuvColour& c) : m((c.full ? kFull : kLimited)[c.matrix == YuvColour::Matrix::Bt709]) {}
    Chroma chroma(int u, int v) const {
        u -= 128, v -= 128;
        return {m.rv * v + 128, m.gu * u + m.gv * v + 128, m.bu * u + 128};
    }
    void put(int y, const Chroma& k, uint8_t* out) const {
        const int c = m.y * (y - m.black);
        out[0] = sat((c + k.r) >> 8);
        out[1] = sat((c + k.g) >> 8);
        out[2] = sat((c + k.b) >> 8);
        out[3] = 255;
    }
};

float toLinear(float s) { return s <= 0.04045f ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f); }
float fromLinear(float l) { return l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f; }

// The signal to light: of SDR's white, or HLG's of its scene.
float decode(YuvColour::Transfer t, float s) {
    switch (t) {
        case YuvColour::Transfer::Pq: {
            const float p = std::pow(s, 1.0f / 78.84375f);
            return std::pow(std::max(p - 0.8359375f, 0.0f) / (18.8515625f - 18.6875f * p), 1.0f / 0.1593017578125f) * (10000.0f / 203.0f);
        }
        case YuvColour::Transfer::Hlg:
            return s <= 0.5f ? s * s / 3.0f : (std::exp((s - 0.55991073f) / 0.17883277f) + 0.28466892f) / 12.0f;
        default: return toLinear(s);
    }
}

// Everything else, as video.bk has it.
template <class S>
struct Wide {
    using Sample = S;
    struct Chroma { float r, g, b; };
    static constexpr int kSteps = 4096;

    YuvColour c;
    float yScale, yBlack, cScale, grey, rv, gu, gv, bu;
    std::vector<float> light;       // of a signal
    std::vector<uint8_t> shown;     // of the root of light

    explicit Wide(const YuvColour& of) : c(of) {
        const float unit = float(1 << (c.depth - 8)), top = float((1 << c.depth) - 1);
        yBlack = c.full ? 0.0f : 16.0f * unit;
        yScale = 1.0f / (c.full ? top : 219.0f * unit);
        cScale = 1.0f / (c.full ? top : 224.0f * unit);
        grey = 128.0f * unit;
        switch (c.matrix) {
            case YuvColour::Matrix::Bt601: rv = 1.402f, gu = -0.344136f, gv = -0.714136f, bu = 1.772f; break;
            case YuvColour::Matrix::Bt709: rv = 1.5748f, gu = -0.187324f, gv = -0.468124f, bu = 1.8556f; break;
            case YuvColour::Matrix::Bt2020: rv = 1.4746f, gu = -0.164553f, gv = -0.571353f, bu = 1.8814f; break;
        }
        if (!throughLight()) return;
        light.resize(kSteps + 1);
        shown.resize(kSteps + 1);
        for (int i = 0; i <= kSteps; ++i) {
            const float at = float(i) / kSteps;
            light[size_t(i)] = decode(c.transfer, at);
            shown[size_t(i)] = uint8_t(fromLinear(at * at) * 255.0f + 0.5f);
        }
    }
    bool throughLight() const { return c.wide || c.transfer != YuvColour::Transfer::Sdr; }
    Chroma chroma(int u, int v) const {
        const float cu = (float(u) - grey) * cScale, cv = (float(v) - grey) * cScale;
        return {rv * cv, gu * cu + gv * cv, bu * cu};
    }
    void put(int y, const Chroma& k, uint8_t* out) const {
        const float l = (float(y) - yBlack) * yScale;
        float rgb[3] = {l + k.r, l + k.g, l + k.b};
        for (float& x : rgb) x = std::clamp(x, 0.0f, 1.0f);
        out[3] = 255;
        if (!throughLight()) {
            for (int i = 0; i < 3; ++i) out[i] = uint8_t(rgb[i] * 255.0f + 0.5f);
            return;
        }
        for (float& x : rgb) x = light[size_t(x * kSteps + 0.5f)];
        if (c.transfer == YuvColour::Transfer::Hlg) {
            // As a display of 1000 nits shows the scene (BT.2100).
            const float seen = 0.2627f * rgb[0] + 0.6780f * rgb[1] + 0.0593f * rgb[2];
            const float gain = std::pow(seen, 0.2f) * (1000.0f / 203.0f);
            for (float& x : rgb) x *= gain;
        }
        if (c.wide) {
            const float r = rgb[0], g = rgb[1], b = rgb[2];
            rgb[0] = std::max(1.6604910f * r - 0.5876411f * g - 0.0728499f * b, 0.0f);
            rgb[1] = std::max(-0.1245505f * r + 1.1328999f * g - 0.0083494f * b, 0.0f);
            rgb[2] = std::max(-0.0181508f * r - 0.1005789f * g + 1.1187297f * b, 0.0f);
        }
        if (c.transfer != YuvColour::Transfer::Sdr) {
            const float most = std::max({rgb[0], rgb[1], rgb[2]});
            if (most > kKnee) {
                const float s = (most - kKnee) / (1.0f - kKnee), end = (1000.0f / 203.0f - kKnee) / (1.0f - kKnee);
                const float to = kKnee + (1.0f - kKnee) * s * (1.0f + s / (end * end)) / (1.0f + s);
                for (float& x : rgb) x *= to / most;
            }
        }
        for (int i = 0; i < 3; ++i) out[i] = shown[size_t(std::sqrt(std::min(rgb[i], 1.0f)) * kSteps + 0.5f)];
    }
    static constexpr float kKnee = 0.5f;   // of SDR's white: below it light is as it was
};

template <class F>
void with(const YuvColour& c, F&& f) {
    if (Plain::fits(c)) f(Plain(c));
    else if (c.depth > 8) f(Wide<uint16_t>(c));
    else f(Wide<uint8_t>(c));
}

template <class S>
const S* rowOf(const uint8_t* plane, int stride, int row) {
    return reinterpret_cast<const S*>(plane + static_cast<size_t>(row) * stride);
}

} // namespace

void i420ToRgba(const uint8_t* y, const uint8_t* u, const uint8_t* v,
                int strideY, int strideU, int strideV,
                int width, int height,
                uint8_t* dst, int dstStride, const YuvColour& colour) {
    if (dstStride <= 0) dstStride = width * 4;
    with(colour, [&](const auto& to) {
        using S = typename std::decay_t<decltype(to)>::Sample;
        for (int row = 0; row < height; ++row) {
            const S* yRow = rowOf<S>(y, strideY, row);
            const S* uRow = rowOf<S>(u, strideU, row / 2);
            const S* vRow = rowOf<S>(v, strideV, row / 2);
            uint8_t* out = dst + static_cast<size_t>(row) * dstStride;
            // Two luma samples share one chroma sample in 4:2:0.
            int col = 0;
            for (; col + 1 < width; col += 2, out += 8) {
                const auto k = to.chroma(uRow[col >> 1], vRow[col >> 1]);
                to.put(yRow[col], k, out);
                to.put(yRow[col + 1], k, out + 4);
            }
            if (col < width) to.put(yRow[col], to.chroma(uRow[col >> 1], vRow[col >> 1]), out);
        }
    });
}

void yuvToRgba(const uint8_t* y, const uint8_t* u, const uint8_t* v,
               int strideY, int strideU, int strideV,
               int width, int height, int acrossShift, int downShift,
               uint8_t* dst, int dstStride, const YuvColour& colour) {
    if (acrossShift == 1 && downShift == 1)
        return i420ToRgba(y, u, v, strideY, strideU, strideV, width, height, dst, dstStride, colour);
    if (dstStride <= 0) dstStride = width * 4;
    with(colour, [&](const auto& to) {
        using S = typename std::decay_t<decltype(to)>::Sample;
        for (int row = 0; row < height; ++row) {
            const S* yRow = rowOf<S>(y, strideY, row);
            const S* uRow = rowOf<S>(u, strideU, row >> downShift);
            const S* vRow = rowOf<S>(v, strideV, row >> downShift);
            uint8_t* out = dst + static_cast<size_t>(row) * dstStride;
            for (int col = 0; col < width; ++col, out += 4)
                to.put(yRow[col], to.chroma(uRow[col >> acrossShift], vRow[col >> acrossShift]), out);
        }
    });
}

void i420ToRgbaScaled(const uint8_t* y, const uint8_t* u, const uint8_t* v,
                      int strideY, int strideU, int strideV,
                      int srcW, int srcH,
                      uint8_t* dst, int dstStride, int dstW, int dstH,
                      int rotationDegrees, const YuvColour& colour) {
    if (srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return;
    if (dstStride <= 0) dstStride = dstW * 4;

    const int rot = ((rotationDegrees % 360) + 360) % 360;
    const bool turned = (rot == 90 || rot == 270);

    // The destination box is stated in DISPLAY space — the picture the right
    // way up — and mapped back onto the stored frame per pixel below. At a
    // quarter turn the two disagree, which is the whole of what this does.
    const int dispW = turned ? srcH : srcW;
    const int dispH = turned ? srcW : srcH;

    const int cw = (srcW + 1) / 2, chh = (srcH + 1) / 2;

    with(colour, [&](const auto& to) {
    using S = typename std::decay_t<decltype(to)>::Sample;
    const int grey = 1 << (colour.depth - 1);
    for (int dy = 0; dy < dstH; ++dy) {
        int uy0 = static_cast<int>(static_cast<int64_t>(dy) * dispH / dstH);
        int uy1 = static_cast<int>(static_cast<int64_t>(dy + 1) * dispH / dstH);
        if (uy1 <= uy0) uy1 = uy0 + 1;
        if (uy1 > dispH) uy1 = dispH;

        uint8_t* out = dst + static_cast<size_t>(dy) * dstStride;
        for (int dx = 0; dx < dstW; ++dx) {
            int ux0 = static_cast<int>(static_cast<int64_t>(dx) * dispW / dstW);
            int ux1 = static_cast<int>(static_cast<int64_t>(dx + 1) * dispW / dstW);
            if (ux1 <= ux0) ux1 = ux0 + 1;
            if (ux1 > dispW) ux1 = dispW;

            // Undo the turn: which rectangle of the stored frame is this part
            // of the upright picture? A clockwise quarter turn puts the frame's
            // left edge along the top, which is why 90 reads x from the display
            // row and y backwards from the display column.
            int x0, x1, y0, y1;
            switch (rot) {
                case 90:  x0 = uy0;        x1 = uy1;
                          y0 = srcH - ux1; y1 = srcH - ux0; break;
                case 180: x0 = srcW - ux1; x1 = srcW - ux0;
                          y0 = srcH - uy1; y1 = srcH - uy0; break;
                case 270: x0 = srcW - uy1; x1 = srcW - uy0;
                          y0 = ux0;        y1 = ux1;        break;
                default:  x0 = ux0; x1 = ux1; y0 = uy0; y1 = uy1; break;
            }

            int64_t ySum = 0, yN = 0;
            for (int sy = y0; sy < y1; ++sy) {
                const S* row = rowOf<S>(y, strideY, sy);
                for (int sx = x0; sx < x1; ++sx) ySum += row[sx];
                yN += x1 - x0;
            }

            // Chroma is half resolution in both axes, so the same source box
            // maps to half the coordinates — and never to an empty range.
            int cy0 = y0 / 2, cy1 = (y1 + 1) / 2;
            int cx0 = x0 / 2, cx1 = (x1 + 1) / 2;
            if (cy1 <= cy0) cy1 = cy0 + 1;
            if (cx1 <= cx0) cx1 = cx0 + 1;
            if (cy1 > chh) cy1 = chh;
            if (cx1 > cw) cx1 = cw;

            int64_t uSum = 0, vSum = 0, cN = 0;
            for (int sy = cy0; sy < cy1; ++sy) {
                const S* uRow = rowOf<S>(u, strideU, sy);
                const S* vRow = rowOf<S>(v, strideV, sy);
                for (int sx = cx0; sx < cx1; ++sx) { uSum += uRow[sx]; vSum += vRow[sx]; }
                cN += cx1 - cx0;
            }

            to.put(int(yN ? ySum / yN : 0), to.chroma(int(cN ? uSum / cN : grey), int(cN ? vSum / cN : grey)), out);
            out += 4;
        }
    }
    });
}

} // namespace bro::util
