#include "render/drawing.h"

#include "gfx/cpu.h"
#include "render/font_family.h"
#include "render/pixel_convert.h"
#include "render/text_blob.h"

namespace bro::render {

const BitmapRef& Drawing::finish() {
    gfx::draw(list_, bitmap_->pixels());
    return bitmap_;
}

gfx::ImageRef pictureOfBgra(const uint8_t* bgra, int width, int height) {
    if (!bgra || width <= 0 || height <= 0) return nullptr;
    auto own = std::make_shared<Bitmap>(width, height);
    copyPixels32(own->data(), own->stride(), bgra, own->stride(), uint32_t(width), uint32_t(height), true);
    const uint8_t* const rgba = own->data();
    return gfx::Image::wrap(rgba, width, height, true, std::move(own));
}

std::vector<uint8_t> bgraOf(const Bitmap& b) {
    std::vector<uint8_t> out(b.bytes());
    copyPixels32(out.data(), b.stride(), b.data(), b.stride(), uint32_t(b.width()), uint32_t(b.height()), true);
    return out;
}

Lettering::Lettering(std::string_view family, float size, gfx::FontStyle style)
    : family_(family), style_(style), font_(resolveFont(family, size, style, nullptr)) {}

const ShapedRun* Lettering::shape(std::string_view text) {
    return text.empty() ? nullptr : shaper_.shape(text, font_, family_, style_, fallback_);
}

float Lettering::width(std::string_view text) {
    const ShapedRun* run = shape(text);
    return run ? run->width() : 0.0f;
}

void Lettering::draw(gfx::Canvas& canvas, std::string_view text, float x, float baseline, gfx::Color color) {
    const ShapedRun* run = shape(text);
    const TextBlobRef blob = run ? run->makeBlob() : nullptr;
    if (!blob) return;
    gfx::Paint paint;
    paint.color = color;
    drawTextBlob(canvas, *blob, x, baseline, paint);
}

} // namespace bro::render
