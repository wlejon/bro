#include "engine/frame_composite.h"
#include "gfx/canvas.h"

#include "gfx/cpu.h"

#include <algorithm>
#include <bit>

namespace bro::engine {

namespace {

render::PresentPixels layerOf(const render::Bitmap& b) {
    return {b.data(), uint32_t(b.width()), uint32_t(b.height()), uint32_t(b.stride()), false};
}

}  // namespace

FrameComposite::FrameComposite() = default;
FrameComposite::~FrameComposite() = default;

void FrameComposite::begin(int w, int h, bool transparent) {
    if (w_ != w || h_ != h) {
        segments_.clear();
        w_ = w;
        h_ = h;
    }
    transparent_ = transparent;
    for (auto& s : segments_) s->used = false;
    images_.clear();
    textures_.clear();
    directImage_ = SIZE_MAX;
    key_ = 0x84222325cbf29ce4ull;
    volatile_ = false;
    addKey(static_cast<uint64_t>(w) << 32 | static_cast<uint32_t>(h));
}

// The bottom segment is the frame's base and starts opaque black, so every
// frame (and every capture) is opaque; the ones above GPU images start
// transparent.
gfx::Canvas* FrameComposite::segmentCanvas() {
    if (w_ <= 0 || h_ <= 0) return nullptr;
    const size_t index = images_.size();
    while (segments_.size() <= index) segments_.push_back(std::make_unique<Segment>(w_, h_));
    Segment& s = *segments_[index];
    if (!s.used) {
        s.list.clear();
        s.canvas.listCleared();
        s.canvas.clear(index == 0 && !transparent_ ? gfx::Color{0, 0, 0, 1} : gfx::Color{0, 0, 0, 0});
        s.used = true;
    }
    return &s.canvas;
}

render::PresentImage& FrameComposite::place(VkImage image, VkImageLayout layout, uint32_t w, uint32_t h,
                                            const gfx::Rect& dst, const gfx::IRect* clip) {
    render::PresentImage& out = images_.emplace_back();
    out.image = image;
    out.layout = layout;
    out.width = w;
    out.height = h;
    out.dstX = dst.left;
    out.dstY = dst.top;
    out.dstW = dst.width();
    out.dstH = dst.height();
    if (clip) {
        out.clipped = true;
        out.clip = {{clip->left, clip->top},
                    {static_cast<uint32_t>(std::max(0, clip->width())),
                     static_cast<uint32_t>(std::max(0, clip->height()))}};
    }
    addKey((uint64_t)(image));  // a pointer or a 64-bit handle, by platform
    addKey(static_cast<uint64_t>(w) << 32 | h);
    for (float f : {out.dstX, out.dstY, out.dstW, out.dstH}) addKey(std::bit_cast<uint32_t>(f));
    if (out.clipped)
        addKey(static_cast<uint64_t>(static_cast<uint32_t>(out.clip.offset.x)) << 32 ^
               static_cast<uint32_t>(out.clip.offset.y) ^ static_cast<uint64_t>(out.clip.extent.width) << 16 ^
               static_cast<uint64_t>(out.clip.extent.height) << 40);
    return out;
}

void FrameComposite::markDirectCandidate(const render::DmabufLayerSource& src) {
    if (images_.empty()) return;
    const render::PresentImage& img = images_.back();
    directImage_ = images_.size() - 1;
    directSrc_ = src;
    directQuad_ = render::LayerQuad{};
    directQuad_.x = img.dstX;
    directQuad_.y = img.dstY;
    directQuad_.w = img.dstW;
    directQuad_.h = img.dstH;
    if (img.clipped) {
        directQuad_.clipX = static_cast<float>(img.clip.offset.x);
        directQuad_.clipY = static_cast<float>(img.clip.offset.y);
        directQuad_.clipW = static_cast<float>(img.clip.extent.width);
        directQuad_.clipH = static_cast<float>(img.clip.extent.height);
    }
}

int FrameComposite::directBlocker() const {
    if (directImage_ == SIZE_MAX) return -1;
    if (directImage_ + 1 != images_.size() || images_[directImage_].roundCount > 0) return 1;
    if (segmentUsed(directImage_ + 1)) return 2;
    return 0;
}

// The first segment below, then each GPU image with the segment composited
// after it above, over transparency, at the composite's size.
render::PresentFrame FrameComposite::describe() {
    render::PresentFrame frame;
    for (auto& s : segments_)
        if (s->used) gfx::draw(s->list, s->pixels.pixels());
    if (segmentUsed(0)) frame.below = layerOf(segments_[0]->pixels);
    frame.images = std::move(images_);
    for (size_t i = 0; i < frame.images.size(); ++i)
        if (segmentUsed(i + 1)) frame.images[i].above = layerOf(segments_[i + 1]->pixels);
    frame.clearColor[0] = frame.clearColor[1] = frame.clearColor[2] = 0.0f;
    // Opaque black under everything; nothing under a transparent window's
    // page, whose premultiplied alpha the desktop composites.
    frame.clearColor[3] = transparent_ ? 0.0f : 1.0f;
    frame.width = static_cast<uint32_t>(std::max(0, w_));
    frame.height = static_cast<uint32_t>(std::max(0, h_));
    images_.clear();
    for (auto& s : segments_) s->used = false;
    return frame;
}

void FrameComposite::drop() {
    images_.clear();
    for (auto& s : segments_) s->used = false;
    textures_.clear();
}

std::vector<uint8_t> FrameComposite::basePixels() const {
    if (segments_.empty()) return {};
    const render::Bitmap& b = segments_[0]->pixels;
    return {b.data(), b.data() + b.bytes()};
}

} // namespace bro::engine
