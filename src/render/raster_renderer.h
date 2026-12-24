#pragma once

#include "render/canvas_renderer.h"
#include "render/surface.h"

#include <string>
#include <vector>

namespace bro::render {

/// Draws with the CPU into one bitmap: headless runs without a GPU, and SVG
/// images.
class RasterRenderer final : public CanvasRenderer {
public:
    /// The bitmap keeps what it holds from frame to frame, unless the size changes.
    void beginFrame(int width, int height) override;
    void endFrame() override;

    bool saveScreenshot(const std::string& path) override;
    std::vector<uint8_t> capturePixels() override;

    /// What endFrame() drew into; null before the first frame.
    const BitmapRef& bitmap() const { return bitmap_; }

private:
    BitmapRef bitmap_;
};

} // namespace bro::render
