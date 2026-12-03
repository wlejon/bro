#include "engine/frame_composite.h"

#include "render/pixel_convert.h"

#include <include/core/SkCanvas.h>
#include <include/core/SkPixmap.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <bit>

namespace bro::engine {

namespace {

render::PresentPixels layerOf(SkSurface* surface) {
    return surface ? render::VulkanPresenter::surfaceLayer(surface) : render::PresentPixels{};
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
    segmentUsed_.clear();
    images_.clear();
    skiaImages_.clear();
    directImage_ = SIZE_MAX;
    key_ = 0x84222325cbf29ce4ull;
    volatile_ = false;
    addKey(static_cast<uint64_t>(w) << 32 | static_cast<uint32_t>(h));
}

// The bottom segment is the frame's base and starts opaque black, so every
// frame (and every capture) is opaque; the ones above GPU images start
// transparent.
SkCanvas* FrameComposite::segmentCanvas() {
    const size_t index = images_.size();
    while (segments_.size() <= index)
        segments_.push_back(SkSurfaces::Raster(SkImageInfo::MakeN32Premul(w_, h_)));
    if (segmentUsed_.size() <= index) segmentUsed_.resize(index + 1, false);
    SkSurface* surface = segments_[index].get();
    if (!surface) return nullptr;
    if (!segmentUsed_[index]) {
        surface->getCanvas()->clear(index == 0 && !transparent_ ? SK_ColorBLACK : SK_ColorTRANSPARENT);
        segmentUsed_[index] = true;
    }
    return surface->getCanvas();
}

render::PresentImage& FrameComposite::place(VkImage image, VkImageLayout layout, uint32_t w, uint32_t h,
                                            const SkRect& dst, const SkIRect* clip) {
    render::PresentImage& out = images_.emplace_back();
    out.image = image;
    out.layout = layout;
    out.width = w;
    out.height = h;
    out.dstX = dst.left();
    out.dstY = dst.top();
    out.dstW = dst.width();
    out.dstH = dst.height();
    if (clip) {
        out.clipped = true;
        out.clip = {{clip->left(), clip->top()},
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
    if (directImage_ + 1 != images_.size()) return 1;
    if (directImage_ + 1 < segmentUsed_.size() && segmentUsed_[directImage_ + 1]) return 2;
    return 0;
}

// The first segment below, then each GPU image with the segment composited
// after it above, over transparency, at the composite's size.
render::PresentFrame FrameComposite::describe() {
    render::PresentFrame frame;
    auto segmentUsed = [&](size_t i) {
        return i < segmentUsed_.size() && segmentUsed_[i] && i < segments_.size();
    };
    if (segmentUsed(0)) frame.below = layerOf(segments_[0].get());
    frame.images = std::move(images_);
    for (size_t i = 0; i < frame.images.size(); ++i)
        if (segmentUsed(i + 1)) frame.images[i].above = layerOf(segments_[i + 1].get());
    frame.clearColor[0] = frame.clearColor[1] = frame.clearColor[2] = 0.0f;
    // Opaque black under everything; nothing under a transparent window's
    // page, whose premultiplied alpha the desktop composites.
    frame.clearColor[3] = transparent_ ? 0.0f : 1.0f;
    frame.width = static_cast<uint32_t>(std::max(0, w_));
    frame.height = static_cast<uint32_t>(std::max(0, h_));
    images_.clear();
    segmentUsed_.clear();
    return frame;
}

void FrameComposite::drop() {
    images_.clear();
    segmentUsed_.clear();
    skiaImages_.clear();
}

std::vector<uint8_t> FrameComposite::basePixels() const {
    SkPixmap pm;
    if (segments_.empty() || !segments_[0] || !segments_[0]->peekPixels(&pm)) return {};
    return render::pixmapToRgba(pm);
}

} // namespace bro::engine
