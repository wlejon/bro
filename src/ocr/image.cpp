#include "ocr/image.h"

#include "pdf/read/scan.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>

namespace bro::ocr {

namespace {

constexpr int kBins = 64;
using Bins = std::array<int, kBins>;

/// The ground's shade, tile by tile, and which way ink differs from it.
class Ground {
public:
    Ground(const std::vector<uint8_t>& light, int w, int h) : side_(std::clamp(std::min(w, h) / 60, 12, 48)), across_((w + side_ - 1) / side_), down_((h + side_ - 1) / side_) {
        const size_t n = static_cast<size_t>(across_) * static_cast<size_t>(down_);
        std::vector<Bins> tiles(n);
        each(light, w, h, [&](size_t t, int v, int, int) { ++tiles[t][static_cast<size_t>(v / 4)]; });
        shade_.resize(n);
        for (int y = 0; y < down_; ++y)
            for (int x = 0; x < across_; ++x) {
                int all = 0, here = 0;
                const float wide = commonest(around(tiles, x, y, 2), all), close = commonest(around(tiles, x, y, 1), here);
                // At the edge of a panel the nearer tiles say which side this is on.
                shade_[at(x, y)] = std::fabs(close - wide) > 24 && here > 60 ? close : wide;
            }
        // How far ink is from it, to either side.
        std::vector<Bins> above(n), below(n);
        each(light, w, h, [&](size_t t, int v, int x, int y) {
            const int d = v - static_cast<int>(shade(x, y));
            ++(d > 0 ? above : below)[t][static_cast<size_t>(std::abs(d) / 4)];
        });
        reach_.resize(n);
        for (int y = 0; y < down_; ++y)
            for (int x = 0; x < across_; ++x) {
                const Bins up = around(above, x, y, 2), dn = around(below, x, y, 2);
                double lighter = 0, darker = 0;
                for (int b = 5; b < kBins; ++b) lighter += static_cast<double>(up[static_cast<size_t>(b)]) * b, darker += static_cast<double>(dn[static_cast<size_t>(b)]) * b;
                const bool light1 = lighter > darker;
                const Bins& mine = light1 ? up : dn;
                int all = 0, seen = 0, far1 = kBins - 1;
                for (int b = 5; b < kBins; ++b) all += mine[static_cast<size_t>(b)];
                for (; far1 > 5; --far1) if ((seen += mine[static_cast<size_t>(far1)]) * 20 > all) break;
                const float full = std::max(40.0f, static_cast<float>(far1 * 4 + 2));
                reach_[at(x, y)] = light1 ? full : -full;
            }
    }
    float ink(int v, int x, int y) const {
        const float r = reach_[at(x / side_, y / side_)];
        return std::clamp((static_cast<float>(v) - shade(x, y)) / r, 0.0f, 1.0f);
    }
    int side() const { return side_; }

private:
    size_t at(int x, int y) const { return static_cast<size_t>(y) * static_cast<size_t>(across_) + static_cast<size_t>(x); }
    template <class F> void each(const std::vector<uint8_t>& light, int w, int h, F&& f) const {
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) f(at(x / side_, y / side_), light[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)], x, y);
    }
    Bins around(const std::vector<Bins>& tiles, int x, int y, int reach) const {
        Bins sum{};
        for (int j = std::max(0, y - reach); j <= std::min(down_ - 1, y + reach); ++j)
            for (int i = std::max(0, x - reach); i <= std::min(across_ - 1, x + reach); ++i)
                for (size_t b = 0; b < kBins; ++b) sum[b] += tiles[at(i, j)][b];
        return sum;
    }
    /// `share`: percent of the pixels that are about of that shade.
    static float commonest(const Bins& bins, int& share) {
        int best = 0, all = 0;
        size_t where = 0;
        for (size_t b = 0; b < kBins; ++b) {
            all += bins[b];
            const int here = bins[b] * 2 + (b ? bins[b - 1] : 0) + (b + 1 < kBins ? bins[b + 1] : 0);
            if (here > best) best = here, where = b;
        }
        double n = 0, sum = 0;
        for (size_t b = where ? where - 1 : 0; b <= std::min<size_t>(where + 1, kBins - 1); ++b) n += bins[b], sum += static_cast<double>(bins[b]) * (static_cast<double>(b) * 4 + 1.5);
        share = all ? static_cast<int>(n * 100 / all) : 0;
        return n > 0 ? static_cast<float>(sum / n) : 255;
    }
    /// Runs evenly from tile to tile, but for where panels meet.
    float shade(int x, int y) const {
        const int tx = x / side_, ty = y / side_;
        const float own = shade_[at(tx, ty)];
        const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(side_) - 0.5f, v = (static_cast<float>(y) + 0.5f) / static_cast<float>(side_) - 0.5f;
        const int x0 = std::clamp(static_cast<int>(std::floor(u)), 0, across_ - 1), y0 = std::clamp(static_cast<int>(std::floor(v)), 0, down_ - 1);
        const int x1 = std::min(x0 + 1, across_ - 1), y1 = std::min(y0 + 1, down_ - 1);
        const float a = shade_[at(x0, y0)], b = shade_[at(x1, y0)], c = shade_[at(x0, y1)], d = shade_[at(x1, y1)];
        if (std::max({a, b, c, d}) - std::min({a, b, c, d}) > 24) return own;
        const float fx = std::clamp(u - static_cast<float>(x0), 0.0f, 1.0f), fy = std::clamp(v - static_cast<float>(y0), 0.0f, 1.0f);
        return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy;
    }

    int side_, across_, down_;
    std::vector<float> shade_, reach_;   // the latter below 0 where ink is darker
};

/// Sauvola's threshold: less is asked of ink where all is much alike.
void darken(Ink& ink, int reach) {
    const size_t w = static_cast<size_t>(ink.w), h = static_cast<size_t>(ink.h);
    std::vector<double> sum((w + 1) * (h + 1)), square(sum.size());
    for (size_t y = 0; y < h; ++y) {
        double s = 0, q = 0;
        for (size_t x = 0; x < w; ++x) {
            const double v = 1 - static_cast<double>(ink.ink[y * w + x]);
            s += v;
            q += v * v;
            sum[(y + 1) * (w + 1) + x + 1] = sum[y * (w + 1) + x + 1] + s;
            square[(y + 1) * (w + 1) + x + 1] = square[y * (w + 1) + x + 1] + q;
        }
    }
    ink.dark.assign(w * h, 0);
    for (int y = 0; y < ink.h; ++y) {
        const size_t y0 = static_cast<size_t>(std::max(0, y - reach)), y1 = static_cast<size_t>(std::min(ink.h, y + reach + 1));
        for (int x = 0; x < ink.w; ++x) {
            const float v = ink.at(x, y);
            if (v < 0.25f) continue;
            const size_t x0 = static_cast<size_t>(std::max(0, x - reach)), x1 = static_cast<size_t>(std::min(ink.w, x + reach + 1));
            const auto box = [&](const std::vector<double>& t) { return t[y1 * (w + 1) + x1] - t[y0 * (w + 1) + x1] - t[y1 * (w + 1) + x0] + t[y0 * (w + 1) + x0]; };
            const double n = static_cast<double>((x1 - x0) * (y1 - y0)), m = box(sum) / n, dev = std::sqrt(std::max(0.0, box(square) / n - m * m));
            if (1 - static_cast<double>(v) < m * (1 + 0.2 * (dev / 0.5 - 1))) ink.dark[static_cast<size_t>(y) * w + static_cast<size_t>(x)] = 1;
        }
    }
}

} // namespace

gfx::Point Ink::before(gfx::Point p) const {
    if (skew == 0) return p;
    const float a = skew * 0.017453293f, s = std::sin(a), c = std::cos(a), cx = static_cast<float>(w - 1) / 2, cy = static_cast<float>(h - 1) / 2;
    const float dx = p.x - cx, dy = p.y - cy;
    return {cx + dx * c - dy * s, cy + dx * s + dy * c};
}

Ink inkOf(const uint8_t* rgba, int w, int h) {
    Ink out;
    out.w = w;
    out.h = h;
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h);
    std::vector<uint8_t> light(n);
    for (size_t i = 0; i < n; ++i) {   // on white paper where it is clear
        const uint8_t* p = rgba + 4 * i;
        const int v = (p[0] * 77 + p[1] * 151 + p[2] * 28) >> 8;
        light[i] = static_cast<uint8_t>((v * p[3] + 255 * (255 - p[3])) / 255);
    }
    const Ground ground(light, w, h);
    out.ink.resize(n);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x);
            out.ink[i] = ground.ink(light[i], x, y);
        }
    std::vector<uint8_t> flat(n * 4, uint8_t{255});
    for (size_t i = 0; i < n; ++i) std::fill_n(flat.begin() + static_cast<std::ptrdiff_t>(4 * i), 3, static_cast<uint8_t>(255 - out.ink[i] * 255 + 0.5f));
    if (const float skew = pdf::read::skewOf(flat, w, h); std::fabs(skew) > 0.12f) {
        pdf::read::turn(flat, w, h, -skew);
        out.skew = skew;
        for (size_t i = 0; i < n; ++i) out.ink[i] = 1 - static_cast<float>(flat[4 * i]) / 255;
    }
    darken(out, ground.side());
    return out;
}

} // namespace bro::ocr
