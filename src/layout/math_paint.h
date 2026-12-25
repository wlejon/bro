#pragma once

// Painting the marks of a mathematical box that are not text: stretched and
// large glyphs by id, fraction bars, radicals, table lines, enclosures.

#include "layout/math/math_font.h"
#include "render/renderer.h"

namespace bro::layout {

// `paint` with its box's content origin at (x, y).
void paintMath(render::Renderer* renderer, const htmlayout::layout::math::MathPaint& paint, bromath::Color color,
               float x, float y);

} // namespace bro::layout
