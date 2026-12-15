// CanvasScene's raster side: command replay onto the SkSurface (GPU or CPU),
// and the per-frame rasterize the compositor calls. The recording API that fills the
// command buffer lives in canvas_scene.cpp and canvas_scene_state.cpp.

#include "canvas/canvas_scene.h"
#include "util/log.h"
#include "util/time.h"

#include <include/core/SkData.h>
#include <include/core/SkImage.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkM44.h>
#include <include/core/SkPixmap.h>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace bro::canvas {

void CanvasScene::stageCommandsForRaster() {
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    stagedRasterOnly_.store(preferRaster_ || isOrphaned(), std::memory_order_release);
    if (commands_.empty()) return;
    if (stagedCommands_.empty()) {
        std::swap(commands_, stagedCommands_);
    } else {
        stagedCommands_.insert(stagedCommands_.end(),
            std::make_move_iterator(commands_.begin()),
            std::make_move_iterator(commands_.end()));
        commands_.clear();
    }
}

// Streaming-buffer canvas fast path. When a frame's command buffer consists
// only of putImageData calls, the SkCanvas replay (paint setup, transform
// save/restore, draw-image submission) is pure overhead: each put replaces
// its rectangle's pixels, so they go straight to the surface as bulk pixel
// copies via SkSurface::writePixels, in order, with no draw pipeline
// activity. A put a later one covers whole is skipped, so the dominant
// pattern (one buffer put over the same rectangle each frame: noise fields,
// audio waveforms, spectrograms, voxel mini-maps) is one copy. Puts into
// different rectangles (strips side by side) are each written: taking only
// the last lost the others.
//
// Conservative check: every command must be kPutImageData with readable
// pixels and on the surface. If any other op is present (paths, text,
// transforms, clears, etc.) we fall back to the regular replay; partial-region
// writes are handled correctly by writePixels' offset args.
//
// Returns true if the fast path consumed the commands; the caller should
// then clear the buffer and return without running the normal replay.
static bool tryStreamingPutImageDataFastPath(SkSurface* surface,
                                             std::vector<CanvasCmd>& cmds)
{
    if (!surface || cmds.empty()) return false;
    const int sw = surface->width();
    const int sh = surface->height();
    std::vector<SkPixmap> pms(cmds.size());
    std::vector<SkIRect> rects(cmds.size());
    for (size_t i = 0; i < cmds.size(); ++i) {
        const CanvasCmd& cmd = cmds[i];
        if (cmd.type != CanvasCmd::kPutImageData || !cmd.src.isEmpty() || !cmd.img) return false;
        if (!cmd.img->peekPixels(&pms[i])) return false;
        if (!std::isfinite(cmd.p[0]) || !std::isfinite(cmd.p[1]) ||
            cmd.p[0] < -1e7f || cmd.p[0] > 1e7f || cmd.p[1] < -1e7f || cmd.p[1] > 1e7f)
            return false;
        const int dx = static_cast<int>(cmd.p[0]);
        const int dy = static_cast<int>(cmd.p[1]);
        // writePixels will clip silently to the surface, but reject obviously
        // bad offsets so we do not mask an engine bug with an empty write.
        if (static_cast<int64_t>(dx) + pms[i].width() <= 0 ||
            static_cast<int64_t>(dy) + pms[i].height() <= 0 ||
            dx >= sw || dy >= sh)
            return false;
        rects[i] = SkIRect::MakeXYWH(dx, dy, pms[i].width(), pms[i].height());
    }
    for (size_t i = 0; i < cmds.size(); ++i) {
        bool covered = false;
        for (size_t j = i + 1; j < cmds.size() && !covered; ++j) covered = rects[j].contains(rects[i]);
        if (!covered) surface->writePixels(pms[i], rects[i].x(), rects[i].y());
    }
    return true;
}

void CanvasScene::replayOne(SkCanvas* c, CanvasCmd& cmd) {
    switch (cmd.type) {
    case CanvasCmd::kFillRect:
    case CanvasCmd::kStrokeRect:
        c->drawRect(SkRect::MakeXYWH(cmd.p[0], cmd.p[1], cmd.p[2], cmd.p[3]), cmd.paint);
        break;
    case CanvasCmd::kClearRect: {
        SkPaint clr;
        clr.setBlendMode(SkBlendMode::kClear);
        c->drawRect(SkRect::MakeXYWH(cmd.p[0], cmd.p[1], cmd.p[2], cmd.p[3]), clr);
        break;
    }
    case CanvasCmd::kStrokePath:
    case CanvasCmd::kFillPath:
        c->drawPath(cmd.path, cmd.paint);
        break;
    case CanvasCmd::kClipPath:
        c->clipPath(cmd.path, true);
        break;
    case CanvasCmd::kFillText:
    case CanvasCmd::kStrokeText: {
        bool scaled = cmd.p[2] > 0.0f && cmd.p[2] < 1.0f;
        if (scaled) {
            c->save();
            c->translate(cmd.p[3], 0.0f);
            c->scale(cmd.p[2], 1.0f);
        }
        // Shaped at record time; this thread only replays glyphs.
        if (cmd.blob) c->drawTextBlob(cmd.blob, cmd.p[0], cmd.p[1], cmd.paint);
        else c->drawSimpleText(cmd.text.data(), cmd.text.size(), SkTextEncoding::kUTF8,
                               cmd.p[0], cmd.p[1], cmd.font, cmd.paint);
        if (scaled) {
            c->restore();
        }
        break;
    }
    case CanvasCmd::kDrawImage:
        c->drawImageRect(cmd.img, cmd.src, cmd.dst, cmd.samp, &cmd.paint,
                         SkCanvas::kStrict_SrcRectConstraint);
        break;
    case CanvasCmd::kPutImageData: {
        // Canvas 2D spec: putImageData bypasses transforms, clipping regions,
        // globalAlpha, globalCompositeOperation, shadows, and filters.
        // SkCanvas::writePixels writes directly to the backing device, ignoring
        // both the active clip and matrix, without disturbing the save stack.
        SkPixmap pm;
        if (cmd.img && cmd.img->peekPixels(&pm)) {
            if (!cmd.src.isEmpty()) {
                SkPixmap sub;
                const SkIRect srcR = cmd.src.round();
                if (std::isfinite(cmd.dst.x()) && std::isfinite(cmd.dst.y()) &&
                    pm.extractSubset(&sub, srcR)) {
                    c->writePixels(sub.info(), sub.addr(), sub.rowBytes(),
                                   static_cast<int>(std::lround(cmd.dst.x())),
                                   static_cast<int>(std::lround(cmd.dst.y())));
                }
            } else if (std::isfinite(cmd.p[0]) && std::isfinite(cmd.p[1])) {
                c->writePixels(pm.info(), pm.addr(), pm.rowBytes(),
                               static_cast<int>(std::lround(cmd.p[0])),
                               static_cast<int>(std::lround(cmd.p[1])));
            }
            break;
        }
        [[fallthrough]];
    }
    case CanvasCmd::kAdoptImage:
        c->save();
        c->resetMatrix();
        if (!cmd.src.isEmpty()) {
            c->drawImageRect(cmd.img, cmd.src, cmd.dst, cmd.samp, &cmd.paint,
                             SkCanvas::kStrict_SrcRectConstraint);
        } else {
            c->drawImage(cmd.img, cmd.p[0], cmd.p[1], cmd.samp, &cmd.paint);
        }
        c->restore();
        break;
    case CanvasCmd::kSave:    c->save(); break;
    case CanvasCmd::kRestore:
        // Never below the drawing state's own level (see ensureSurface). A
        // surface recreated by a layout resize starts without the saves that
        // were open on the old one, so a later restore can find none.
        if (c->getSaveCount() > 2) c->restore();
        break;
    case CanvasCmd::kTranslate: c->translate(cmd.p[0], cmd.p[1]); break;
    case CanvasCmd::kRotate:    c->rotate(cmd.p[0]); break;
    case CanvasCmd::kScale:     c->scale(cmd.p[0], cmd.p[1]); break;
    case CanvasCmd::kSetTransform: {
        c->resetMatrix();
        SkMatrix m;
        m.setAll(cmd.p[0], cmd.p[2], cmd.p[4], cmd.p[1], cmd.p[3], cmd.p[5], 0, 0, 1);
        c->concat(m);
        break;
    }
    case CanvasCmd::kResetTransform:
        c->resetMatrix();
        break;
    case CanvasCmd::kConcatTransform: {
        SkMatrix m;
        m.setAll(cmd.p[0], cmd.p[2], cmd.p[4], cmd.p[1], cmd.p[3], cmd.p[5], 0, 0, 1);
        c->concat(m);
        break;
    }
    case CanvasCmd::kReset:
        // The recorded save()s and clip()s die with the state stack, and the
        // transform goes back to the identity: restoring to the SkCanvas's
        // base level drops every one of them, including a clip made outside
        // any save(), which lives on the level ensureSurface opened above the
        // base — reopened here for the next one.
        c->restoreToCount(1);
        c->save();
        c->clear(SK_ColorTRANSPARENT);
        break;
    }
}

void CanvasScene::replayThroughFilter(SkCanvas* c, CanvasCmd& cmd, const SkM44& ctm,
                                      const sk_sp<SkImageFilter>& filter) {
    // The layer is opened under the identity matrix so the filter's lengths
    // (a blur radius, a shadow or drop-shadow offset) are canvas pixels and not
    // scaled by the current transform; the draw itself then runs under the
    // transform it was recorded with. The layer paint carries globalAlpha and
    // the composite op, which the spec applies after the filter.
    c->save();
    c->resetMatrix();
    SkPaint layer;
    layer.setImageFilter(filter);
    layer.setAlphaf(cmd.layerAlpha);
    layer.setBlendMode(cmd.layerBlend);
    c->saveLayer(nullptr, &layer);
    c->setMatrix(ctm);
    replayOne(c, cmd);
    c->restore();
    c->restore();
}

void CanvasScene::replayCommands(SkCanvas* c, std::vector<CanvasCmd>& cmds) {
    for (auto& cmd : cmds) {
        if (!cmd.filter && !cmd.shadow) {
            replayOne(c, cmd);
            continue;
        }
        const SkM44 ctm = c->getLocalToDevice();
        // The spec's drawing model: the shadow (of the filtered image, when
        // there is a filter) is composited first, with globalAlpha and the
        // composite op of its own, and then the shape is, with the same two.
        if (cmd.shadow) replayThroughFilter(c, cmd, ctm, cmd.shadow);
        if (cmd.filter) {
            replayThroughFilter(c, cmd, ctm, cmd.filter);
        } else {
            // Shadow but no filter: the shape needs no layer, so globalAlpha
            // and the composite op go back onto its own paint — exactly the
            // paint an unshadowed draw would have carried.
            const SkPaint recorded = cmd.paint;
            cmd.paint.setAlphaf(recorded.getAlphaf() * cmd.layerAlpha);
            cmd.paint.setBlendMode(cmd.layerBlend);
            replayOne(c, cmd);
            cmd.paint = recorded;
        }
    }
}

void CanvasScene::readyUploads(std::vector<CanvasCmd>& cmds) {
    // A draw recorded before its texture was submitted (a bitmap drawn in the
    // frame it arrived, a replay that may not defer) waits for the rest of
    // the staging write and the copy, or runs an upload nothing has started
    // yet — never for the graphics ticket (render/gpu_image_upload.h). A
    // failed upload leaves the raster image.
    for (CanvasCmd& cmd : cmds)
        if (cmd.upload && !cmd.upload->ensureSubmitted()) cmd.upload.reset();
}

void CanvasScene::adoptUploads(std::vector<CanvasCmd>& cmds) {
    render::SkiaGpu* g = gpu();
    for (CanvasCmd& cmd : cmds) {
        if (!cmd.upload) continue;
        if (g) {
            if (sk_sp<SkImage> tex = cmd.upload->image(*g)) cmd.img = std::move(tex);
        }
        cmd.upload.reset();
    }
}

// An ImageBitmap shown through a bitmaprenderer (putImage after a reset) is
// adopted as it is rather than drawn: the canvas's own surface would be the
// bitmap's size (24 MP: 96 MB made and filled, 10-20 ms on an M2 Pro), only
// to hold a copy of a texture the compositor can sample in place.
bool CanvasScene::adoptsImage(const std::vector<CanvasCmd>& cmds) {
    if (cmds.empty() || cmds.back().type != CanvasCmd::kAdoptImage) return false;
    for (const CanvasCmd& cmd : cmds)
        if (cmd.type != CanvasCmd::kReset && cmd.type != CanvasCmd::kAdoptImage) return false;
    return true;
}

bool CanvasScene::adoptImage(std::vector<CanvasCmd>& cmds) {
    if (!adoptsImage(cmds)) return false;
    CanvasCmd& last = cmds.back();
    if (render::SkiaGpu* g = gpu(); g && last.upload) {
        if (sk_sp<SkImage> tex = last.upload->image(*g)) last.img = std::move(tex);
    }
    adopted_ = std::move(last.img);
    cmds.clear();
    surface_.reset();
    surfWidth_ = surfHeight_ = 0;
    unfinished_ = false;
    dirty_ = true;
    snapshotValid_ = false;
    snapshotPremulValid_ = false;
    snapshotImageValid_ = false;
    return adopted_ != nullptr;
}

void CanvasScene::releaseAdopted(const std::vector<CanvasCmd>& cmds, bool forceRaster, bool checkOrphaned) {
    if (!adopted_) return;
    sk_sp<SkImage> was = std::move(adopted_);
    // surface_ was the image drawn at the size it showed at (showAdopted).
    surface_.reset();
    surfWidth_ = surfHeight_ = 0;
    SkCanvas* c = skCanvas(forceRaster, checkOrphaned);
    if (c && (cmds.empty() || cmds.front().type != CanvasCmd::kReset)) {
        c->save();
        c->resetMatrix();
        SkPaint paint;
        paint.setBlendMode(SkBlendMode::kSrc);
        c->drawImage(was, 0, 0, SkSamplingOptions(), &paint);
        c->restore();
    }
}

void CanvasScene::showAdopted(float cssW, float cssH, bool fresh) {
    render::SkiaGpu* g = gpu();
    if (!adopted_ || !g) return;  // a CPU canvas composites the raster image itself
    const float scale = renderer_ ? renderer_->deviceScale() : 1.0f;
    auto fit = [scale](float css, int full) {
        if (css <= 0.0f) return full;
        return std::clamp(static_cast<int>(std::lround(css * scale)), 1, full);
    };
    const int w = fit(cssW, adopted_->width());
    const int h = fit(cssH, adopted_->height());
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (!fresh && surface_ && surfWidth_ == w && surfHeight_ == h) return;
    auto lock = g->lock();
    if (!surface_ || surfWidth_ != w || surfHeight_ != h) {
        surface_ = g->makeSurface(w, h);
        surfWidth_ = w;
        surfHeight_ = h;
        if (!fresh) ++contentGeneration_;
    }
    if (!surface_) return;
    SkCanvas* c = surface_.surface->getCanvas();
    SkPaint paint;
    paint.setBlendMode(SkBlendMode::kSrc);
    c->drawImageRect(adopted_, SkRect::MakeIWH(w, h), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear),
                     &paint);
    g->finish(surface_.surface.get());
}

void CanvasScene::flushStagedCommands() {
    std::vector<CanvasCmd> cmds;
    {
        std::lock_guard<std::recursive_mutex> sl(sceneMu_);
        if (stagedCommands_.empty()) return;
        std::swap(cmds, stagedCommands_);
    }

    readyUploads(cmds);
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    auto lock = lockGpu();
    const bool rasterOnly = stagedRasterOnly_.load(std::memory_order_acquire);
    if (adoptImage(cmds)) return;
    releaseAdopted(cmds, rasterOnly, false);
    adoptUploads(cmds);
    unfinished_ = surface_.isGpu();
    if (tryStreamingPutImageDataFastPath(surface_.surface.get(), cmds)) {
        dirty_ = true;
        snapshotValid_ = false;
        snapshotPremulValid_ = false;
        snapshotImageValid_ = false;
        return;
    }

    auto* c = skCanvas(rasterOnly, false);
    if (!c) return;

    replayCommands(c, cmds);
    dirty_ = true;
    snapshotValid_ = false;
    snapshotPremulValid_ = false;
    snapshotImageValid_ = false;
}

// ---------------------------------------------------------------------------
// Command buffer replay
// ---------------------------------------------------------------------------

void CanvasScene::flushCommands() {
    if (commands_.empty()) return;

    readyUploads(commands_);
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    auto lock = lockGpu();
    if (adoptImage(commands_)) return;
    releaseAdopted(commands_);
    adoptUploads(commands_);
    unfinished_ = surface_.isGpu();
    if (tryStreamingPutImageDataFastPath(surface_.surface.get(), commands_)) {
        commands_.clear();
        dirty_ = true;
        snapshotValid_ = false;
        snapshotPremulValid_ = false;
        snapshotImageValid_ = false;
        return;
    }

    auto* c = skCanvas();
    if (!c) { commands_.clear(); return; }

    replayCommands(c, commands_);
    commands_.clear();
    dirty_ = true;
    snapshotValid_ = false;
    snapshotPremulValid_ = false;
    snapshotImageValid_ = false;
}

// ---------------------------------------------------------------------------
// Compositing — bring the surface up to date for this frame
// ---------------------------------------------------------------------------

void CanvasScene::rasterize(bool mayDefer) {
    // The backing Element may have been freed since the scene was last
    // touched; backingElementAlive() checks the pointer's value without
    // dereferencing it. An element out of the document (removed, or never
    // put in: a sprite atlas) is still the page's canvas: its draws land in
    // its bitmap, which shows again when it is put back. Only where it is on
    // screen is unknown while it is out.
    bool orphaned = false;
    if (detachedCb_) {
        if (!backingElementAlive()) { onElementFinalized(); return; }
        orphaned = detachedCb_(detachedUd_);
    }

    // Query element layout position (display rect). Surface size comes from
    // queryLayoutWidth/Height so intrinsic canvas.width/height beats layout.
    float layoutX = 0, layoutY = 0, layoutW = 0, layoutH = 0;
    if (layoutCb_ && !orphaned) {
        layoutCb_(layoutUd_, layoutX, layoutY, layoutW, layoutH);
        screenX_ = layoutX;
        screenY_ = layoutY - viewportScrollY_;
    }

    int canvasW = queryLayoutWidth();
    int canvasH = queryLayoutHeight();
    if (canvasW <= 0 || canvasH <= 0) return;

    // A texture still being staged: show this canvas as it was for now
    // rather than wait in the frame (see the header).
    if (mayDefer) {
        const bool pending = std::any_of(commands_.begin(), commands_.end(), [](const CanvasCmd& cmd) {
            return cmd.upload && cmd.upload->state() != render::GpuImageUpload::State::Submitted &&
                   cmd.upload->state() != render::GpuImageUpload::State::Failed;
        });
        if (pending) {
            const double now = util::currentTimeMs();
            if (uploadDeferSinceMs_ == 0) uploadDeferSinceMs_ = now;
            if (now - uploadDeferSinceMs_ < kMaxUploadDeferMs) return;
        }
    }
    uploadDeferSinceMs_ = 0;

    // An adopted image needs no surface of the canvas's size, only one of
    // the size it shows at.
    if (adoptsImage(commands_) || (adopted_ && commands_.empty())) {
        const bool fresh = dirty_ || !commands_.empty();
        if (fresh) ++contentGeneration_;
        flushCommands();
        showAdopted(layoutW, layoutH, fresh);
        dirty_ = false;
        return;
    }
    // A canvas drawn while detached kept a raster surface; once attached to
    // the DOM for compositing, upgrade it to a GPU surface in-place.
    if (!orphaned && surface_ && !surface_.isGpu() && gpu() &&
        !(gpuRefused_ && surfWidth_ == canvasW && surfHeight_ == canvasH)) {
        std::lock_guard<std::recursive_mutex> sl(sceneMu_);
        auto lock = lockGpu();
        sk_sp<SkImage> prev = surface_.surface->makeImageSnapshot();
        preferRaster_ = false;
        surface_.reset();
        surfWidth_ = surfHeight_ = 0;
        ensureSurface(canvasW, canvasH);
        if (surface_ && prev) {
            SkCanvas* c = surface_.surface->getCanvas();
            SkPaint paint;
            paint.setBlendMode(SkBlendMode::kSrc);
            c->drawImage(prev, 0, 0, SkSamplingOptions(), &paint);
            unfinished_ = true;
            dirty_ = true;
        }
    }
    ensureSurface(canvasW, canvasH);

    if (dirty_ || !commands_.empty() || canvasW != rasterizedW_ || canvasH != rasterizedH_) ++contentGeneration_;
    rasterizedW_ = canvasW;
    rasterizedH_ = canvasH;
    flushCommands();
    dirty_ = false;

    // On the GPU, leave what was drawn (or read back) ready for the
    // compositor to sample.
    if (unfinished_) {
        if (render::SkiaGpu* g = gpu()) {
            std::lock_guard<std::recursive_mutex> sl(sceneMu_);
            auto lock = g->lock();
            g->finish(surface_.surface.get());
        }
        unfinished_ = false;
    }
}

} // namespace bro::canvas
