#pragma once

#include "render/canvas_renderer.h"
#include "render/surface.h"

#include <string>
#include <vector>

namespace bro::render {

/// Draws with the CPU into one bitmap: SVG images and filters, a window's
/// title, and bro-server, which shows nothing.
class RasterRenderer final : public CanvasRenderer {
public:
    /// The bitmap keeps what it holds from frame to frame, unless the size changes.
    void beginFrame(int width, int height) override;
    void endFrame() override;

    /// It again, RGBA8, rows packed.
    std::vector<uint8_t> capturePixels() const;

    /// What endFrame() drew into; null before the first frame.
    const BitmapRef& bitmap() const { return bitmap_; }

private:
    BitmapRef bitmap_;
};

} // namespace bro::render
