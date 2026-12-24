#pragma once

// What a renderer draws a layer on: a texture of the GPU's, or pixels in
// memory. Copies are of the same surface, and any thread may let one go.

#include "gfx/cpu.h"
#include "gfx/gpu.h"

#include <cstring>
#include <memory>

namespace bro::render {

/// RGBA8, colours multiplied by alpha, rows packed; transparent to begin with.
class Bitmap {
public:
    Bitmap(int width, int height)
        : width_(width), height_(height), rgba_(std::make_unique<uint8_t[]>(size_t(width) * size_t(height) * 4)) {}

    int width() const { return width_; }
    int height() const { return height_; }
    size_t stride() const { return size_t(width_) * 4; }
    size_t bytes() const { return stride() * size_t(height_); }
    uint8_t* data() { return rgba_.get(); }
    const uint8_t* data() const { return rgba_.get(); }
    gfx::Pixels pixels() { return {rgba_.get(), stride(), {0, 0, width_, height_}}; }

private:
    int width_, height_;
    std::unique_ptr<uint8_t[]> rgba_;
};
using BitmapRef = std::shared_ptr<Bitmap>;

struct LayerSurface {
    gfx::TextureRef texture;   // on the GPU
    BitmapRef bitmap;          // or not

    int width() const { return texture ? texture->width() : bitmap ? bitmap->width() : 0; }
    int height() const { return texture ? texture->height() : bitmap ? bitmap->height() : 0; }
    bool isGpu() const { return texture != nullptr; }
    explicit operator bool() const { return texture || bitmap; }
    bool operator==(const LayerSurface&) const = default;
    void reset() { *this = {}; }

    /// One of this size: the GPU's where there is one. Empty when it cannot be made.
    static LayerSurface make(gfx::Gpu* gpu, int width, int height) {
        LayerSurface s;
        if (width <= 0 || height <= 0) return s;
        if (gpu) s.texture = gpu->target(width, height);
        else s.bitmap = std::make_shared<Bitmap>(width, height);
        return s;
    }
};

/// All of it, RGBA8 with colours multiplied by alpha, rows packed; waits for
/// what has been submitted.
inline bool readSurface(gfx::Gpu* gpu, const LayerSurface& s, uint8_t* rgba) {
    if (s.bitmap) std::memcpy(rgba, s.bitmap->data(), s.bitmap->bytes());
    else if (!s.texture || !gpu) return false;
    else return gpu->read(*s.texture, {0, 0, s.width(), s.height()}, rgba, size_t(s.width()) * 4);
    return true;
}

}  // namespace bro::render
