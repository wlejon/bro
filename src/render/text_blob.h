#pragma once

// Glyphs in place: what a line of text comes to once it is shaped, for drawing
// as often as wanted and on any thread. Never changed once shared.

#include "gfx/font.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace bro::render {

struct TextBlob {
    struct Run {
        gfx::Font font;
        std::vector<uint16_t> glyphs;
        std::vector<gfx::Point> at;   // each glyph's origin, from the text's
    };
    std::vector<Run> runs;
    gfx::Rect bounds;                 // no glyph leaves a mark outside this
};
using TextBlobRef = std::shared_ptr<const TextBlob>;

/// The text with its origin at (x, y). A gradient lies where the canvas has it,
/// wherever the text is.
void drawTextBlob(gfx::Canvas& canvas, const TextBlob& blob, float x, float y, const gfx::Paint& paint);

} // namespace bro::render
