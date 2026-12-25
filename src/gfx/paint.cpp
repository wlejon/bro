#include "gfx/paint.h"

#include "util/yuv_to_rgb.h"

#include <atomic>
#include <cstring>

namespace bro::gfx {

uint64_t Image::newId() {
    // Above what anyone numbers pictures by for themselves (a terminal's), and
    // below the GPU's mark (gpu_textures.cpp).
    static std::atomic<uint64_t> id{0};
    return (uint64_t(1) << 62) + id.fetch_add(1, std::memory_order_relaxed);
}

ImageRef Image::wrap(const uint8_t* rgba, int width, int height, bool premultiplied, std::shared_ptr<const void> owner,
                     uint64_t id, Space space) {
    if (!rgba || width <= 0 || height <= 0) return nullptr;
    std::shared_ptr<Image> out(new Image);
    out->id_ = id ? id : newId();
    out->width_ = width;
    out->height_ = height;
    out->premultiplied_ = premultiplied;
    out->format_.space = space;
    out->pixels_ = rgba;
    out->owner_ = std::move(owner);
    return out;
}

ImageRef Image::wide(const uint16_t* rgba, int width, int height, Space space, std::shared_ptr<const void> owner) {
    if (!rgba || width <= 0 || height <= 0) return nullptr;
    std::shared_ptr<Image> out(new Image);
    out->id_ = newId();
    out->width_ = width;
    out->height_ = height;
    out->format_ = {space, true};
    out->halves_ = rgba;
    out->owner_ = std::move(owner);
    return out;
}

ImageRef Image::copy(const uint8_t* rgba, int width, int height, size_t stride, bool premultiplied, Space space) {
    if (!rgba || width <= 0 || height <= 0) return nullptr;
    const size_t row = size_t(width) * 4;
    auto own = std::make_shared_for_overwrite<uint8_t[]>(row * size_t(height));
    for (int y = 0; y < height; ++y) std::memcpy(own.get() + row * y, rgba + stride * y, row);
    const uint8_t* at = own.get();
    return wrap(at, width, height, premultiplied, std::move(own), 0, space);
}

ImageRef Image::part(int x, int y, int width, int height) const {
    std::lock_guard lock(partsMutex_);
    for (const Part& p : parts_)
        if (p.x == x && p.y == y && p.width == width && p.height == height) return p.image;
    const uint8_t* from = halves_ ? reinterpret_cast<const uint8_t*>(halves_) : pixels();
    if (!from || x < 0 || y < 0 || width > width_ - x || height > height_ - y) return nullptr;
    const size_t row = size_t(width_) * format_.bytes();
    from += row * size_t(y) + size_t(x) * format_.bytes();
    ImageRef made;
    if (halves_ && width > 0 && height > 0) {
        const size_t line = size_t(width) * 4;
        auto own = std::make_shared_for_overwrite<uint16_t[]>(line * size_t(height));
        for (int k = 0; k < height; ++k) std::memcpy(own.get() + line * size_t(k), from + row * size_t(k), line * 2);
        const uint16_t* at = own.get();
        made = wide(at, width, height, format_.space, std::move(own));
    } else {
        made = copy(from, width, height, row, premultiplied_, format_.space);
    }
    parts_.push_back({x, y, width, height, made});
    return made;
}

ImageRef Image::video(const uint8_t* i420, int width, int height, const util::YuvColour& colour, std::shared_ptr<const void> owner) {
    if (!i420 || width <= 0 || height <= 0) return nullptr;
    std::shared_ptr<Image> out(new Image);
    out->id_ = newId();
    out->width_ = width;
    out->height_ = height;
    out->i420_ = i420;
    out->colour_ = colour;
    out->owner_ = std::move(owner);
    return out;
}

ImageRef Image::video(std::shared_ptr<const util::DevicePicture> picture) {
    if (!picture || picture->width() <= 0 || picture->height() <= 0) return nullptr;
    std::shared_ptr<Image> out(new Image);
    out->id_ = newId();
    out->width_ = picture->width();
    out->height_ = picture->height();
    out->colour_ = picture->colour();
    out->owner_ = picture;
    out->device_ = std::move(picture);
    return out;
}

const uint8_t* Image::converted() const {
    std::call_once(once_, [this] {
        if (halves_) {
            const Conversion change{format_, {}};
            const size_t pixels = size_t(width_) * size_t(height_);
            rgba_ = std::make_unique_for_overwrite<uint8_t[]>(pixels * 4);
            for (size_t k = 0; k < pixels; ++k) {
                float c[4];
                for (size_t j = 0; j < 4; ++j) c[j] = fromHalf(halves_[k * 4 + j]);
                change.multiplied(c);
                for (size_t j = 0; j < 4; ++j) rgba_[k * 4 + j] = uint8_t(std::clamp(c[j], 0.0f, 1.0f) * 255 + 0.5f);
            }
            return;
        }
        const std::vector<uint8_t> back = device_ ? device_->read() : std::vector<uint8_t>();
        const uint8_t* const y = device_ ? (back.empty() ? nullptr : back.data()) : i420_;
        if (!y) return;
        const int half = (width_ + 1) / 2;
        const int b = colour_.bytes();
        const uint8_t* u = y + size_t(width_) * size_t(height_) * size_t(b);
        const uint8_t* v = u + size_t(half) * size_t((height_ + 1) / 2) * size_t(b);
        rgba_ = std::make_unique_for_overwrite<uint8_t[]>(size_t(width_) * size_t(height_) * 4);
        util::i420ToRgba(y, u, v, width_ * b, half * b, half * b, width_, height_, rgba_.get(), width_ * 4, colour_);
    });
    return rgba_.get();
}

ImageRef Image::of(std::shared_ptr<const Texture> texture, int width, int height, PixelFormat format) {
    if (!texture || width <= 0 || height <= 0) return nullptr;
    std::shared_ptr<Image> out(new Image);
    out->id_ = newId();
    out->width_ = width;
    out->height_ = height;
    out->texture_ = std::move(texture);
    out->format_ = format;
    return out;
}

void premultiply(const uint8_t* from, uint8_t* to, size_t pixels) {
    for (size_t k = 0; k < pixels; ++k, from += 4, to += 4) {
        uint32_t v;
        std::memcpy(&v, from, 4);
        const uint32_t a = v >> 24;
        if (a != 255) {
            // Two channels at a time, each (c a + 127) / 255.
            uint32_t rb = (v & 0xff00ff) * a + 0x800080;
            uint32_t g = ((v >> 8) & 0xff) * a + 0x80;
            rb = ((rb + ((rb >> 8) & 0xff00ff)) >> 8) & 0xff00ff;
            g = ((g + (g >> 8)) >> 8) & 0xff;
            v = rb | g << 8 | a << 24;
        }
        std::memcpy(to, &v, 4);
    }
}

void unpremultiply(const uint8_t* from, uint8_t* to, size_t pixels) {
    for (size_t k = 0; k < pixels; ++k, from += 4, to += 4) {
        const uint32_t a = from[3];
        for (int c = 0; c < 3; ++c) to[c] = a == 255 ? from[c] : a ? uint8_t(std::min(255u, (from[c] * 255u + a / 2) / a)) : uint8_t(0);
        to[3] = uint8_t(a);
    }
}

namespace {
std::shared_ptr<Shader> gradient(Shader::Kind kind, std::vector<GradientStop> stops, Tile tile, const Matrix& local) {
    auto s = std::make_shared<Shader>();
    s->kind = kind;
    s->local = local;
    s->tile = tile;
    // In order, each no earlier than the one before it.
    float at = 0;
    for (GradientStop& stop : stops) at = stop.at = std::clamp(std::isnan(stop.at) ? at : stop.at, at, 1.0f);
    s->stops = std::move(stops);
    return s;
}
} // namespace

ShaderRef Shader::linear(Point p0, Point p1, std::vector<GradientStop> stops, Tile tile, const Matrix& local) {
    if (stops.empty()) return nullptr;
    auto s = gradient(Kind::Linear, std::move(stops), tile, local);
    s->p0 = p0;
    s->p1 = p1;
    return s;
}

ShaderRef Shader::radial(Point c0, float r0, Point c1, float r1, std::vector<GradientStop> stops, Tile tile,
                         const Matrix& local) {
    if (stops.empty()) return nullptr;
    auto s = gradient(Kind::Radial, std::move(stops), tile, local);
    s->p0 = c0;
    s->p1 = c1;
    s->r0 = r0;
    s->r1 = r1;
    return s;
}

ShaderRef Shader::sweep(Point c, float t0, float t1, std::vector<GradientStop> stops, Tile tile, const Matrix& local) {
    if (stops.empty()) return nullptr;
    auto s = gradient(Kind::Sweep, std::move(stops), tile, local);
    s->p0 = c;
    s->t0 = t0;
    s->t1 = t1;
    return s;
}

ShaderRef Shader::picture(ImageRef image, Tile x, Tile y, Sampling sampling, const Matrix& local) {
    if (!image) return nullptr;
    auto s = std::make_shared<Shader>();
    s->kind = Kind::Image;
    s->local = local;
    s->image = std::move(image);
    s->tileX = x;
    s->tileY = y;
    s->sampling = sampling;
    return s;
}

} // namespace bro::gfx
