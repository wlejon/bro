#include "ocr/image.h"

#include "pdf/read/scan.h"
#include "util/parallel.h"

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
    /// `grain`: of the paper, in shades, which is not to be taken for ink.
    Ground(const std::vector<uint8_t>& light, int w, int h, float grain) : side_(std::clamp(std::min(w, h) / 60, 12, 48)), across_((w + side_ - 1) / side_), down_((h + side_ - 1) / side_) {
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
        const int from = std::clamp(static_cast<int>(std::ceil(3.2f * grain / 4)), 5, 24);
        const float least = std::clamp(5 * grain, 40.0f, 160.0f);
        for (int y = 0; y < down_; ++y)
            for (int x = 0; x < across_; ++x) {
                const Bins up = around(above, x, y, 2), dn = around(below, x, y, 2);
                double lighter = 0, darker = 0;
                for (int b = from; b < kBins; ++b) lighter += static_cast<double>(up[static_cast<size_t>(b)]) * b, darker += static_cast<double>(dn[static_cast<size_t>(b)]) * b;
                const bool light1 = lighter > darker;
                const Bins& mine = light1 ? up : dn;
                int all = 0, seen = 0, far1 = kBins - 1;
                for (int b = from; b < kBins; ++b) all += mine[static_cast<size_t>(b)];
                for (; far1 > from; --far1) if ((seen += mine[static_cast<size_t>(far1)]) * 20 > all) break;
                const float full = std::max(least, static_cast<float>(far1 * 4 + 2));
                reach_[at(x, y)] = light1 ? full : -full;
            }
    }
    float ink(int v, int x, int y) const {
        const float r = reach_[at(x / side_, y / side_)];
        return std::clamp((static_cast<float>(v) - shade(x, y)) / r, 0.0f, 1.0f);
    }
    int side() const { return side_; }
    /// How many shades there are between paper and ink, on most of it.
    float depth() const {
        std::vector<float> all;
        for (const float r : reach_) all.push_back(std::fabs(r));
        const size_t at = all.size() * 9 / 10;   // most tiles of a page may be bare
        std::nth_element(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(at), all.end());
        return std::max(all[at], 1.0f);
    }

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

/// Rows of `n`, some at a time on each core.
template <class F> void eachRow(int n, F&& f) {
    constexpr int kAtOnce = 32;
    util::parallelFor(static_cast<size_t>((n + kAtOnce - 1) / kAtOnce), 1, [&](size_t k) {
        for (int y = static_cast<int>(k) * kAtOnce; y < std::min(n, (static_cast<int>(k) + 1) * kAtOnce); ++y) f(y);
    });
}

std::vector<float> softened(const std::vector<float>& from, int w, int h, float sigma) {
    const int reach = std::max(1, static_cast<int>(std::ceil(sigma * 2.5f)));
    std::vector<float> kernel;
    float all = 0;
    for (int i = -reach; i <= reach; ++i) all += kernel.emplace_back(std::exp(-static_cast<float>(i * i) / (2 * sigma * sigma)));
    for (float& k : kernel) k /= all;
    std::vector<float> level(from.size()), out(from.size());
    const size_t wide = static_cast<size_t>(w);
    eachRow(h, [&](int y) {
        const float* row = from.data() + static_cast<size_t>(y) * wide;
        float* to = level.data() + static_cast<size_t>(y) * wide;
        for (int x = 0; x < w; ++x) {
            float v = 0;
            for (int i = -reach; i <= reach; ++i) v += row[std::clamp(x + i, 0, w - 1)] * kernel[static_cast<size_t>(i + reach)];
            to[x] = v;
        }
    });
    eachRow(h, [&](int y) {
        float* to = out.data() + static_cast<size_t>(y) * wide;
        for (int i = -reach; i <= reach; ++i) {
            const float* row = level.data() + static_cast<size_t>(std::clamp(y + i, 0, h - 1)) * wide;
            const float k = kernel[static_cast<size_t>(i + reach)];
            for (int x = 0; x < w; ++x) to[x] += row[x] * k;
        }
    });
    return out;
}

/// `times` larger each way, by Catmull and Rom's cubics.
std::vector<float> enlarged(const std::vector<float>& from, int w, int h, int times) {
    std::vector<std::array<float, 4>> kernel;
    std::vector<int> first;   // of the four pixels, from the one it lies in
    for (int i = 0; i < times; ++i) {
        const float at = (static_cast<float>(i) + 0.5f) / static_cast<float>(times) - 0.5f, down = std::floor(at), t = at - down;
        first.push_back(static_cast<int>(down) - 1);
        kernel.push_back({((-0.5f * t + 1) * t - 0.5f) * t, (1.5f * t - 2.5f) * t * t + 1, ((-1.5f * t + 2) * t + 0.5f) * t, (0.5f * t - 0.5f) * t * t});
    }
    const size_t wide = static_cast<size_t>(w), larger = wide * static_cast<size_t>(times);
    std::vector<float> out(larger * static_cast<size_t>(h) * static_cast<size_t>(times));
    eachRow(h * times, [&](int y) {
        std::vector<float> row(wide);
        const size_t part = static_cast<size_t>(y % times);
        for (int k = 0; k < 4; ++k) {
            const float* source = from.data() + static_cast<size_t>(std::clamp(y / times + first[part] + k, 0, h - 1)) * wide;
            for (size_t x = 0; x < wide; ++x) row[x] += source[x] * kernel[part][static_cast<size_t>(k)];
        }
        float* to = out.data() + static_cast<size_t>(y) * larger;
        for (int x = 0; x < w * times; ++x) {
            const size_t p = static_cast<size_t>(x % times);
            float v = 0;
            for (int k = 0; k < 4; ++k) v += row[static_cast<size_t>(std::clamp(x / times + first[p] + k, 0, w - 1))] * kernel[p][static_cast<size_t>(k)];
            to[x] = std::clamp(v, 0.0f, 1.0f);
        }
    });
    return out;
}

/// Sauvola's threshold: less is asked of ink where all is much alike, so that
/// thin strokes stay. It goes by the ink with its grain smoothed and its edges
/// drawn together again; the ink itself is left as it is.
void darken(Ink& ink, int reach) {
    const int w = ink.w, h = ink.h;
    const size_t wide = static_cast<size_t>(w);
    const float times = static_cast<float>(ink.enlarged), grain = ink.judged.noise, blur = ink.judged.blur * times;
    std::vector<float> own;
    if (grain > 0.03f) own = softened(ink.ink, w, h, 0.8f * times);
    if (blur > 0.8f) {
        if (own.empty()) own = ink.ink;
        const std::vector<float> soft = softened(own, w, h, 1.6f * blur);
        for (size_t i = 0; i < own.size(); ++i) own[i] = std::clamp(own[i] + 1.2f * (own[i] - soft[i]), 0.0f, 1.0f);
    }
    const std::vector<float>& from = own.empty() ? ink.ink : own;
    const float least = std::clamp(0.2f + grain, 0.2f, 0.4f);
    ink.dark.assign(wide * static_cast<size_t>(h), 0);
    std::vector<double> sum(wide), square(wide);   // of each column, in the rows about
    const auto take = [&](int y, double sign) {
        if (y < 0 || y >= h) return;
        const float* row = from.data() + static_cast<size_t>(y) * wide;
        for (size_t x = 0; x < wide; ++x) {
            const double v = 1 - static_cast<double>(row[x]);
            sum[x] += sign * v;
            square[x] += sign * v * v;
        }
    };
    for (int y = 0; y < reach; ++y) take(y, 1);
    for (int y = 0; y < h; ++y) {
        take(y + reach, 1);
        take(y - reach - 1, -1);
        const int down = std::min(h, y + reach + 1) - std::max(0, y - reach);
        const float* row = from.data() + static_cast<size_t>(y) * wide;
        uint8_t* to = ink.dark.data() + static_cast<size_t>(y) * wide;
        double s = 0, q = 0;
        for (int x = 0; x < std::min(reach, w); ++x) s += sum[static_cast<size_t>(x)], q += square[static_cast<size_t>(x)];
        for (int x = 0; x < w; ++x) {
            if (x + reach < w) s += sum[static_cast<size_t>(x + reach)], q += square[static_cast<size_t>(x + reach)];
            if (x - reach - 1 >= 0) s -= sum[static_cast<size_t>(x - reach - 1)], q -= square[static_cast<size_t>(x - reach - 1)];
            const float v = row[x];
            if (v < least) continue;
            const double n = static_cast<double>(down) * (std::min(w, x + reach + 1) - std::max(0, x - reach)), m = s / n, dev = std::sqrt(std::max(0.0, q / n - m * m));
            // Within a broad stroke there is nothing lighter about to tell it by.
            if (v > 0.8f || 1 - static_cast<double>(v) < m * (1 + 0.2 * (dev / 0.5 - 1))) to[x] = 1;
        }
    }
}

/// The value that `part` of them, in percent, do not reach.
float among(std::vector<float>& all, size_t part) {
    if (all.empty()) return 0;
    const auto at = all.begin() + static_cast<std::ptrdiff_t>(std::min(all.size() - 1, all.size() * part / 100));
    std::nth_element(all.begin(), at, all.end());
    return *at;
}

/// The paper's grain in shades: how far pixels are from the mean of their neighbours.
float grainOf(const std::vector<uint8_t>& light, int w) {
    std::vector<float> off;
    const size_t wide = static_cast<size_t>(w), step = std::max<size_t>(1, light.size() / 400'000);
    for (size_t i = wide + 1; i + wide < light.size(); i += step) {
        const int around = light[i - 1] + light[i + 1] + light[i - wide] + light[i + wide];
        off.push_back(std::fabs(static_cast<float>(light[i]) - static_cast<float>(around) / 4));
    }
    return among(off, 50) * 1.4826f / 1.118f;
}

/// Strokes and edges, by the ink that is dark already.
void judge(Ink& ink, int letter) {
    Judged& j = ink.judged;
    std::vector<float> depth, steep;
    size_t area = 0, edges = 0;
    const auto dark = [&](int x, int y) { return x >= 0 && y >= 0 && x < ink.w && y < ink.h && ink.dark[static_cast<size_t>(y) * static_cast<size_t>(ink.w) + static_cast<size_t>(x)]; };
    for (int y = 0; y < ink.h; ++y)
        for (int x = 0; x < ink.w; ++x) {
            if (!dark(x, y)) continue;
            const int out = (dark(x - 1, y) ? 0 : 1) + (dark(x + 1, y) ? 0 : 1) + (dark(x, y - 1) ? 0 : 1) + (dark(x, y + 1) ? 0 : 1);
            ++area;
            edges += static_cast<size_t>(out);
            depth.push_back(ink.at(x, y));
            if (out) steep.push_back(std::hypot(ink.at(x + 1, y) - ink.at(x - 1, y), ink.at(x, y + 1) - ink.at(x, y - 1)) / 2);
        }
    if (!area || !edges) return;
    const float g = std::max(among(steep, 75), 0.01f), spread = 0.42f * among(depth, 95) / g;
    j.blur = std::sqrt(std::max(0.0f, spread * spread - 0.75f));
    j.stroke = 2.4f * static_cast<float>(area) / static_cast<float>(edges);
    j.high = 0.72f * static_cast<float>(letter);
    j.dpi = j.high / (10.5f * 0.48f) * 72;
}

} // namespace

gfx::Point Ink::before(gfx::Point p) const {
    const float times = static_cast<float>(enlarged);
    p = {p.x / times, p.y / times};
    if (skew == 0) return p;
    const float a = skew * 0.017453293f, s = std::sin(a), c = std::cos(a), cx = (static_cast<float>(w) / times - 1) / 2, cy = (static_cast<float>(h) / times - 1) / 2;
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
    const float grain = grainOf(light, w);
    const Ground ground(light, w, h, grain);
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
    out.judged.noise = grain / ground.depth();
    darken(out, ground.side());
    const int letter = letterHeight(out);
    if (!letter) return out;
    judge(out, letter);
    // Small text is made larger before it is parted from the paper, and what is
    // blurred or grainy is looked at again now that this is known.
    int times = letter >= 24 ? 1 : letter >= 14 ? 2 : letter >= 9 ? 3 : 4;
    while (times > 1 && static_cast<double>(n) * times * times > 40e6) --times;
    if (times > 1) {
        out.ink = enlarged(out.ink, w, h, times);
        out.w = w * times;
        out.h = h * times;
        out.enlarged = times;
    }
    if (times > 1 || out.judged.blur > 0.8f) darken(out, std::clamp(letter * times, 12, 96));
    return out;
}

} // namespace bro::ocr
