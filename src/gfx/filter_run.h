#pragma once

// A filter worked out on the CPU.

#include "gfx/shade.h"
#include "util/parallel.h"

namespace bro::gfx {

struct Picture {
    IRect at;
    std::vector<Px> px;   // nothing lies outside `at`

    Picture() = default;
    explicit Picture(const IRect& r) : at(r.empty() ? IRect{} : r), px(size_t(at.width()) * size_t(at.height())) {}
    Px* row(int y) { return px.data() + size_t(y - at.top) * size_t(at.width()); }
    const Px* row(int y) const { return px.data() + size_t(y - at.top) * size_t(at.width()); }
    Px get(int x, int y) const {
        return x >= at.left && x < at.right && y >= at.top && y < at.bottom ? row(y)[x - at.left] : Px{};
    }
};

/// fn(y) for every row of `r`, some at a time on each core. `work` is how many
/// pixels' worth of copying one pixel costs.
template <typename Fn> void eachRow(const IRect& r, int work, Fn&& fn) {
    if (r.empty()) return;
    const int rows = std::max(1, (1 << 15) / std::max(1, r.width() * work));
    if (r.height() < 2 * rows) {
        for (int y = r.top; y < r.bottom; ++y) fn(y);
        return;
    }
    util::parallelFor(size_t((r.height() + rows - 1) / rows), 1, [&](size_t k) {
        const int top = r.top + int(k) * rows;
        for (int y = top; y < std::min(r.bottom, top + rows); ++y) fn(y);
    });
}

/// `source` through `f`, whose lengths are of the space `space` maps to pixels.
/// What would draw everywhere draws in `all`.
Picture runFilter(const Filter& f, const Picture& source, const Matrix& space, const IRect& all);

/// Perlin's noise as SVG's feTurbulence has it.
class Noise {
public:
    explicit Noise(float seed);
    /// One channel at a point; `repeat` is the tile it repeats by, or empty.
    float at(int channel, Point p, Point frequency, int octaves, bool fractal, Point repeat) const;
    const int* lattice() const { return lattice_; }
    const float* gradients() const { return &gradient_[0][0][0]; }
    static constexpr int kSize = 256;
    static constexpr int kEntries = 2 * kSize + 2;

private:
    float noise2(int channel, Point v, bool stitch, int width, int height, int wrapX, int wrapY) const;
    int lattice_[kEntries];
    float gradient_[4][kEntries][2];
};

/// The frequency nearest `f` that fits a whole number of times into `size`.
float stitched(float f, float size);

} // namespace bro::gfx
