// CanvasScene's raster side: command replay onto the surface (GPU or CPU), and
// the per-frame rasterize the compositor calls. The recording API that fills the
// command buffer lives in canvas_scene.cpp and canvas_scene_state.cpp.

#include "canvas/canvas_scene.h"
#include "util/log.h"
#include "util/time.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <utility>

namespace bro::canvas {

namespace {

constexpr gfx::Sampling kNearest{gfx::Sampling::Filter::Nearest, false};

gfx::Matrix matrixOf(const float (&p)[6]) { return {p[0], p[1], p[2], p[3], p[4], p[5]}; }

gfx::Paint replacing() {
    gfx::Paint p;
    p.blend = gfx::Blend::Src;
    p.smooth = false;
    return p;
}

// Whether what is opaque may be less so after a draw mixed this way.
bool thins(gfx::Blend blend) {
    switch (blend) {
    case gfx::Blend::Clear: case gfx::Blend::Src: case gfx::Blend::SrcIn: case gfx::Blend::DstIn:
    case gfx::Blend::SrcOut: case gfx::Blend::DstOut: case gfx::Blend::DstATop: case gfx::Blend::Xor:
        return true;
    default:
        return false;
    }
}

}  // namespace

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

// ---------------------------------------------------------------------------
// Onto the surface
// ---------------------------------------------------------------------------

// What was drawn since the last time, onto the surface. canvas_ goes on with the
// transform, clip and saves it has.
void CanvasScene::drawList() {
    if (list_.empty()) return;
    if (surface_.isGpu()) gpu()->draw(list_, surface_.texture);
    else if (surface_) surface_.bitmap->draw(list_);
    list_.clear();
    canvas_->listCleared();
}

void CanvasScene::setOpaque() {
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (std::exchange(opaque_, true)) return;
    if (surface_) backWithBlack();
    changed();
}

void CanvasScene::backWithBlack() {
    drawList();
    gfx::DisplayList list;
    gfx::Canvas c(list, surfWidth_, surfHeight_, format_);
    gfx::Paint black;
    black.blend = gfx::Blend::DstOver;
    black.smooth = false;
    c.drawRect(gfx::Rect::xywh(0, 0, float(surfWidth_), float(surfHeight_)), black);
    if (surface_.isGpu()) gpu()->draw(list, surface_.texture);
    else surface_.bitmap->draw(list);
}

// putImageData's pixels replace the surface's: copied, not drawn, so they are
// the very bytes. A run of them goes in one submission, without those a later
// one covers whole: a buffer put over the same rectangle several times a frame
// is one copy.
void CanvasScene::writePuts() {
    if (puts_.empty()) return;
    constexpr size_t kMost = 64;   // compared each with each
    if (puts_.size() <= kMost) {
        for (size_t k = 0; k < puts_.size(); ++k)
            for (size_t j = k + 1; j < puts_.size(); ++j)
                if (puts_[j].to.contains(puts_[k].to)) { puts_[k].to = {}; break; }
        std::erase_if(puts_, [](const gfx::Gpu::Write& w) { return w.to.empty(); });
    }
    if (surface_.isGpu()) {
        gpu()->write(surface_.texture, puts_);
    } else if (surface_) {
        render::Bitmap& to = *surface_.bitmap;
        const size_t texel = format_.bytes();
        for (const gfx::Gpu::Write& w : puts_)
            for (int y = 0; y < w.to.height(); ++y)
                std::memcpy(to.data() + size_t(w.to.top + y) * to.stride() + size_t(w.to.left) * texel,
                            w.rgba + size_t(y) * w.stride, size_t(w.to.width()) * texel);
    }
    puts_.clear();
}

void CanvasScene::put(const CanvasCmd& cmd) {
    const gfx::ImageRef& img = cmd.img;
    if (!img || !std::isfinite(cmd.p[0]) || !std::isfinite(cmd.p[1])) return;
    // (Put before the context said what the canvas is in: drawn, for its colours.)
    if (img->format() != format_) {
        canvas_->save();
        canvas_->setMatrix({});
        canvas_->drawImage(img, cmd.p[0], cmd.p[1], replacing());
        canvas_->restore();
        return;
    }
    const uint8_t* const from = format_.wide ? reinterpret_cast<const uint8_t*>(img->halves()) : img->pixels();
    if (!from) return;
    const int64_t dx = std::llround(cmd.p[0]), dy = std::llround(cmd.p[1]);
    constexpr int64_t kFar = 1 << 29;
    if (std::abs(dx) > kFar || std::abs(dy) > kFar) return;
    const gfx::IRect to = gfx::IRect::xywh(int(dx), int(dy), img->width(), img->height()).intersect({0, 0, surface_.width(), surface_.height()});
    if (to.empty()) return;
    drawList();
    const size_t texel = format_.bytes(), stride = size_t(img->width()) * texel;
    puts_.push_back({from + size_t(to.top - int(dy)) * stride + size_t(to.left - int(dx)) * texel, stride, to});
}

// A picture that is only on the GPU (a snapshot of another canvas), for a
// surface in memory.
gfx::ImageRef CanvasScene::drawable(const gfx::ImageRef& img) const {
    if (!img || surface_.isGpu() || img->halves() || img->pixels() || !img->texture()) return img;
    const int w = img->width(), h = img->height();
    if (img->format().wide) {
        auto own = std::make_shared<render::Bitmap>(w, h, true);
        const gfx::HalfPixels to = own->halves();
        if (!gpu() || !gpu()->readHalves(*img->texture(), to.at, to.rgba, to.stride)) return nullptr;
        return gfx::Image::wide(to.rgba, w, h, img->format().space, std::move(own));
    }
    std::vector<uint8_t> rgba(size_t(w) * size_t(h) * 4);
    if (!gpu() || !gpu()->read(*img->texture(), {0, 0, w, h}, rgba.data(), size_t(w) * 4)) return nullptr;
    return gfx::Image::copy(rgba.data(), w, h, size_t(w) * 4, true, img->format().space);
}

void CanvasScene::replayOne(CanvasCmd& cmd) {
    gfx::Canvas& c = *canvas_;
    if (!surface_.isGpu() && cmd.paint.shader && cmd.paint.shader->image) {
        const gfx::ImageRef img = drawable(cmd.paint.shader->image);
        if (img != cmd.paint.shader->image) {
            auto own = std::make_shared<gfx::Shader>(*cmd.paint.shader);
            own->image = img;
            cmd.paint.shader = std::move(own);
        }
    }
    switch (cmd.type) {
    case CanvasCmd::kFillRect:
    case CanvasCmd::kStrokeRect:
        c.drawRect(gfx::Rect::xywh(cmd.p[0], cmd.p[1], cmd.p[2], cmd.p[3]).sorted(), cmd.paint);
        break;
    case CanvasCmd::kClearRect: {
        gfx::Paint clear;   // to black where the canvas is opaque
        clear.blend = opaque_ ? gfx::Blend::Src : gfx::Blend::Clear;
        clear.smooth = false;
        c.drawRect(gfx::Rect::xywh(cmd.p[0], cmd.p[1], cmd.p[2], cmd.p[3]).sorted(), clear);
        break;
    }
    case CanvasCmd::kStrokePath:
    case CanvasCmd::kFillPath:
        c.drawPath(cmd.path, cmd.paint);
        break;
    case CanvasCmd::kClipPath:
        c.clipPath(cmd.path);
        break;
    case CanvasCmd::kFillText:
    case CanvasCmd::kStrokeText: {
        const bool scaled = cmd.p[2] > 0.0f && cmd.p[2] < 1.0f;
        if (scaled) {
            c.save();
            c.translate(cmd.p[3], 0.0f);
            c.scale(cmd.p[2], 1.0f);
        }
        // Shaped at record time; this thread only replays glyphs.
        render::drawTextBlob(c, *cmd.blob, cmd.p[0], cmd.p[1], cmd.paint);
        if (scaled) c.restore();
        break;
    }
    case CanvasCmd::kDrawImage:
        c.drawImage(drawable(cmd.img), cmd.src, cmd.dst, cmd.samp, cmd.paint, /*within=*/true);
        break;
    case CanvasCmd::kPutImageData:
        // Past the transform, the clip, globalAlpha, the composite operation,
        // shadows and filters, as the spec has it.
        put(cmd);
        break;
    case CanvasCmd::kAdoptImage:
        c.save();
        c.setMatrix({});
        c.drawImage(drawable(cmd.img), 0, 0, replacing());
        c.restore();
        break;
    case CanvasCmd::kDrawVector: {
        const int count = c.saveCount();
        if (cmd.paint.color.a < 1.0f || cmd.paint.blend != gfx::Blend::SrcOver) {
            gfx::Layer layer;
            layer.alpha = cmd.paint.color.a;
            layer.blend = cmd.paint.blend;
            c.saveLayer(layer);
        } else {
            c.save();
        }
        (*cmd.vector)(c);
        c.restoreToCount(count);
        break;
    }
    case CanvasCmd::kSave:    c.save(); break;
    case CanvasCmd::kRestore:
        // Never below the drawing state's own level (see startCanvas). A
        // surface recreated by a layout resize starts without the saves that
        // were open on the old one, so a later restore can find none.
        if (c.saveCount() > 2) c.restore();
        break;
    case CanvasCmd::kTranslate: c.translate(cmd.p[0], cmd.p[1]); break;
    case CanvasCmd::kRotate:    c.concat(gfx::Matrix::rotate(cmd.p[0])); break;
    case CanvasCmd::kScale:     c.scale(cmd.p[0], cmd.p[1]); break;
    case CanvasCmd::kSetTransform:    c.setMatrix(matrixOf(cmd.p)); break;
    case CanvasCmd::kResetTransform:  c.setMatrix({}); break;
    case CanvasCmd::kConcatTransform: c.concat(matrixOf(cmd.p)); break;
    case CanvasCmd::kReset:
        // The recorded save()s and clip()s die with the state stack, and the
        // transform goes back to the identity: restoring to the canvas's base
        // drops every one of them, including a clip made outside any save(),
        // which lives on the level startCanvas opened above the base, reopened
        // here for the next one.
        c.restoreToCount(1);
        c.save();
        c.clear({0, 0, 0, opaque_ ? 1.0f : 0.0f});
        break;
    }
}

void CanvasScene::replayDraw(CanvasCmd& cmd) {
    gfx::Canvas& c = *canvas_;
    const gfx::Matrix& m = c.matrix();
    // Over all of the canvas there is nothing outside the shape.
    const auto covers = [&](const gfx::Rect& r) {
        return m.keepsRects() && m.map(r.sorted()).contains(gfx::Rect::of({0, 0, surfWidth_, surfHeight_}));
    };
    bool layered = false;
    switch (cmd.type) {
    case CanvasCmd::kFillRect:
        layered = cmd.paint.stroke || !covers(gfx::Rect::xywh(cmd.p[0], cmd.p[1], cmd.p[2], cmd.p[3]));
        break;
    case CanvasCmd::kDrawImage: layered = !covers(cmd.dst); break;
    case CanvasCmd::kStrokeRect: case CanvasCmd::kStrokePath: case CanvasCmd::kFillPath:
    case CanvasCmd::kFillText: case CanvasCmd::kStrokeText:
        layered = true;
        break;
    default: break;
    }
    if (!layered || !gfx::erases(cmd.paint.blend)) return replayOne(cmd);
    // These operators change what is outside the shape too, all over the clip,
    // which a layer put back with them does.
    gfx::Layer layer;
    layer.blend = std::exchange(cmd.paint.blend, gfx::Blend::SrcOver);
    c.saveLayer(layer);
    replayOne(cmd);
    c.restore();
    cmd.paint.blend = layer.blend;
}

void CanvasScene::replayThroughFilter(CanvasCmd& cmd, const gfx::FilterRef& filter) {
    // The layer is opened under the identity matrix so the filter's lengths
    // (a blur radius, a shadow or drop-shadow offset) are canvas pixels and not
    // scaled by the current transform; the draw itself then runs under the
    // transform it was recorded with. The layer carries globalAlpha and the
    // composite op, which the spec applies after the filter.
    gfx::Canvas& c = *canvas_;
    const gfx::Matrix drawn = c.matrix();
    c.save();
    c.setMatrix({});
    gfx::Layer layer;
    layer.alpha = cmd.layerAlpha;
    layer.blend = cmd.layerBlend;
    layer.filter = filter;
    c.saveLayer(layer);
    c.setMatrix(drawn);
    replayOne(cmd);
    c.restore();
    c.restore();
}

void CanvasScene::replayCommands(std::vector<CanvasCmd>& cmds) {
    for (CanvasCmd& cmd : cmds) {
        if (!cmd.filter && !cmd.shadow) {
            replayDraw(cmd);
        } else {
            // The spec's drawing model: the shadow (of the filtered image, when
            // there is a filter) is composited first, with globalAlpha and the
            // composite op of its own, and then the shape is, with the same two.
            if (cmd.shadow) replayThroughFilter(cmd, cmd.shadow);
            if (cmd.filter) {
                replayThroughFilter(cmd, cmd.filter);
            } else {
                // Shadow but no filter: the shape needs no layer, so globalAlpha
                // and the composite op go back onto its own paint, exactly the
                // paint an unshadowed draw would have carried.
                const gfx::Paint was = cmd.paint;
                cmd.paint.color.a *= cmd.layerAlpha;
                cmd.paint.blend = cmd.layerBlend;
                replayDraw(cmd);
                cmd.paint = was;
            }
        }
        // Pixels put before this was drawn go first.
        if (!list_.empty()) writePuts();
        // (A transform or a clip has no blend of its own: SrcOver.)
        const bool thinned =
            opaque_ && (thins(cmd.paint.blend) || ((cmd.filter || cmd.shadow) && thins(cmd.layerBlend)));
        keep(std::move(cmd));
        if (thinned) {
            writePuts();
            backWithBlack();
            forgetKept(false);
        }
    }
    writePuts();
    drawList();
}

void CanvasScene::forgetKept(bool whole) {
    kept_.clear();
    keptImages_.clear();
    keptPixels_ = 0;
    keptWhole_ = whole;
}

void CanvasScene::keep(CanvasCmd&& cmd) {
    constexpr size_t kMostCommands = 1 << 14;
    constexpr uint64_t kMostPixels = 1 << 23;
    const bool clears = cmd.type == CanvasCmd::kClearRect;
    if (cmd.type == CanvasCmd::kReset) {
        clipped_ = false;
        forgetKept(true);
        return;
    }
    // One made inside a save goes with its restore.
    if (cmd.type == CanvasCmd::kClipPath && canvas_->saveCount() == 2) clipped_ = true;
    if (cmd.type == CanvasCmd::kPutImageData || cmd.type == CanvasCmd::kAdoptImage || cmd.type == CanvasCmd::kDrawVector) {
        forgetKept(false);
        return;
    }
    const gfx::Paint& paint = cmd.paint;
    if (clears || (cmd.type == CanvasCmd::kFillRect && !paint.shader && !paint.stroke && paint.color.a >= 1.0f &&
                   (paint.blend == gfx::Blend::SrcOver || paint.blend == gfx::Blend::Src) && !cmd.filter && !cmd.shadow)) {
        // Over all of it, with no save or clip open, what was there is gone.
        const gfx::IRect all{0, 0, surfWidth_, surfHeight_};
        const gfx::Matrix& m = canvas_->matrix();
        if (canvas_->saveCount() == 2 && !clipped_ && m.keepsRects() &&
            m.map(gfx::Rect::xywh(cmd.p[0], cmd.p[1], cmd.p[2], cmd.p[3]).sorted()).contains(gfx::Rect::of(all))) {
            forgetKept(true);
            CanvasCmd at;
            at.type = CanvasCmd::kSetTransform;
            at.p[0] = m.a, at.p[1] = m.b, at.p[2] = m.c, at.p[3] = m.d, at.p[4] = m.e, at.p[5] = m.f;
            kept_.push_back(std::move(at));
        } else if (clears) {
            forgetKept(false);
        }
        if (clears) return;
    }
    if (!keptWhole_) return;
    for (const gfx::ImageRef& img : {cmd.img, paint.shader ? paint.shader->image : gfx::ImageRef()})
        if (img && keptImages_.insert(img->id()).second) keptPixels_ += uint64_t(img->width()) * uint64_t(img->height());
    if (kept_.size() >= kMostCommands || keptPixels_ > kMostPixels) forgetKept(false);
    else kept_.push_back(std::move(cmd));
}

std::optional<CanvasScene::Drawing> CanvasScene::drawing() {
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (adopted_ || !surface_ || !keptWhole_) return std::nullopt;
    Drawing d{surfWidth_, surfHeight_, kept_};
    if (opaque_) {   // what it starts from
        CanvasCmd black;
        black.type = CanvasCmd::kFillRect;
        black.p[2] = float(surfWidth_), black.p[3] = float(surfHeight_);
        d.commands.insert(d.commands.begin(), std::move(black));
    }
    return d;
}

// ---------------------------------------------------------------------------
// Adopted images
// ---------------------------------------------------------------------------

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
    adopted_ = std::move(cmds.back().img);
    adoptedUpload_ = std::move(cmds.back().upload);
    cmds.clear();
    dropSurface();
    changed();
    return adopted_ != nullptr;
}

void CanvasScene::releaseAdopted(const std::vector<CanvasCmd>& cmds, bool forceRaster, bool checkOrphaned) {
    if (!adopted_) return;
    const gfx::ImageRef was = std::exchange(adopted_, nullptr);
    adoptedUpload_.reset();
    // surface_ was the image drawn at the size it showed at (showAdopted).
    dropSurface();
    if (prepareCanvas(forceRaster, checkOrphaned) && (cmds.empty() || cmds.front().type != CanvasCmd::kReset)) {
        canvas_->drawImage(drawable(was), 0, 0, replacing());
        drawList();
        forgetKept(false);
    }
}

void CanvasScene::showAdopted(float cssW, float cssH, bool fresh) {
    if (!adopted_ || !gpu()) return;  // a CPU canvas composites the image itself
    const float scale = renderer_ ? renderer_->deviceScale() : 1.0f;
    auto fit = [scale](float css, int full) {
        if (css <= 0.0f) return full;
        return std::clamp(static_cast<int>(std::lround(css * scale)), 1, full);
    };
    const int w = fit(cssW, adopted_->width());
    const int h = fit(cssH, adopted_->height());
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (!fresh && surface_ && surfWidth_ == w && surfHeight_ == h) return;
    if (!surface_ || surfWidth_ != w || surfHeight_ != h) {
        surface_ = render::LayerSurface::make(gpu(), w, h);
        surfWidth_ = w;
        surfHeight_ = h;
        if (!fresh) ++contentGeneration_;
    }
    if (!surface_) return;
    gfx::DisplayList list;
    gfx::Canvas c(list, w, h);
    c.drawImage(adopted_, {0, 0, float(adopted_->width()), float(adopted_->height())}, {0, 0, float(w), float(h)},
                {gfx::Sampling::Filter::Linear, true}, replacing());
    gpu()->draw(list, surface_.texture);
}

// ---------------------------------------------------------------------------
// Command buffer replay
// ---------------------------------------------------------------------------

void CanvasScene::replay(std::vector<CanvasCmd>& cmds, bool forceRaster, bool checkOrphaned) {
    std::lock_guard<std::recursive_mutex> sl(sceneMu_);
    if (adoptImage(cmds)) return;
    releaseAdopted(cmds, forceRaster, checkOrphaned);
    if (prepareCanvas(forceRaster, checkOrphaned)) {
        replayCommands(cmds);
        changed();
    }
    cmds.clear();
}

void CanvasScene::flushStagedCommands() {
    std::vector<CanvasCmd> cmds;
    {
        std::lock_guard<std::recursive_mutex> sl(sceneMu_);
        if (stagedCommands_.empty()) return;
        std::swap(cmds, stagedCommands_);
    }
    replay(cmds, stagedRasterOnly_.load(std::memory_order_acquire), false);
}

void CanvasScene::flushCommands() {
    if (!commands_.empty()) replay(commands_, false, true);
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

    // A texture still being uploaded: show this canvas as it was for now
    // rather than wait in the frame (see the header).
    if (mayDefer) {
        const bool pending = std::any_of(commands_.begin(), commands_.end(),
                                         [](const CanvasCmd& cmd) { return cmd.upload && !cmd.upload->settled(); });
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
    // A canvas drawn while detached kept its surface in memory; once attached
    // to the DOM for compositing, it goes on from there on the GPU.
    if (!orphaned && surface_ && !surface_.isGpu() && gpu() &&
        !(gpuRefused_ && surfWidth_ == canvasW && surfHeight_ == canvasH)) {
        std::lock_guard<std::recursive_mutex> sl(sceneMu_);
        preferRaster_ = false;
        if (surfWidth_ == canvasW && surfHeight_ == canvasH) {
            render::LayerSurface there = render::LayerSurface::make(gpu(), canvasW, canvasH, format_.wide);
            if (there) {
                const gfx::Gpu::Write all{surface_.bitmap->data(), surface_.bitmap->stride(), {0, 0, canvasW, canvasH}};
                gpu()->write(there.texture, {&all, 1});
                surface_ = std::move(there);
                dirty_ = true;
            } else {
                gpuRefused_ = true;
            }
        }
    }
    ensureSurface(canvasW, canvasH);

    const bool redrawn = dirty_ || !commands_.empty() || canvasW != rasterizedW_ || canvasH != rasterizedH_;
    if (redrawn) ++contentGeneration_;
    rasterizedW_ = canvasW;
    rasterizedH_ = canvasH;
    flushCommands();
    if (redrawn || !shown_) show();
    dirty_ = false;
}

} // namespace bro::canvas
