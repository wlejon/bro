#pragma once

// A drawing with everything worked out but the colours of its pixels: shapes in
// the target's own pixels, cut to their clips. A Canvas writes one, on any
// thread and without a lock; the CPU (gfx/cpu.h) or the GPU (gfx/gpu.h) draws it.

#include "gfx/coverage.h"
#include "gfx/filter.h"
#include "gfx/paint.h"

#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace bro::gfx {

/// A glyph as a font draws it at one size: coverage, or colours already
/// multiplied by alpha (an emoji). Its bounds are about its origin.
struct GlyphMask {
    IRect bounds;
    bool color = false;
    std::vector<uint8_t> pixels;   // 1 or 4 bytes each, rows packed
};

struct Clip {
    IRect bounds;
    // Within `bounds`: inside this, or outside it.
    bool rounded = false, outside = false;
    RRect rrect;
    // Everything else, `rrect` not included.
    std::shared_ptr<const Coverage> coverage;
};

/// A solid colour, or a shader seen from the target's pixels.
struct Fill {
    Color color;   // not multiplied by alpha
    ShaderRef shader;
    Matrix toShader;   // from the target's pixels to the shader's own space
};

/// A path's coverage, worked out when the list is drawn: many at once are
/// spread over the cores.
struct PathShape {
    Path path;
    std::optional<Stroke> stroke;   // under `toPixels`, of a width above 0
    Matrix toPixels;
    float blur = 0;                 // pixels
    IRect within;
    std::shared_ptr<const Coverage> clip;

    const Coverage& coverage() const;

private:
    mutable std::once_flag once_;
    mutable Coverage done_;
};

struct Op {
    enum class Shape : uint8_t {
        Pixels,     // all of `bounds`
        RRect,      // outer
        Ring,       // outer without inner
        Mask,       // coverage
        Glyphs,     // [first, first + count) of glyphs
        Soft,       // `outer` blurred by `blur`, seen through `toShape`; `inverse`: all but that
        BeginLayer, // of `bounds`; with `filter`, started as what lies under it passed through that
        EndLayer,
    };
    Shape shape = Shape::Pixels;
    Blend blend = Blend::SrcOver;
    bool inverse = false;
    bool luminance = false;    // EndLayer: alpha is taken from how light it is
    IRect bounds;              // no pixel outside this is touched
    uint32_t clip = 0;
    uint32_t fill = 0;
    RRect outer, inner;
    float blur = 0;
    Matrix toShape;
    std::shared_ptr<const Coverage> coverage;   // Mask: this,
    std::shared_ptr<const PathShape> path;      // or this one's
    uint32_t first = 0, count = 0;

    // EndLayer: the layer's `alpha` times it, through `filter`, whose lengths
    // are of the space `space` maps to the layer's pixels; and `place` from the
    // layer's pixels to the target's.
    float alpha = 1;
    FilterRef filter;
    Matrix space, place;
};

struct DisplayList {
    struct Glyph {
        const GlyphMask* mask;
        int x, y;
    };
    int width = 0, height = 0;
    PixelFormat format;   // of what it is drawn on and of its layers; its colours are of this space
    std::vector<Op> ops;
    std::vector<Clip> clips;
    std::vector<Fill> fills;
    std::vector<Glyph> glyphs;
    std::vector<std::shared_ptr<const void>> keep;   // what owns the glyphs

    bool empty() const { return ops.empty(); }
    void clear() {
        ops.clear();
        clips.clear();
        fills.clear();
        glyphs.clear();
        keep.clear();
    }
};

/// Works out what paths are still to be, on all cores. Drawing does it first.
void settle(const DisplayList& list);

} // namespace bro::gfx
