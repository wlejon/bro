#pragma once

#include "render/skia_canvas_renderer.h"
#include "render/skia_image.h"

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

class GrDeferredDisplayListRecorder;

namespace bro::render {

class GpuImageUpload;  // render/gpu_image_upload.h
class SkiaGpu;         // render/skia_gpu.h

// ---------------------------------------------------------------------------
// SkiaRenderer -- the UI (HTML/CSS) through Skia on Ganesh-Vulkan
//
// Its layer surfaces are GPU surfaces of its SkiaGpu (setGpu) whose images
// VulkanPresenter composites in place. Drawing on a GPU surface is recorded
// into a deferred display list without the SkiaGpu lock — the raster thread
// replays a page while the main thread's canvases use the context — and only
// drawing that list into the surface, when drawing moves off it, takes the
// lock (briefly).
// ---------------------------------------------------------------------------

class SkiaRenderer final : public SkiaCanvasRenderer {
public:
    explicit SkiaRenderer();
    ~SkiaRenderer() override;

    void drawImage(const void* data, size_t len, float x, float y, float w, float h,
                   uint64_t imageId) override;
    void drawSharedPixels(const SharedPixels& px, float sx, float sy, float sw, float sh,
                          float x, float y, float w, float h,
                          ImageSampling sampling = ImageSampling::Smooth) override;
    void setClip(float x, float y, float w, float h) override;

    /// Draw on the GPU through `gpu`: right after construction, before
    /// anything is drawn.
    void setGpu(SkiaGpu* gpu) { gpu_ = gpu; }
    SkiaGpu* skiaGpu() const override { return gpu_; }

    // beginFrame/endFrame bracket a frame of layer replays. endFrame finishes
    // the GPU surfaces drawn since beginFrame (their images ready to sample,
    // the work submitted), then runs the afterSubmit() callbacks.
    void beginFrame(int width, int height) override;
    void endFrame() override;

    /// Run `fn` once this frame's GPU work is submitted (at endFrame) — for
    /// handing an image to another thread only once it is ready to sample.
    void afterSubmit(std::function<void()> fn);

    /// Switch the active drawing surface mid-frame (for compositing layers).
    /// Returns the previous surface, with everything drawn on it applied (and,
    /// outside a frame, finished). The new surface is cleared to transparent;
    /// with `damage` (device px), only that rect is cleared and everything
    /// drawn until the next switch is clipped to it, so the rest of the
    /// surface keeps what it held (a partial raster, render/damage.h).
    /// `origin` (device px) is the point of the full layer the new surface's
    /// top-left stands for: a surface holding part of a layer (a partial
    /// raster's scratch, Engine::replayAppLayers) draws its part.
    sk_sp<SkSurface> switchSurface(sk_sp<SkSurface> newSurface, const SkIRect* damage = nullptr,
                                   SkIPoint origin = {0, 0});

    /// Put `rect` (device px of `dst`) of what `src` holds into `dst`,
    /// replacing those pixels, `src`'s top-left standing for `srcOrigin` of
    /// `dst`. A partial raster's scratch going back into its layer surface
    /// (Engine::replayAppLayers). Finishes `src` first if it is the surface
    /// being drawn; drawn on `dst`'s own canvas, and submitted with the frame.
    void putSurfaceRect(const sk_sp<SkSurface>& src, SkIPoint srcOrigin, const sk_sp<SkSurface>& dst,
                        const SkIRect& rect);

    /// Device pixels per recorded (CSS) unit for the surfaces entered from
    /// here on: beginFrame() and switchSurface() install it as the canvas's
    /// base matrix, below the base save() that resetClip() returns to, so a
    /// surface sized at scale × the CSS size is painted at full resolution
    /// (crisp text on a 2x display). 1 by default.
    void setDeviceScale(float scale) { deviceScale_ = scale > 0.0f ? scale : 1.0f; }
    float deviceScale() const override { return deviceScale_; }

    /// A compositing layer's surface (HTML layers, system panels, iframe
    /// documents), drawn through switchSurface(): GPU with a SkiaGpu.
    using LayerSurface = render::LayerSurface;

    /// A surface of the given size.
    LayerSurface createLayerSurface(int width, int height);

    /// Make `surf` width x height, keeping its surface when it already is:
    /// switchSurface() clears it for the next frame.
    void fitLayerSurface(LayerSurface& surf, int width, int height);

    /// Release the surface (any thread).
    void releaseLayerSurface(LayerSurface& surf) { surf.reset(); }

protected:
    bool useShadowNinePatch() const override { return true; }

private:
    float deviceScale_ = 1.0f;

    SkiaGpu* gpu_ = nullptr;
    // GPU surfaces drawn this frame, finished at endFrame (refs held so a
    // surface released mid-frame is still finished, then dropped under lock).
    std::vector<sk_sp<SkSurface>> touched_;
    bool inFrame_ = false;  // between beginFrame and endFrame
    // Records what is drawn on the current GPU surface (canvas_ is its canvas).
    std::unique_ptr<GrDeferredDisplayListRecorder> recorder_;
    // Draw the recorded list into surface_ (under the lock).
    void endRecording();

    // A cached decoded image as a texture, made once, so a recorded list
    // samples it rather than uploading it every time it is drawn. Dropped
    // (under the lock) with the decoded image's cache entry.
    struct GpuImage {
        sk_sp<SkImage> source;
        sk_sp<SkImage> texture;
        uint64_t lastFrame = 0;
    };
    std::unordered_map<uint64_t, GpuImage> gpuImages_;

    // Shared pixels (drawSharedPixels) by their id: the zero-copy raster
    // image and, drawing on the GPU, its texture, made once. Dropped with the
    // gpu images (and as they are), so the pixels are released ~a second
    // after they were last drawn.
    struct SharedImage {
        sk_sp<SkImage> raster;
        sk_sp<SkImage> texture;
        const uint8_t* data = nullptr;  // identity check: the id names these pixels
        bool mipmapped = false;         // the texture carries mips
        // The upload SkiaGpu::preloadImage started when the picture was
        // decoded, claimed here: `texture` is its image, kept as long as this.
        std::shared_ptr<GpuImageUpload> upload;
        uint64_t lastFrame = 0;
    };
    std::unordered_map<uint64_t, SharedImage> sharedImages_;
    uint64_t imageFrame_ = 0;
    sk_sp<SkImage> gpuImage(uint64_t id, const sk_sp<SkImage>& source);
    void evictGpuImages(bool all);
    std::vector<std::function<void()>> afterSubmit_;
    // Clear the current canvas and set it up for a frame: base matrix at the
    // device scale, then the base save().
    void enterCanvas(const SkIRect* damage = nullptr, SkIPoint origin = {0, 0});
};

} // namespace bro::render
