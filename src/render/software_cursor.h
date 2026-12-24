#pragma once

#include <string>

namespace bro::gfx { class Canvas; }

namespace bro::render {

/// Draw a vector software cursor at (x, y) with the specified CSS shape name
/// ("default", "pointer", "text", "crosshair", "move", "ew-resize", "ns-resize", etc.).
/// If shape is "none" or empty, nothing is drawn.
void drawSoftwareCursor(gfx::Canvas& canvas, float x, float y, const std::string& shape, float scale = 1.0f);

} // namespace bro::render
