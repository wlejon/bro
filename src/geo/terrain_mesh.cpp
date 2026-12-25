// Terrain as triangles, large where the land is even: right triangles halved until
// none is further from the heights than asked (after Evans, Kirkpatrick and
// Townsend, and mapbox's martini).

#include "geo/raster.h"
#include "util/parallel.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace bro::geo {

namespace {

class Halving {
public:
    Halving(const std::vector<float>& z, uint32_t side) : z_(z), n_(side), miss_(z.size()) {
        // The error at each middle of a long edge, with the errors of what lies
        // beneath it: from the smallest triangles up.
        const uint32_t tile = n_ - 1;
        for (uint32_t step = 1; step <= tile / 2; step *= 2) {
            // Middles of edges along the axes, whose triangles are the smaller ones.
            for (uint32_t y = 0; y <= tile; y += step)
                for (uint32_t x = (y / step % 2) ? 0 : step; x <= tile; x += step * 2) {
                    // Along the row, or down the column, by which neighbours are corners.
                    const bool across = y / step % 2 == 0;
                    const float a = across ? at(x - step, y) : at(x, y - step), b = across ? at(x + step, y) : at(x, y + step);
                    float e = std::fabs((a + b) / 2 - at(x, y));
                    if (step > 1) {
                        const uint32_t h = step / 2;
                        for (const auto& [dx, dy] : kCorners)
                            if (inside(x, dx, h) && inside(y, dy, h)) e = std::max(e, miss(x + dx * static_cast<int>(h), y + dy * static_cast<int>(h)));
                    }
                    miss(x, y) = e;
                }
            // Middles of the squares, whose long edges are diagonals.
            for (uint32_t y = step; y < tile; y += step * 2)
                for (uint32_t x = step; x < tile; x += step * 2) {
                    const bool falls = ((x / (step * 2)) + (y / (step * 2))) % 2 == 0;
                    const float a = falls ? at(x - step, y - step) : at(x + step, y - step), b = falls ? at(x + step, y + step) : at(x - step, y + step);
                    float e = std::fabs((a + b) / 2 - at(x, y));
                    e = std::max({e, miss(x - step, y), miss(x + step, y), miss(x, y - step), miss(x, y + step)});
                    miss(x, y) = e;
                }
        }
    }

    template <class F>
    void triangles(float error, F&& take) const {
        const int32_t t = static_cast<int32_t>(n_) - 1;
        split(0, 0, t, t, t, 0, error, take);
        split(t, t, 0, 0, 0, t, error, take);
    }

private:
    static constexpr std::pair<int, int> kCorners[4] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    bool inside(uint32_t v, int d, uint32_t h) const { return d < 0 ? v >= h : v + h < n_; }
    float at(uint32_t x, uint32_t y) const { return z_[size_t{y} * n_ + x]; }
    float& miss(uint32_t x, uint32_t y) { return miss_[size_t{y} * n_ + x]; }

    /// `a` to `b` is the long edge and `c` the right angle.
    template <class F>
    void split(int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t cx, int32_t cy, float error, F& take) const {
        const int32_t mx = (ax + bx) / 2, my = (ay + by) / 2;
        if (std::abs(ax - cx) + std::abs(ay - cy) > 1 && miss_[static_cast<size_t>(my) * n_ + static_cast<size_t>(mx)] > error) {
            split(cx, cy, ax, ay, mx, my, error, take);
            split(bx, by, cx, cy, mx, my, error, take);
        } else take(ax, ay, bx, by, cx, cy);
    }

    const std::vector<float>& z_;
    uint32_t n_;
    std::vector<float> miss_;
};

}  // namespace

TerrainMesh terrainMesh(const Raster& r, const MeshOptions& o) {
    uint32_t n = 2;
    while (n + 1 < std::max(r.w, r.h) && n + 1 < o.most && n < 8192) n *= 2;
    ++n;
    std::vector<float> z(size_t{n} * n);
    float low = std::numeric_limits<float>::infinity(), high = -low;
    for (const float s : std::span<const float>(r.band(0), r.cells()))
        if (!std::isnan(s)) low = std::min(low, s), high = std::max(high, s);
    if (low > high) fail("the raster has no heights");
    util::parallelFor(n, 8, [&](size_t y) {
        for (uint32_t x = 0; x < n; ++x) {
            // Between the middles of the outermost pixels, where the heights are.
            const double col = 0.5 + (r.w - 1.0) * x / (n - 1), row = 0.5 + (r.h - 1.0) * static_cast<double>(y) / (n - 1);
            const float s = sample(r, 0, col, row, Pick::Bilinear);
            z[y * n + x] = std::isnan(s) ? low : s;
        }
    });
    TerrainMesh out;
    out.low = low, out.high = high;
    out.origin = r.place(r.w / 2.0, r.h / 2.0);
    const Pt cell = r.cell(r.h / 2.0);
    const double wide = cell.x * (r.w - 1), deep = cell.y * (r.h - 1);
    const auto height = [&](int64_t x, int64_t y) {
        x = std::clamp<int64_t>(x, 0, n - 1), y = std::clamp<int64_t>(y, 0, n - 1);
        return z[static_cast<size_t>(y) * n + static_cast<size_t>(x)] * o.steep;
    };
    std::vector<uint32_t> of(z.size(), ~0u);
    const auto vertex = [&](int32_t x, int32_t y) {
        uint32_t& i = of[static_cast<size_t>(y) * n + static_cast<size_t>(x)];
        if (i != ~0u) return i;
        i = static_cast<uint32_t>(out.positions.size() / 3);
        const double u = static_cast<double>(x) / (n - 1), v = static_cast<double>(y) / (n - 1);
        const double spanX = (x > 0) + (x + 1 < static_cast<int32_t>(n)), spanY = (y > 0) + (y + 1 < static_cast<int32_t>(n));
        const double sx = (height(x + 1, y) - height(x - 1, y)) / (spanX * wide / (n - 1)), sz = (height(x, y + 1) - height(x, y - 1)) / (spanY * deep / (n - 1));
        const double k = 1 / std::sqrt(sx * sx + sz * sz + 1);
        for (const double p : {(u - 0.5) * wide, static_cast<double>(height(x, y)), (v - 0.5) * deep}) out.positions.push_back(static_cast<float>(p));
        for (const double p : {-sx * k, k, -sz * k}) out.normals.push_back(static_cast<float>(p));
        out.uvs.push_back(static_cast<float>((0.5 + u * (r.w - 1)) / r.w));
        out.uvs.push_back(static_cast<float>((0.5 + v * (r.h - 1)) / r.h));
        return i;
    };
    const auto triangle = [&](uint32_t a, uint32_t b, uint32_t c) {
        // Counterclockwise from above.
        const auto p = [&](uint32_t i, int k) { return out.positions[size_t{i} * 3 + static_cast<size_t>(k)]; };
        const double up = (p(b, 2) - p(a, 2)) * (p(c, 0) - p(a, 0)) - (p(b, 0) - p(a, 0)) * (p(c, 2) - p(a, 2));
        if (up < 0) std::swap(b, c);
        for (const uint32_t i : {a, b, c}) out.indices.push_back(i);
    };
    Halving(z, n).triangles(static_cast<float>(std::max(0.0, o.error)), [&](int32_t ax, int32_t ay, int32_t bx, int32_t by, int32_t cx, int32_t cy) {
        const uint32_t a = vertex(ax, ay), b = vertex(bx, by), c = vertex(cx, cy);
        triangle(a, b, c);
    });
    if (o.skirt > 0) {
        const float foot = static_cast<float>(low * o.steep - o.skirt);
        // Each side in the order that has the land on its left, seen from above.
        const auto wall = [&](auto&& place, float nx, float nz) {
            uint32_t was = ~0u, wasLow = ~0u;
            for (int32_t k = 0; k < static_cast<int32_t>(n); ++k) {
                const auto [x, y] = place(k);
                const uint32_t top = of[static_cast<size_t>(y) * n + static_cast<size_t>(x)];
                if (top == ~0u) continue;
                const auto at = static_cast<uint32_t>(out.positions.size() / 3);
                for (int twice = 0; twice < 2; ++twice) {
                    for (size_t c = 0; c < 3; ++c) out.positions.push_back(c == 1 && twice ? foot : out.positions[size_t{top} * 3 + c]);
                    for (const float c : {nx, 0.0f, nz}) out.normals.push_back(c);
                    for (size_t c = 0; c < 2; ++c) out.uvs.push_back(out.uvs[size_t{top} * 2 + c]);
                }
                if (was != ~0u)
                    for (const uint32_t i : {was, wasLow, at, at, wasLow, at + 1}) out.indices.push_back(i);
                was = at, wasLow = at + 1;
            }
        };
        const auto e = static_cast<int32_t>(n) - 1;
        wall([&](int32_t k) { return std::pair{k, e}; }, 0, 1);
        wall([&](int32_t k) { return std::pair{e, e - k}; }, 1, 0);
        wall([&](int32_t k) { return std::pair{e - k, 0}; }, 0, -1);
        wall([&](int32_t k) { return std::pair{0, k}; }, -1, 0);
    }
    return out;
}

}  // namespace bro::geo
