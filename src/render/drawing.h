#pragma once

// Small pictures drawn in memory: a cursor, a drag's label, a contact sheet.

#include "gfx/canvas.h"
#include "gfx/font.h"
#include "render/font_fallback.h"
#include "render/shaped_run.h"
#include "render/surface.h"

#include <string_view>
#include <vector>

namespace bro::render {

/// Draw on canvas(), then finish() for the pixels. Transparent to begin with.
class Drawing {
public:
    Drawing(int width, int height) : bitmap_(std::make_shared<Bitmap>(width, height)), canvas_(list_, width, height) {}
    Drawing(const Drawing&) = delete;
    Drawing& operator=(const Drawing&) = delete;

    gfx::Canvas& canvas() { return canvas_; }
    const BitmapRef& finish();

private:
    BitmapRef bitmap_;
    gfx::DisplayList list_;
    gfx::Canvas canvas_;
};

/// A copy of rows of BGRA whose colours are multiplied by alpha.
gfx::ImageRef pictureOfBgra(const uint8_t* bgra, int width, int height);
std::vector<uint8_t> bgraOf(const Bitmap& bitmap);

/// Lines of text in one installed font.
class Lettering {
public:
    Lettering(std::string_view family, float size, gfx::FontStyle style = {});
    gfx::FontMetrics metrics() const { return font_.metrics(); }
    float width(std::string_view text);
    void draw(gfx::Canvas& canvas, std::string_view text, float x, float baseline, gfx::Color color);

private:
    const ShapedRun* shape(std::string_view text);

    std::string family_;
    gfx::FontStyle style_;
    gfx::Font font_;
    TextShapingEngine shaper_;
    FontFallbackCache fallback_;
};

} // namespace bro::render
