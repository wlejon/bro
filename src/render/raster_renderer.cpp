#include "render/raster_renderer.h"
#include "render/pixel_convert.h"

#include "broimage/encode.h"

#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkPixmap.h>

namespace bro::render {

void RasterRenderer::beginFrame(int width, int height) {
    if (width <= 0 || height <= 0) {
        surface_.reset();
        canvas_ = nullptr;
        return;
    }
    if (!surface_ || surface_->width() != width || surface_->height() != height) {
        surface_ = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(width, height));
    }
    canvas_ = surface_ ? surface_->getCanvas() : nullptr;
    if (canvas_) canvas_->save();

    imageCache_.beginFrame();
}

void RasterRenderer::endFrame() {
    if (canvas_) canvas_->restore();
    canvas_ = nullptr;
}

bool RasterRenderer::saveScreenshot(const std::string& path) {
    if (!surface_) return false;
    sk_sp<SkImage> image = surface_->makeImageSnapshot();
    if (!image) return false;
    SkPixmap pixmap;
    if (!image->peekPixels(&pixmap)) return false;

    const int w = pixmap.width(), h = pixmap.height();
    std::vector<uint8_t> rgba = pixmapToRgba(pixmap);
    if (rgba.empty()) return false;

    return broimage::encode_png_file(path, rgba.data(), w, h, 4);
}

std::vector<uint8_t> RasterRenderer::capturePixels() {
    if (!surface_) return {};
    sk_sp<SkImage> image = surface_->makeImageSnapshot();
    if (!image) return {};
    SkPixmap pixmap;
    if (!image->peekPixels(&pixmap)) return {};

    return pixmapToRgba(pixmap);
}

} // namespace bro::render
