#pragma once

#include "gfx/paint.h"

#include <cstdint>
#include <vector>

namespace bro::canvas {

/// The state behind a CanvasGradient. Shared, as a CanvasPattern's is, between
/// the JS object and every canvas state whose fill or stroke style names it: a
/// stop added after it was assigned is in the next draw. JS thread only.
class CanvasGradientData {
public:
    enum Kind : uint8_t { kLinear = 0, kRadial = 1, kConic = 2 };
    Kind kind = kLinear;
    float p[6] = {};   // the arguments, in the order script gives them
    // Made by the context of a canvas that is not 8 bits of sRGB: its colours
    // are as they were written, also those outside of that.
    bool unclipped = false;

    void addStop(float at, const gfx::Color& color);
    /// `plain`: for a canvas that is 8 bits of sRGB. Null where it paints
    /// nothing: it has no stops, or no length.
    const gfx::ShaderRef& shader(bool plain) const;

private:
    gfx::ShaderRef build(bool plain) const;

    std::vector<gfx::GradientStop> stops_;   // in the order added
    struct Made { bool known = false; gfx::ShaderRef shader; };
    mutable Made made_[2];   // since the last stop, by `plain`
};

} // namespace bro::canvas
