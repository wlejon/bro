#pragma once

// Shadings: axial and radial ones as gradients, the rest worked out pixel by
// pixel into a picture that covers the clip.

#include "gfx/paint.h"
#include "pdf/read/color.h"

#include <optional>

namespace bro::pdf::read {

struct Shading {
    gfx::ShaderRef shader;                  // null when the shading cannot be read
    std::optional<gfx::Color> background;
    std::optional<gfx::Rect> box;           // in the shading's own space
};

/// `toPixels` leads from the shading's space to the target's pixels, and
/// `fromPixels` from there to the space of what will be filled. Only pixels
/// within `clip` count.
Shading makeShading(Document& doc, const Object& shading, const Object& resources, const gfx::Matrix& toPixels, const gfx::Matrix& fromPixels,
                    const gfx::IRect& clip, const Rendering& how = {});

} // namespace bro::pdf::read
