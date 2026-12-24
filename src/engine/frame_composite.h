#pragma once
// One frame's composite, as it is built and presented: the GPU images the
// presenter draws in place (3D scenes, WebGL canvases, HTML and canvas layers,
// client buffers), the CPU segments that CPU-drawn layers composite into
// between them, the client buffer the frame could be scanned out as, and the
// frame's key, which says whether it shows anything the last presented frame
// did not.
//
// Bottom to top: CPU layers composite into segment 0 until a GPU image is
// placed; the layers after it go into segment 1, blended over it, and so on.
// What each layer is and where it goes is the engine's (compositeLayers in
// engine_frame_composite.cpp); this holds the result.

#include "render/layer_source.h"
#include "render/surface.h"
#include "render/vulkan_presenter.h"
#include "gfx/canvas.h"

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace bro::engine {

class FrameComposite {
public:
    FrameComposite();
    ~FrameComposite();

    // Start a frame `w` x `h` device px. A transparent frame's base segment
    // starts transparent (a transparent window's desktop shows where the
    // page paints nothing); otherwise opaque black. Forgets the last frame's
    // images; the CPU segments are kept while the size holds.
    void begin(int w, int h, bool transparent);
    int width() const { return w_; }
    int height() const { return h_; }
    // Device px per CSS px across a viewport `cssW` (`cssH`) wide.
    float scaleX(int cssW) const { return static_cast<float>(w_) / static_cast<float>(cssW > 0 ? cssW : 1); }
    float scaleY(int cssH) const { return static_cast<float>(h_) / static_cast<float>(cssH > 0 ? cssH : 1); }

    // The segment the next CPU layer composites into: the one above the last
    // GPU image, cleared the first time it is drawn into this frame.
    gfx::Canvas* segmentCanvas();

    // Place a GPU image at `dst` (device px), clipped to `clip` when given.
    // Its placement goes into the key.
    render::PresentImage& place(VkImage image, VkImageLayout layout, uint32_t w, uint32_t h,
                                const gfx::Rect& dst, const gfx::IRect* clip);
    // A texture placed this frame, kept alive until it is submitted.
    void keepAlive(gfx::TextureRef texture) { textures_.push_back(std::move(texture)); }
    bool hasImages() const { return !images_.empty(); }

    // The image just placed is client buffer `src`: the frame may be shown as
    // that buffer alone (DRM direct scanout) if nothing ends up above it.
    void markDirectCandidate(const render::DmabufLayerSource& src);
    // Why the frame cannot be the candidate alone: -1 there is none, 1 a GPU
    // image above it, 2 CPU drawing above it; 0 it can.
    int directBlocker() const;
    const render::DmabufLayerSource& directSource() const { return directSrc_; }
    const render::LayerQuad& directQuad() const { return directQuad_; }

    // The key: what the frame shows, hashed as it is composited.
    void addKey(uint64_t v) { key_ ^= v + 0x9e3779b97f4a7c15ull + (key_ << 6) + (key_ >> 2); }
    // A layer whose content cannot be keyed (drawn every frame).
    void markVolatile() { volatile_ = true; }
    // The frame shows nothing new over the last one presented.
    bool unchanged() const { return !volatile_ && presentedValid_ && key_ == presentedKey_; }
    // This frame was presented; `holdable`: a repeat of it may be held.
    void notePresented(bool holdable) { presentedKey_ = key_; presentedValid_ = holdable; }
    // The next frame presents whatever it shows (a resize, a new swapchain).
    void invalidatePresented() { presentedValid_ = false; }

    // The frame for the presenter (its images move out).
    render::PresentFrame describe();
    // The frame was not composited by the presenter (held, scanned out):
    // its images go.
    void drop();
    // The submission that sampled the textures is recorded.
    void releaseSubmitted() { textures_.clear(); }

    // The CPU composite (the base segment) as RGBA8, premultiplied as it was
    // drawn; empty without one.
    std::vector<uint8_t> basePixels() const;

private:
    int w_ = 0, h_ = 0;
    bool transparent_ = false;
    // The CPU layers between two GPU images: recorded, and drawn when the
    // frame is described.
    struct Segment {
        Segment(int w, int h) : pixels(w, h), canvas(list, w, h) {}
        render::Bitmap pixels;
        gfx::DisplayList list;
        gfx::Canvas canvas;
        bool used = false;
    };
    bool segmentUsed(size_t i) const { return i < segments_.size() && segments_[i]->used; }
    std::vector<std::unique_ptr<Segment>> segments_;
    std::vector<render::PresentImage> images_;
    std::vector<gfx::TextureRef> textures_;
    size_t directImage_ = SIZE_MAX;
    render::DmabufLayerSource directSrc_;
    render::LayerQuad directQuad_;
    uint64_t key_ = 0;
    bool volatile_ = false;
    uint64_t presentedKey_ = 0;
    bool presentedValid_ = false;
};

} // namespace bro::engine
