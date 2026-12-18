#pragma once

#include "render/skia_canvas_renderer.h"

#include <string>
#include <vector>

namespace bro::render {

/// CPU-only Skia renderer for headless mode.
/// Renders to an in-memory raster surface with real font metrics.
class RasterRenderer final : public SkiaCanvasRenderer {
public:
    RasterRenderer() = default;
    ~RasterRenderer() override = default;

    void beginFrame(int width, int height) override;
    void endFrame() override;

    bool saveScreenshot(const std::string& path) override;
    std::vector<uint8_t> capturePixels() override;
};

} // namespace bro::render
