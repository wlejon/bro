#pragma once

#include "render/canvas_renderer.h"
#include "render/surface.h"

#include <functional>
#include <memory>
#include <vector>

namespace bro::render {

// ---------------------------------------------------------------------------
// SurfaceRenderer -- the UI (HTML/CSS), a surface for each layer
//
// VulkanPresenter composites the surfaces' textures in place. What is drawn on
// a surface is a display list until drawing moves off it, and the lists of a
// frame are drawn together, in one submission, at its end. Without a Gpu the
// surfaces are pixels in memory, drawn as soon as drawing moves off them.
// ---------------------------------------------------------------------------

class SurfaceRenderer final : public CanvasRenderer {
public:
    /// Draw with `gpu`: right after construction, before anything is drawn.
    void setGpu(gfx::Gpu* gpu) { gpu_ = gpu; }
    gfx::Gpu* gpu() const override { return gpu_; }

    // beginFrame/endFrame bracket a frame of layer replays. endFrame submits
    // what was drawn since beginFrame, then runs the afterSubmit() callbacks.
    // Drawing between the two needs a surface: the frame has none of its own.
    void beginFrame(int width, int height) override;
    void endFrame() override;

    /// Run `fn` once this frame's GPU work is submitted (at endFrame) — for
    /// handing a texture to another thread only once it is ready to sample.
    void afterSubmit(std::function<void()> fn);

    /// Switch the active drawing surface (for compositing layers) and return
    /// the previous one; outside a frame, what was drawn on that is submitted.
    /// The new surface is cleared to transparent; with `damage` (device px),
    /// only that rect is cleared and everything drawn until the next switch is
    /// clipped to it, so the rest of the surface keeps what it held (a partial
    /// raster, render/damage.h).
    /// `origin` (device px) is the point of the full layer the new surface's
    /// top-left stands for: a surface holding part of a layer (a promoted
    /// element's) draws its part.
    LayerSurface switchSurface(LayerSurface next, const gfx::IRect* damage = nullptr, int originX = 0, int originY = 0);
    /// The surface being drawn on.
    const LayerSurface& surface() const { return surface_; }

    /// Device pixels per recorded (CSS) unit for the surfaces entered from
    /// here on: switchSurface() installs it as the canvas's base matrix, below
    /// the base save() that resetClip() returns to, so a surface sized at
    /// scale × the CSS size is painted at full resolution (crisp text on a 2x
    /// display). 1 by default.
    void setDeviceScale(float scale) { deviceScale_ = scale > 0.0f ? scale : 1.0f; }
    float deviceScale() const override { return deviceScale_; }

    /// A compositing layer's surface (HTML layers, system panels, iframe
    /// documents), drawn through switchSurface().
    LayerSurface createLayerSurface(int width, int height) { return LayerSurface::make(gpu_, width, height); }

    /// Make `surf` width x height, keeping its surface when it already is:
    /// switchSurface() clears it for the next frame.
    void fitLayerSurface(LayerSurface& surf, int width, int height);

private:
    struct Drawn {
        std::unique_ptr<gfx::DisplayList> list;
        gfx::TextureRef to;
        gfx::IRect only;   // empty: all of it
    };
    void leaveSurface();
    void submit();
    void recycle(std::unique_ptr<gfx::DisplayList> list);

    float deviceScale_ = 1.0f;
    gfx::Gpu* gpu_ = nullptr;
    LayerSurface surface_;
    gfx::IRect damage_;
    bool inFrame_ = false;
    std::vector<Drawn> drawn_;   // waiting for the frame's end
    std::vector<std::unique_ptr<gfx::DisplayList>> spare_;
    std::vector<std::function<void()>> afterSubmit_;
};

} // namespace bro::render
