// CanvasScene's bitmap in another format than 8 bits of sRGB: a context asked
// for with a colorSpace or a colorType of its own. Its pixels go in and out as
// floats, in whatever space they are asked for, and what the compositor samples
// is a copy in sRGB.

#include "canvas/canvas_scene.h"
#include "gfx/canvas.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace bro::canvas {

namespace {

// A script's rectangle, its sides perhaps negative, within w x h.
gfx::IRect dirtyPart(int64_t x, int64_t y, int64_t width, int64_t height, int w, int h) {
    auto cut = [](int64_t v, int most) { return static_cast<int>(std::clamp<int64_t>(v, 0, most)); };
    return {cut(std::min(x, x + width), w), cut(std::min(y, y + height), h), cut(std::max(x, x + width), w),
            cut(std::max(y, y + height), h)};
}

}  // namespace

void CanvasScene::setFormat(gfx::PixelFormat format, bool extended) {
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    extended_ = extended;
    if (std::exchange(format_, format) == format) return;
    dropSurface();
    changed();
}

bool CanvasScene::readFloats(const gfx::IRect& r, gfx::Space to, float* rgba) const {
    if (!adopted_ && !surface_) return false;
    const int w = adopted_ ? adopted_->width() : surface_.width(), h = adopted_ ? adopted_->height() : surface_.height();
    const gfx::IRect in = r.intersect({0, 0, w, h});
    if (in.empty()) return true;
    const gfx::PixelFormat format = adopted_ ? adopted_->format() : format_;
    const size_t columns = static_cast<size_t>(in.width());

    const uint8_t* from = nullptr;   // the first pixel of `in`
    size_t stride = static_cast<size_t>(w) * format.bytes();
    std::vector<uint16_t> own;       // or, of a texture, a copy of it (aligned for halves)
    if (adopted_) from = format.wide ? reinterpret_cast<const uint8_t*>(adopted_->halves()) : adopted_->pixels();
    else if (surface_.bitmap) from = surface_.bitmap->data();
    if (from) {
        from += static_cast<size_t>(in.top) * stride + static_cast<size_t>(in.left) * format.bytes();
    } else {
        const gfx::TextureRef& texture = adopted_ ? adopted_->texture() : surface_.texture;
        stride = columns * format.bytes();
        own.resize(stride * static_cast<size_t>(in.height()) / 2);
        const bool read = texture && gpu() &&
                          (format.wide ? gpu()->readHalves(*texture, in, own.data(), stride)
                                       : gpu()->read(*texture, in, reinterpret_cast<uint8_t*>(own.data()), stride));
        if (!read) return false;
        from = reinterpret_cast<const uint8_t*>(own.data());
    }

    const bool multiplied = !adopted_ || adopted_->premultiplied();
    std::vector<uint8_t> row;
    for (int y = 0; y < in.height(); ++y, from += stride) {
        float* const out = rgba + (static_cast<size_t>(in.top - r.top + y) * static_cast<size_t>(r.width()) +
                                   static_cast<size_t>(in.left - r.left)) * 4;
        const uint8_t* line = from;
        if (!multiplied && !format.wide) {
            row.resize(columns * 4);
            gfx::premultiply(from, row.data(), columns);
            line = row.data();
        }
        gfx::readStraight(line, format, out, to, columns);
    }
    return true;
}

std::vector<float> CanvasScene::getPixels(int x, int y, int w, int h, gfx::Space to) {
    constexpr int kFar = 1 << 30;
    constexpr int64_t kMost = int64_t{1} << 28;
    if (w <= 0 || h <= 0 || int64_t(w) * h > kMost) return {};
    std::vector<float> out(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0.0f);
    flushCommands();
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (opaque_ && !adopted_) prepareCanvas();   // black where nothing was drawn
    if (x > -kFar && x < kFar && y > -kFar && y < kFar) readFloats(gfx::IRect::xywh(x, y, w, h), to, out.data());
    return out;
}

void CanvasScene::putPixels(const float* data, gfx::Space from, int w, int h, int dx, int dy, int dirtyX, int dirtyY,
                            int dirtyWidth, int dirtyHeight) {
    if (!data || w <= 0 || h <= 0) return;
    const gfx::IRect part = dirtyPart(dirtyX, dirtyY, dirtyWidth, dirtyHeight, w, h);
    if (part.empty()) return;
    // Only that part, as the bitmap has its pixels.
    const size_t columns = static_cast<size_t>(part.width()), rows = static_cast<size_t>(part.height());
    const size_t line = columns * format_.bytes() / 2;   // in uint16_t, which halves need the alignment of
    auto own = std::make_shared_for_overwrite<uint16_t[]>(line * rows);
    std::vector<float> black;
    for (size_t y = 0; y < rows; ++y) {
        const float* row = data + ((static_cast<size_t>(part.top) + y) * static_cast<size_t>(w) + static_cast<size_t>(part.left)) * 4;
        if (opaque_) {   // over black
            black.assign(row, row + columns * 4);
            for (size_t k = 0; k < black.size(); k += 4) {
                const float a = std::clamp(black[k + 3], 0.0f, 1.0f);
                for (size_t c = 0; c < 3; ++c) black[k + c] *= a;
                black[k + 3] = 1;
            }
            row = black.data();
        }
        gfx::writeMultiplied(row, from, own.get() + line * y, format_, columns);
    }
    const uint16_t* const pixels = own.get();

    CanvasCmd cmd;
    cmd.type = CanvasCmd::kPutImageData;
    cmd.img = format_.wide
                  ? gfx::Image::wide(pixels, part.width(), part.height(), format_.space, std::move(own))
                  : gfx::Image::wrap(reinterpret_cast<const uint8_t*>(pixels), part.width(), part.height(), true,
                                     std::move(own), 0, format_.space);
    cmd.p[0] = static_cast<float>(static_cast<int64_t>(dx) + part.left);
    cmd.p[1] = static_cast<float>(static_cast<int64_t>(dy) + part.top);
    commands_.push_back(std::move(cmd));
    changed();
}

bool CanvasScene::readBytes(const gfx::IRect& r, bool premultiplied, uint8_t* rgba) const {
    const size_t pixels = static_cast<size_t>(r.width()) * static_cast<size_t>(r.height());
    std::vector<float> all(pixels * 4, 0.0f);
    if (!readFloats(r, gfx::Space::Srgb, all.data())) return false;
    gfx::writeMultiplied(all.data(), gfx::Space::Srgb, rgba, {}, pixels);
    if (!premultiplied) gfx::unpremultiply(rgba, rgba, pixels);
    return true;
}

void CanvasScene::show() {
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    // (One in memory is drawn from displayImage(), which says its format.)
    if (format_.plain() || adopted_ || !surface_.isGpu()) return;
    if (!shown_) shown_ = render::LayerSurface::make(gpu(), surfWidth_, surfHeight_);
    if (!shown_) return;
    gfx::DisplayList list;
    gfx::Canvas c(list, surfWidth_, surfHeight_);
    gfx::Paint over;
    over.blend = gfx::Blend::Src;
    over.smooth = false;
    c.drawImage(displayImage(), 0, 0, over);
    gpu()->draw(list, shown_.texture);
}

}  // namespace bro::canvas
