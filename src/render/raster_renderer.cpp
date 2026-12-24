#include "render/raster_renderer.h"

namespace bro::render {

void RasterRenderer::beginFrame(int width, int height) {
    finishCanvas();
    if (width <= 0 || height <= 0) {
        bitmap_.reset();
        return;
    }
    if (!bitmap_ || bitmap_->width() != width || bitmap_->height() != height)
        bitmap_ = std::make_shared<Bitmap>(width, height);
    startCanvas(std::make_unique<gfx::DisplayList>(), width, height);
    canvas_->save();
}

void RasterRenderer::endFrame() {
    if (const auto list = finishCanvas()) gfx::draw(*list, bitmap_->pixels());
}

std::vector<uint8_t> RasterRenderer::capturePixels() const {
    if (!bitmap_) return {};
    return {bitmap_->data(), bitmap_->data() + bitmap_->bytes()};
}

} // namespace bro::render
