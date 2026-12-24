#include "gfx/paint.h"

#include <atomic>
#include <cstring>

namespace bro::gfx {

namespace {
uint64_t nextId() {
    static std::atomic<uint64_t> id{0};
    return id.fetch_add(1, std::memory_order_relaxed) + 1;
}
} // namespace

ImageRef Image::wrap(const uint8_t* rgba, int width, int height, bool premultiplied, std::shared_ptr<const void> owner) {
    if (!rgba || width <= 0 || height <= 0) return nullptr;
    std::shared_ptr<Image> out(new Image);
    out->id_ = nextId();
    out->width_ = width;
    out->height_ = height;
    out->premultiplied_ = premultiplied;
    out->pixels_ = rgba;
    out->owner_ = std::move(owner);
    return out;
}

ImageRef Image::copy(const uint8_t* rgba, int width, int height, size_t stride, bool premultiplied) {
    if (!rgba || width <= 0 || height <= 0) return nullptr;
    const size_t row = size_t(width) * 4;
    auto own = std::make_shared_for_overwrite<uint8_t[]>(row * size_t(height));
    for (int y = 0; y < height; ++y) std::memcpy(own.get() + row * y, rgba + stride * y, row);
    const uint8_t* at = own.get();
    return wrap(at, width, height, premultiplied, std::move(own));
}

ImageRef Image::of(std::shared_ptr<const Texture> texture, int width, int height) {
    if (!texture || width <= 0 || height <= 0) return nullptr;
    std::shared_ptr<Image> out(new Image);
    out->id_ = nextId();
    out->width_ = width;
    out->height_ = height;
    out->texture_ = std::move(texture);
    return out;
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
