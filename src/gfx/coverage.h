#pragma once

// Which part of each pixel a shape covers: what every fill, stroke and clip
// becomes. The area is exact, worked out between the edges rather than sampled,
// overlaps counted once (or by the even-odd rule).

#include "gfx/path.h"

#include <cstdint>
#include <span>
#include <vector>

namespace bro::gfx {

/// Rows of runs, left to right, none overlapping; what no run holds is empty.
class Coverage {
public:
    static constexpr uint32_t kSolid = ~0u;
    struct Run {
        int32_t x;
        uint32_t len;
        uint32_t at;   // of its `len` values in alpha(), or kSolid: all 255
    };

    /// The rows it has, and the columns its runs lie within.
    const IRect& bounds() const { return bounds_; }
    bool empty() const { return runs_.empty(); }
    std::span<const Run> row(int y) const {
        const size_t k = static_cast<size_t>(y - bounds_.top);
        return std::span<const Run>(runs_).subspan(rows_[k], rows_[k + 1] - rows_[k]);
    }
    std::span<const uint8_t> alpha() const { return alpha_; }
    std::span<const Run> runs() const { return runs_; }

    /// `p` mapped by `m`, in the pixels of `clip`.
    static Coverage fill(const Path& p, const Matrix& m, const IRect& clip);
    static Coverage rect(const Rect& r, const IRect& clip);
    /// A mask of whole pixels, `stride` bytes a row.
    static Coverage mask(const uint8_t* alpha, size_t stride, const IRect& at, const IRect& clip);

    /// The two multiplied.
    Coverage intersect(const Coverage& o) const;
    Coverage intersect(const IRect& r) const;
    /// What is left of `within` outside this.
    Coverage inverse(const IRect& within) const;

    /// Written over a mask of `stride` bytes a row whose first is (x, y).
    void writeTo(uint8_t* out, size_t stride, const IRect& at) const;

private:
    friend class CoverageBuilder;
    IRect bounds_;
    std::vector<uint32_t> rows_{0};
    std::vector<Run> runs_;
    std::vector<uint8_t> alpha_;
};

} // namespace bro::gfx
