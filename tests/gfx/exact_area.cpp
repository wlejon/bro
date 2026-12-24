// bro_coverage_test: what gfx::Coverage says of random polygons, crossing
// themselves and running out of the clip, beside each pixel's area measured
// from their edges on 256 lines a row.

#include "gfx/coverage.h"

#include <algorithm>
#include <cstdio>
#include <random>
#include <vector>

using namespace bro::gfx;

namespace {

constexpr int kSide = 24;

Path polygon(unsigned seed, int points) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> place(-0.2f * kSide, 1.2f * kSide);
    Path p;
    for (int k = 0; k < points; ++k) {
        Point q{place(random), place(random)};
        if (seed % 3 == 0) q = {std::round(q.x), std::round(q.y)};
        k ? p.lineTo(q) : p.moveTo(q);
    }
    p.close();
    if (seed & 1) p.rule = FillRule::EvenOdd;
    return p;
}

// The area each pixel of row `y` has inside, 0 to 1.
std::vector<double> measured(const Path& p, int y) {
    constexpr int kLines = 256;
    std::vector<double> area(kSide, 0.0);
    std::vector<std::pair<double, int>> at;
    const std::span<const Point> q = p.points();
    for (int s = 0; s < kLines; ++s) {
        const double line = y + (s + 0.5) / kLines;
        at.clear();
        for (size_t k = 0; k < q.size(); ++k) {
            const Point a = q[k], b = q[(k + 1) % q.size()];
            if ((a.y <= line) == (b.y <= line)) continue;
            at.push_back({a.x + (line - a.y) / (double(b.y) - a.y) * (double(b.x) - a.x), b.y > a.y ? 1 : -1});
        }
        std::sort(at.begin(), at.end());
        int winding = 0;
        for (size_t k = 0; k + 1 < at.size(); ++k) {
            winding += at[k].second;
            if (p.rule == FillRule::EvenOdd ? !(winding & 1) : !winding) continue;
            const double left = std::clamp(at[k].first, 0.0, double(kSide));
            const double right = std::clamp(at[k + 1].first, 0.0, double(kSide));
            for (int x = int(left); x < right; ++x) area[size_t(x)] += (std::min(right, x + 1.0) - std::max(left, double(x))) / kLines;
        }
    }
    return area;
}

} // namespace

int main() {
    // Points, and the most a pixel may be off: exact, until crossings come too
    // thick to cut at each.
    constexpr int kKinds[][2] = {{3, 2}, {5, 2}, {9, 2}, {40, 48}, {200, 32}};
    int wrong = 0;
    for (const auto& [points, allowed] : kKinds) {
        int most = 0;
        unsigned worst = 0;
        for (unsigned seed = 0; seed < 400; ++seed) {
            const Path p = polygon(seed, points);
            std::vector<uint8_t> drawn(size_t(kSide) * kSide, 0);
            const IRect all{0, 0, kSide, kSide};
            Coverage::fill(p, {}, all).writeTo(drawn.data(), kSide, all);
            for (int y = 0; y < kSide; ++y) {
                const std::vector<double> area = measured(p, y);
                for (int x = 0; x < kSide; ++x) {
                    const int off = std::abs(int(drawn[size_t(y * kSide + x)]) - int(area[size_t(x)] * 255 + 0.5));
                    if (off > most) most = off, worst = seed;
                }
            }
        }
        std::printf("%3d points: most %d of 255 (polygon %u)\n", points, most, worst);
        wrong += most > allowed;
    }
    return wrong ? 1 : 0;
}
