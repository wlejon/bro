#include "render/skia_backend.h"
#include "render/skia_gpu.h"
#include "render/shared_pixels_image.h"
#include "util/log.h"

#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkSurface.h>
#include <include/gpu/ganesh/GrRecordingContext.h>
#include <include/gpu/ganesh/SkImageGanesh.h>
#include <include/private/chromium/GrDeferredDisplayList.h>
#include <include/private/chromium/GrDeferredDisplayListRecorder.h>
#include <include/private/chromium/GrSurfaceCharacterization.h>

#include <algorithm>
#include <cmath>

namespace bro::render {

SkiaRenderer::SkiaRenderer() = default;

SkiaRenderer::~SkiaRenderer() {
    // GPU objects go under the context lock before ~SkiaCanvasRenderer tears
    // down shaper_/fonts_/surface_.
    evictGpuImages(/*all=*/true);
    if (gpu_) {
        SkiaGpu::Lock lock = gpu_->lock();
        recorder_.reset();
        touched_.clear();
        afterSubmit_.clear();
    } else {
        recorder_.reset();
        touched_.clear();
        afterSubmit_.clear();
    }
    surface_.reset();
}

void SkiaRenderer::drawImage(const void* data, size_t len, float x, float y, float w, float h,
                             uint64_t imageId) {
    if (!canvas_) return;
    sk_sp<SkImage> image = imageCache_.resolve(imageId, data, len);
    if (!image) return;
    if (recorder_ && imageId != 0) image = gpuImage(imageId, image);
    const bool mips = !recorder_ || imageId != 0;
    canvas_->drawImageRect(image, SkRect::MakeXYWH(x, y, w, h),
                           imageSamplingOptions(ImageSampling::Smooth, mips));
}

void SkiaRenderer::setClip(float x, float y, float w, float h) {
    if (!canvas_) return;
    const SkRect r = SkRect::MakeXYWH(x, y, w, h);
    // A clip on whole device pixels (an overflow clip DrawTraversal::snapClip
    // put there) cuts the same pixels antialiased or not; antialiased, Ganesh
    // merges it with a rounded clip inside it into one rounded element, as a
    // scroll layer's surface has that rounded clip alone (its scroller's clip
    // is the compositor's). Off the grid (under a transform) it stays hard.
    const SkMatrix& m = canvas_->getTotalMatrix();
    bool onGrid = false;
    if (m.rectStaysRect()) {
        const SkRect d = m.mapRect(r);
        auto whole = [](float v) { return std::fabs(v - std::round(v)) < 1e-3f; };
        onGrid = whole(d.fLeft) && whole(d.fTop) && whole(d.fRight) && whole(d.fBottom);
    }
    canvas_->clipRect(r, onGrid);
}

void SkiaRenderer::beginFrame(int width, int height) {
    // Every layer is drawn into a GPU surface of its own (switchSurface) and
    // the presenter samples those: the frame's own surface is only the canvas
    // between them and is never read, so it is one pixel rather than a
    // window-sized bitmap cleared every frame.
    (void)width;
    (void)height;
    if (!surface_) surface_ = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(1, 1));

    canvas_ = surface_ ? surface_->getCanvas() : nullptr;
    if (canvas_) enterCanvas();

    imageCache_.beginFrame();
    ++imageFrame_;
    evictGpuImages(/*all=*/false);
    inFrame_ = true;
}

void SkiaRenderer::endFrame() {
    if (canvas_) canvas_->restore();
    endRecording();
    canvas_ = nullptr;
    inFrame_ = false;

    if (!touched_.empty()) {
        if (gpu_) {
            SkiaGpu::Lock lock = gpu_->lock();
            std::vector<SkSurface*> surfaces;
            surfaces.reserve(touched_.size());
            for (auto& s : touched_) surfaces.push_back(s.get());
            gpu_->finish(surfaces);
        }
        touched_.clear();
    }
    auto callbacks = std::move(afterSubmit_);
    afterSubmit_.clear();
    for (auto& fn : callbacks) fn();
}

void SkiaRenderer::afterSubmit(std::function<void()> fn) {
    afterSubmit_.push_back(std::move(fn));
}

sk_sp<SkSurface> SkiaRenderer::switchSurface(sk_sp<SkSurface> newSurface, const SkIRect* damage,
                                             SkIPoint origin) {
    if (canvas_) canvas_->restore();
    endRecording();

    auto prev = std::move(surface_);
    surface_ = std::move(newSurface);
    canvas_ = nullptr;
    if (surface_ && surface_->recordingContext()) {
        GrSurfaceCharacterization characterization;
        bool characterized = false;
        {
            SkiaGpu::Lock lock = gpu_->lock();
            characterized = surface_->characterize(&characterization);
        }
        if (characterized) {
            recorder_ = std::make_unique<GrDeferredDisplayListRecorder>(characterization);
            canvas_ = recorder_->getCanvas();
        }
        if (!canvas_) LOG_ERROR("SkiaRenderer: cannot record for a GPU surface; its layer stays blank");
        if (inFrame_ && std::find(touched_.begin(), touched_.end(), surface_) == touched_.end())
            touched_.push_back(surface_);
    } else if (surface_) {
        canvas_ = surface_->getCanvas();
    }
    if (canvas_) enterCanvas(damage, origin);

    return prev;
}

void SkiaRenderer::endRecording() {
    if (!recorder_) return;
    sk_sp<GrDeferredDisplayList> ddl = recorder_->detach();
    SkiaGpu::Lock lock = gpu_->lock();
    recorder_.reset();
    if (ddl && !skgpu::ganesh::DrawDDL(surface_.get(), ddl))
        LOG_ERROR("SkiaRenderer: a recorded layer does not match its surface");
    ddl.reset();
    if (!inFrame_) gpu_->finish(surface_.get());
}

sk_sp<SkImage> SkiaRenderer::gpuImage(uint64_t id, const sk_sp<SkImage>& source) {
    auto it = gpuImages_.find(id);
    if (it != gpuImages_.end() && it->second.source == source) {
        it->second.lastFrame = imageFrame_;
        return it->second.texture;
    }
    SkiaGpu::Lock lock = gpu_->lock();
    sk_sp<SkImage> texture = SkImages::TextureFromImage(gpu_->context(), source, skgpu::Mipmapped::kYes,
                                                        skgpu::Budgeted::kYes);
    if (!texture) return source;
    gpuImages_[id] = GpuImage{source, texture, imageFrame_};
    return texture;
}

void SkiaRenderer::drawSharedPixels(const SharedPixels& px, float sx, float sy, float sw, float sh,
                                    float x, float y, float w, float h, ImageSampling sampling) {
    if (!canvas_ || !px.data() || px.id == 0) return;
    SharedImage& e = sharedImages_[px.id];
    if (e.data != px.data()) {
        e = SharedImage{};
        e.data = px.data();
    }
    e.lastFrame = imageFrame_;
    const bool wantMips = sampling == ImageSampling::Smooth;
    if (recorder_ && px.i420 && (!e.texture || (wantMips && !e.mipmapped))) {
        SkiaGpu::Lock lock = gpu_->lock();
        if (sk_sp<SkImage> tex = makePlanarTexture(gpu_->context(), px, wantMips)) {
            e.texture = std::move(tex);
            e.mipmapped = wantMips;
        }
    }
    const bool planar = recorder_ && px.i420 && e.texture;
    if (!planar && !e.raster) e.raster = makeSharedPixelsImage(px);
    if (!planar && !e.raster) return;
    sk_sp<SkImage> image = planar ? e.texture : e.raster;
    if (recorder_ && !planar) {
        if (!e.texture && !e.upload) {
            if ((e.upload = gpu_->findUpload(px.id, /*claim=*/true)) && e.upload->ensureSubmitted()) {
                SkiaGpu::Lock lock = gpu_->lock();
                if (sk_sp<SkImage> tex = e.upload->image(*gpu_)) {
                    e.texture = std::move(tex);
                    e.mipmapped = true;
                }
            }
        }
        if (!e.texture || (wantMips && !e.mipmapped)) {
            SkiaGpu::Lock lock = gpu_->lock();
            sk_sp<SkImage> tex = SkImages::TextureFromImage(
                gpu_->context(), e.raster, wantMips ? skgpu::Mipmapped::kYes : skgpu::Mipmapped::kNo,
                skgpu::Budgeted::kYes);
            if (tex) {
                e.texture = std::move(tex);
                e.mipmapped = wantMips;
            }
        }
        if (e.texture) image = e.texture;
    }
    drawSharedPixelsImage(canvas_, image, sx, sy, sw, sh, x, y, w, h, sampling,
                          /*mipmaps=*/wantMips && (!recorder_ || e.mipmapped));
}

void SkiaRenderer::evictGpuImages(bool all) {
    constexpr uint64_t kEvictAfterFrames = 60;
    if (gpuImages_.empty() && sharedImages_.empty()) return;
    std::optional<SkiaGpu::Lock> lock;
    if (gpu_) lock.emplace(gpu_->lock());
    for (auto it = gpuImages_.begin(); it != gpuImages_.end();) {
        if (all || it->second.lastFrame + kEvictAfterFrames < imageFrame_) it = gpuImages_.erase(it);
        else ++it;
    }
    for (auto it = sharedImages_.begin(); it != sharedImages_.end();) {
        if (all || it->second.lastFrame + kEvictAfterFrames < imageFrame_) it = sharedImages_.erase(it);
        else ++it;
    }
}

void SkiaRenderer::putSurfaceRect(const sk_sp<SkSurface>& src, SkIPoint srcOrigin, const sk_sp<SkSurface>& dst,
                                  const SkIRect& rect) {
    if (!src || !dst) return;
    if (surface_ == src) {
        if (canvas_) canvas_->restore();
        endRecording();
        canvas_ = nullptr;
        surface_ = nullptr;
    }
    std::optional<SkiaGpu::Lock> lock;
    if (gpu_) lock.emplace(gpu_->lock());
    sk_sp<SkImage> picture = src->makeImageSnapshot();
    SkCanvas* c = dst->getCanvas();
    if (!picture || !c) return;
    c->restoreToCount(1);
    c->save();
    c->resetMatrix();
    c->clipIRect(rect);
    SkPaint put;
    put.setBlendMode(SkBlendMode::kSrc);
    c->drawImage(picture, static_cast<float>(srcOrigin.fX), static_cast<float>(srcOrigin.fY), SkSamplingOptions(),
                 &put);
    c->restore();
    if (gpu_ && inFrame_ && std::find(touched_.begin(), touched_.end(), dst) == touched_.end())
        touched_.push_back(dst);
}

void SkiaRenderer::enterCanvas(const SkIRect* damage, SkIPoint origin) {
    if (!canvas_) return;
    canvas_->restoreToCount(1);
    canvas_->resetMatrix();
    if (origin.fX || origin.fY)
        canvas_->translate(static_cast<float>(-origin.fX), static_cast<float>(-origin.fY));
    minSaveCount_ = 1;
    // Clear the whole surface before any clip: a scissored clear on
    // Ganesh-Vulkan left stale blocks in place on partial passes.
    canvas_->clear(SK_ColorTRANSPARENT);
    if (damage) {
        canvas_->save();
        canvas_->clipIRect(*damage);
        minSaveCount_ = 2;
    }
    if (deviceScale_ != 1.0f) canvas_->scale(deviceScale_, deviceScale_);
    canvas_->save();
}

SkiaRenderer::LayerSurface SkiaRenderer::createLayerSurface(int width, int height) {
    if (!gpu_) {
        if (width <= 0 || height <= 0) return {};
        return LayerSurface(SkSurfaces::Raster(SkImageInfo::MakeN32Premul(width, height)), nullptr);
    }
    return gpu_->makeSurface(width, height);
}

void SkiaRenderer::fitLayerSurface(LayerSurface& surf, int width, int height) {
    if (surf.surface && surf.surface->width() == width && surf.surface->height() == height) return;
    surf = createLayerSurface(width, height);
}

} // namespace bro::render
