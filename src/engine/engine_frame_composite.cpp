// Frame composition: a frame's layers as one PresentFrame — GPU images (3D
// scenes, WebGL canvases, every HTML, canvas and iframe layer) the presenter
// draws in place, and the CPU composite of any CPU-drawn layers between them
// — and its presentation: windowed through the VulkanPresenter, headless as
// pixels for a capture.

#include "engine/engine.h"
#include "gfx/gpu.h"
#include "gfx/canvas.h"
#include "engine/engine_impl.h"
#include "engine/app_runtime.h"
#include "engine/frame_composite.h"
#include "engine/frame_presenter.h"
#include "engine/frame_trace.h"
#include "engine/remote_view_host.h"
#include "engine/terminal_layers.h"
#include "engine/window_host.h"

#include "canvas/canvas_scene.h"
#include "dom/element.h"
#include "platform/window.h"
#include "render/kernel_canvas.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "render/vulkan_presenter.h"
#include "util/log.h"
#include "util/boot_trace.h"
#include "webgl/webgl2_context.h"
#include "webgpu/gpu/canvas_context.h"

#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"
#include "compositor/wayland_compositor.h"

#ifdef __linux__
#include "render/vulkan_dmabuf_importer.h"
#include "render/kms_direct_presenter.h"
#endif


#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <variant>

namespace bro::engine {

namespace {

// Where a layer lands in the composite (device px), and its clip.
struct LayerPlacement {
    float sx = 1.0f, sy = 1.0f, oy = 0.0f;

    gfx::Rect dst(const render::LayerQuad& q) const {
        return gfx::Rect::xywh(q.x * sx, (q.y + oy) * sy, q.w * sx, q.h * sy);
    }
    // The layer's clip, when it has one.
    bool clip(const render::LayerQuad& q, gfx::Rect& out) const {
        if (!q.clipped()) return false;
        out = gfx::Rect::xywh(q.clipX * sx, (q.clipY + oy) * sy, q.clipW * sx, q.clipH * sy);
        return true;
    }
    // The rounded corners that cut it, in device px.
    render::RoundedClip round(render::RoundedClip r) const {
        r.x *= sx, r.y = (r.y + oy) * sy, r.w *= sx, r.h *= sy;
        for (float& v : r.rx) v *= sx;
        for (float& v : r.ry) v *= sy;
        return r;
    }
    void clipRounds(gfx::Canvas* canvas, const render::LayerQuad& q) const {
        for (int i = 0; i < q.roundCount; ++i) {
            const render::RoundedClip r = round(q.rounds[i]);
            canvas->clipRRect(gfx::RRect::make(gfx::Rect::xywh(r.x, r.y, r.w, r.h), {{r.rx[0], r.ry[0]}, {r.rx[1], r.ry[1]},
                                                                                   {r.rx[2], r.ry[2]}, {r.rx[3], r.ry[3]}}));
        }
    }
    void draw(gfx::Canvas* canvas, const gfx::ImageRef& img, const render::LayerQuad& q) const {
        if (!img) return;
        canvas->save();
        gfx::Rect c;
        if (clip(q, c)) canvas->clipRect(c, true);
        clipRounds(canvas, q);
        gfx::Paint paint;
        paint.color.a = q.alpha;
        canvas->drawImage(img, gfx::Rect::xywh(0, 0, float(img->width()), float(img->height())), dst(q),
                          {gfx::Sampling::Filter::Linear, false}, paint);
        canvas->restore();
    }
};

template <class... Fs>
struct Overloaded : Fs... {
    using Fs::operator()...;
};
template <class... Fs>
Overloaded(Fs...) -> Overloaded<Fs...>;

// Which client frames a frame samples: each surface's frame sequence, which
// a new buffer (or a commit that changed what it shows) advances.
uint64_t clientFramesKey(const std::vector<compositor::LeasedSurfaceFrame>& leased) {
    uint64_t k = leased.size();
    for (const auto& lf : leased) {
        k = k * 0x100000001b3ull ^ lf.surfaceId;
#if BRO_HAVE_WAYLAND_SERVER
        k = k * 0x100000001b3ull ^ lf.frame.sequence;
        k = k * 0x100000001b3ull ^ lf.frame.image_id;
#endif
    }
    return k;
}

} // namespace

// Start the next GPU frame: waits for the frame slot about to be reused (not
// the device) and runs the destructors deferred until it finished.
void Engine::Impl::beginGpuFrame() {
    if (vulkanContext_) vulkanContext_->frames().beginFrame();
#ifdef __linux__
    // Client buffers the compositor has retired: their imports go (deferred
    // past the frames that sampled them), or each one a client ever showed
    // would stay in VRAM, and in every submission's buffer list.
    if (drmCtx_ && drmCtx_->compositor && vulkanPresenter_ && vulkanPresenter_->dmabufImporter())
        for (uint64_t id : drmCtx_->compositor->takeRetiredImages())
            vulkanPresenter_->dmabufImporter()->releaseBuffer(id);
#endif
}

// Size this frame's composite; forget last frame's layers. The CPU segments
// are made and cleared only once a CPU layer is drawn into them: a frame of
// GPU layers alone has none.
void Engine::Impl::beginFrameComposite() {
    if (gpu_) gpu_->collect();
    const int fbW = deviceScale_.drawableW > 0 ? deviceScale_.drawableW : viewportWidth_;
    const int fbH = deviceScale_.drawableH > 0 ? deviceScale_.drawableH : viewportHeight_;
    composite_->begin(fbW, fbH, transparentFrames());
    remote_.frameViews.clear();
    if (framePresenter_) composite_->addKey(framePresenter_->generation());
}

void Engine::Impl::compositeLayers(const std::vector<UILayer>& layers, int offsetY) {
    FrameComposite& fc = *composite_;
    if (layers.empty() || fc.width() <= 0 || fc.height() <= 0) return;

    LayerPlacement at;
    at.sx = fc.scaleX(viewportWidth_);
    at.sy = fc.scaleY(viewportHeight_);
    at.oy = static_cast<float>(offsetY);

    // A clip rounds out to whole pixels, or with `nearestClip` to the pixels
    // whose centres it holds, as a clip that is not smoothed does (a scroll
    // layer's: the scroller's clip, which clips what it paints in place so).
    auto clipOf = [&](const render::LayerQuad& quad, bool nearestClip, gfx::IRect& out) {
        gfx::Rect clip;
        if (!at.clip(quad, clip)) return false;
        // An edge at 280.5 keeps pixel 279, not 280.
        auto centre = [](float v) { return static_cast<int>(std::ceil(v - 0.5f)); };
        out = nearestClip ? gfx::IRect{centre(clip.left), centre(clip.top), centre(clip.right), centre(clip.bottom)}
                          : clip.roundOut();
        return true;
    };
    // A GPU layer's image goes to the presenter, placed and clipped where the
    // layer sits; the CPU layers after it composite into the next segment.
    auto place = [&](VkImage image, VkImageLayout layout, uint32_t w, uint32_t h, const gfx::Rect& dst,
                     const render::LayerQuad* quad, bool nearestClip = false) -> render::PresentImage& {
        gfx::IRect r;
        render::PresentImage& out =
            fc.place(image, layout, w, h, dst, quad && clipOf(*quad, nearestClip, r) ? &r : nullptr);
        if (quad) {
            for (int i = 0; i < quad->roundCount; ++i) out.rounds[i] = at.round(quad->rounds[i]);
            out.roundCount = quad->roundCount;
        }
        return out;
    };
    // A 3D scene's or WebGL canvas's image, sampled where it is. One never
    // drawn into (UNDEFINED) has nothing to show.
    auto placeLayerImage = [&](const render::LayerImage& img, const render::LayerQuad& q) {
        if (!img || img.layout == VK_IMAGE_LAYOUT_UNDEFINED) return;
        render::PresentImage& out = place(img.image, img.layout, img.width, img.height, at.dst(q), &q);
        out.view = img.view;
        out.pq = img.pq;
        out.alpha = q.alpha;
        fc.addKey(img.pq);
    };
    // A surface: a texture is sampled where it is and kept alive until the
    // frame has been submitted, pixels in memory go into the segment.
    auto placeSurface = [&](const render::LayerSurface& s, const gfx::Rect& dst, const render::LayerQuad* quad,
                            bool nearestClip = false, float alpha = 1.0f) {
        if (!s) return;
        if (quad) alpha *= quad->alpha;
        if (s.bitmap) {
            fc.markVolatile();
            gfx::Canvas* canvas = fc.segmentCanvas();
            if (!canvas) return;
            canvas->save();
            if (gfx::IRect r; quad && clipOf(*quad, nearestClip, r)) canvas->clipRect(gfx::Rect::of(r), false);
            if (quad) at.clipRounds(canvas, *quad);
            gfx::Paint paint;
            paint.color.a = alpha;
            canvas->drawImage(gfx::Image::wrap(s.bitmap->data(), s.width(), s.height(), true, s.bitmap),
                              gfx::Rect::xywh(0, 0, float(s.width()), float(s.height())), dst,
                              {gfx::Sampling::Filter::Linear, false}, paint);
            canvas->restore();
            return;
        }
        const gfx::TextureRef& image = s.texture;
        render::PresentImage& out = place(image->image(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                          uint32_t(image->width()), uint32_t(image->height()), dst, quad, nearestClip);
        out.view = image->view();
        if (alpha < 1.0f) {
            out.alpha = alpha;
            fc.addKey(std::bit_cast<uint32_t>(alpha));
        }
        fc.keepAlive(image);
    };

    for (const auto& layer : layers) {
        const render::LayerQuad& quad = layer.quad;
        if (quad.alpha < 1.0f) fc.addKey(std::bit_cast<uint32_t>(quad.alpha));
        for (int i = 0; i < quad.roundCount; ++i) {
            const render::RoundedClip& r = quad.rounds[i];
            for (float f : {r.x, r.y, r.w, r.h}) fc.addKey(std::bit_cast<uint32_t>(f));
            for (float f : r.rx) fc.addKey(std::bit_cast<uint32_t>(f));
            for (float f : r.ry) fc.addKey(std::bit_cast<uint32_t>(f));
        }
        std::visit(Overloaded{
            [&](const HtmlLayer& html) {
                // Content space, 1:1 in device px, below the inset; a placed
                // promoted element scaled and moved there, at its opacity.
                if (!html.image) return;
                const render::LayerPlacement& p = html.place;
                const float w = static_cast<float>(html.image.width()), h = static_cast<float>(html.image.height());
                // (Its ancestors' clips, the compositor's.)
                render::LayerQuad clip;
                clip.clipX = p.clipX, clip.clipY = p.clipY, clip.clipW = p.clipW, clip.clipH = p.clipH;
                placeSurface(
                    html.image,
                    gfx::Rect::xywh(html.originX * p.sx + p.tx * at.sx, (at.oy + p.ty) * at.sy + html.originY * p.sy,
                                     w * p.sx, h * p.sy),
                    clip.clipped() ? &clip : nullptr, false, p.alpha);
            },
            [&](const ShmClientLayer& src) {
                if (!src.image) return;
                fc.addKey(src.key);
                for (float f : {quad.x, quad.y, quad.w, quad.h}) fc.addKey(std::bit_cast<uint32_t>(f));
                if (gfx::Canvas* canvas = fc.segmentCanvas()) at.draw(canvas, src.image, quad);
            },
            [&](const render::ScrollLayerSource& src) {
                // A scroller's content: its window's picture where the
                // scroll puts it (the quad is the content origin at scroll
                // 0), under the scroller's clip.
                const ScrollLayerSet* set = scrollLayerSet(src.pass);
                ScrollLayerSet::Shown s;
                if (!set || !set->shown(src.elementId, s)) return;
                fc.addKey(s.generation);
                fc.addKey(static_cast<uint64_t>(std::bit_cast<uint32_t>(s.scrollX)) << 32 |
                            std::bit_cast<uint32_t>(s.scrollY));
                if (src.part == render::ScrollLayerSource::ThumbV || src.part == render::ScrollLayerSource::ThumbH) {
                    // A thumb, where the scroll puts it along its bar (on a
                    // whole device pixel, as Scrollbar::snapThumb puts one
                    // painted in place), at its phase across it.
                    const int a = src.part == render::ScrollLayerSource::ThumbV ? 0 : 1;
                    const ScrollLayerSet::ThumbShown& t = s.thumbs[a];
                    const float scroll = a == 0 ? s.scrollY : s.scrollX;
                    const float along = (a == 0 ? quad.y : quad.x) +
                                        (t.range.any() ? (scroll - t.range.min) / t.range.length() * t.thumbRange : 0.0f);
                    auto thumbDst = [&](int w, int h) {
                        return a == 0 ? gfx::Rect::xywh(std::round(quad.x * at.sx - t.phase),
                                                         std::round(along * at.sy) + std::round(at.oy * at.sy),
                                                         float(w), float(h))
                                      : gfx::Rect::xywh(std::round(along * at.sx),
                                                         std::round((quad.y + at.oy) * at.sy - t.phase), float(w),
                                                         float(h));
                    };
                    placeSurface(t.picture, thumbDst(t.picture.width(), t.picture.height()), nullptr);
                    return;
                }
                // The content, or a piece: a run of its positioned
                // descendants, where the stacking-context walk painted them.
                const size_t part = src.part == render::ScrollLayerSource::Piece ? size_t(src.piece) + 1 : 0;
                if (part >= s.parts.size()) return;
                const render::LayerSurface& pic = s.parts[part];
                // Pixel for pixel: the surface holds the window rastered at
                // the sub-pixel phase where the scroll puts its corner, so it
                // lands a whole device pixel left of and above that. Its clip
                // is aliased, as painting in place clips.
                auto dstFor = [&](int w, int h) {
                    return gfx::Rect::xywh(
                        std::round((quad.x + s.winX - s.scrollX) * at.sx - s.phaseX),
                        std::round((quad.y + at.oy + s.winY - s.scrollY) * at.sy - s.phaseY), float(w), float(h));
                };
                placeSurface(pic, dstFor(pic.width(), pic.height()), &quad, true);
            },
            [&](const render::IframeLayerSource& src) {
                IframeDoc* d = iframes_->byId(src.docId);
                if (!d) return;
                fc.addKey(d->published.generation());
                placeSurface(d->published.surface(), at.dst(quad), &quad);
            },
            [&](const render::TerminalLayerSource& src) {
                const PublishedFrame* p = terminalLayers_ ? terminalLayers_->published(src.layerId) : nullptr;
                if (!p) return;
                fc.addKey(p->generation());
                // Pixel for pixel at a whole device-pixel origin, so the
                // glyphs stay as crisp as they were rasterized.
                auto dstFor = [&](int w, int h) {
                    const gfx::Rect d = at.dst(quad);
                    return gfx::Rect::xywh(std::round(d.left), std::round(d.top), float(w), float(h));
                };
                const render::LayerSurface shown = p->surface();
                placeSurface(shown, dstFor(shown.width(), shown.height()), &quad);
            },
            [&](const render::RemoteViewLayerSource& src) {
                // A remote screen, letterboxed inside the content box (its
                // aspect kept, centred), sampled where the decoder put it.
                if (!remote_.host) return;
                uint64_t serial = 0;
                const render::LayerImage img = remote_.host->layerImage(src.viewId, serial);
                fc.addKey(src.viewId);
                fc.addKey(serial);
                if (!img || img.layout == VK_IMAGE_LAYOUT_UNDEFINED || img.width == 0 || img.height == 0) return;
                const float s = std::min(quad.w / float(img.width), quad.h / float(img.height));
                render::LayerQuad fit = quad;
                fit.w = float(img.width) * s;
                fit.h = float(img.height) * s;
                fit.x = quad.x + (quad.w - fit.w) * 0.5f;
                fit.y = quad.y + (quad.h - fit.h) * 0.5f;
                placeLayerImage(img, fit);
                remote_.frameViews.push_back(src.viewId);
            },
            [&](const render::CanvasLayerSource& src) {
                canvas::CanvasScene* cs = canvasScenes_.byId(src.sceneId);
                if (!cs) return;
                fc.addKey(cs->contentGeneration());
                if (cs->surface().texture) placeSurface(cs->surface(), at.dst(quad), &quad);
                else if (const gfx::ImageRef img = cs->displayImage())  // in memory
                    if (gfx::Canvas* canvas = fc.segmentCanvas()) at.draw(canvas, img, quad);
            },
            [&](const render::SceneLayerSource& src) {
                fc.addKey(src.elementId);
                for (auto& sg : sceneGraphs_) {
                    if (!sg.graph || sg.elementId != src.elementId) continue;
                    // Rendered every frame, its picture new only while
                    // something in it changes.
                    fc.addKey(sg.graph->pictureGeneration());
                    if (sg.graph->renderer().hasMeshContent())
                        placeLayerImage(sg.graph->renderer().outputImage(), quad);
                    // Its screen HtmlNodes over it, far first, each on a whole
                    // device pixel at its raster's own size, inside the scene's box.
                    render::LayerQuad box = quad;
                    box.clipX = quad.x, box.clipY = quad.y, box.clipW = quad.w, box.clipH = quad.h;
                    if (quad.clipped()) {
                        const float l = std::max(quad.x, quad.clipX), t = std::max(quad.y, quad.clipY);
                        const float r = std::min(quad.x + quad.w, quad.clipX + quad.clipW);
                        const float b = std::min(quad.y + quad.h, quad.clipY + quad.clipH);
                        box.clipX = l, box.clipY = t, box.clipW = std::max(0.0f, r - l), box.clipH = std::max(0.0f, b - t);
                    }
                    for (const scene::SceneGraph::ScreenHtml& s : sg.graph->screenHtml()) {
                        if (!s.image) continue;
                        const gfx::Rect dst = gfx::Rect::xywh(std::round((quad.x + s.x) * at.sx),
                                                            std::round((quad.y + at.oy + s.y) * at.sy),
                                                            float(s.image->width()), float(s.image->height()));
                        placeSurface({s.image, nullptr}, dst, &box, false, s.alpha);
                    }
                    return;
                }
            },
            [&](const render::WebGLLayerSource& src) {
                fc.markVolatile();  // its drawing buffer is redrawn in place
                // The canvas's front holds a finished frame before the
                // presenter's submission samples it (queue order does the
                // rest): this one, or in the live loop the one before.
                if (webgl::WebGL2RenderingContext* ctx = gpuCanvases_->webglFor(src.elementId))
                    placeLayerImage(ctx->frameEnd(gpuCanvases_->framesMayLag()), quad);
            },
            [&](const render::KernelCanvasLayerSource& src) {
                if (render::KernelCanvas* canvas = gpuCanvases_->kernelFor(src.elementId)) {
                    // The copies its presents recorded go before the
                    // presenter's submission samples the image.
                    if (vulkanContext_) vulkanContext_->compute().flush();
                    fc.addKey(canvas->generation());
                    placeLayerImage(canvas->image(), quad);
                }
            },
            [&](const render::WebGPULayerSource& src) {
                // The frame's drawing ends here: its texture expires, and is
                // what the canvas shows until another is finished.
                if (webgpu::GPUCanvasContext* ctx = gpuCanvases_->webgpuFor(src.elementId)) {
                    const render::LayerImage img = ctx->frameEnd();
                    fc.addKey(ctx->generation());
                    placeLayerImage(img, quad);
                }
            },
            [&](const render::DmabufLayerSource& src) {
#ifdef __linux__
                if (!vulkanPresenter_ || !vulkanPresenter_->dmabufImporter()) return;
                static uint64_t s_dmabufFrameCounter = 0;
                ++s_dmabufFrameCounter;
                auto* buf = vulkanPresenter_->dmabufImporter()->getOrImport(src, s_dmabufFrameCounter);
                if (!buf || buf->image == VK_NULL_HANDLE) return;
                // Placed like any other image; whether the frame can be shown
                // as this buffer alone is decided once the frame is complete
                // (presentDirectScanout: nothing may be drawn over it).
                const gfx::Rect dst = at.dst(quad);
                place(buf->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, buf->width, buf->height, dst, &quad).view = buf->view;
                fc.markDirectCandidate(src);
#else
                (void)src;
#endif
            },
            [&](const render::ClientWindowsLayerSource& src) {
                if (!drmCtx_ || !drmCtx_->compositor) return;
                drmCtx_->clientLayersComposited = true;
                // The run this break names, from the pass that recorded it.
                std::span<const render::ClientWindowRef> run;
                if (const auto* refs = drmCtx_->frames.list(src.list)) {
                    const size_t first = std::min<size_t>(src.first, refs->size());
                    const size_t count = std::min<size_t>(src.count, refs->size() - first);
                    run = std::span<const render::ClientWindowRef>(refs->data() + first, count);
                }
                std::vector<engine::UILayer> clientLayers;
                auto leased = drmCtx_->compositor->acquireClientLayers(run, src.parts, clientLayers);
                fc.addKey(clientFramesKey(leased));
                if (!clientLayers.empty()) compositeLayers(clientLayers);
                drmCtx_->leasedFrames.insert(drmCtx_->leasedFrames.end(), std::make_move_iterator(leased.begin()),
                                             std::make_move_iterator(leased.end()));
            },
        }, layer.content);
    }
}

// The client windows of a frame whose paint pass had no client-window break
// (an app that is not a shell, a compile frame): all of them, on top.
void Engine::Impl::compositeRemainingClientWindows() {
    if (!drmCtx_ || !drmCtx_->compositor || drmCtx_->clientLayersComposited) return;
    drmCtx_->clientLayersComposited = true;
    std::vector<engine::UILayer> clientLayers;
    auto leased = drmCtx_->compositor->acquireClientLayers(clientLayers);
    composite_->addKey(clientFramesKey(leased));
    if (!clientLayers.empty()) compositeLayers(clientLayers);
    drmCtx_->leasedFrames.insert(drmCtx_->leasedFrames.end(), std::make_move_iterator(leased.begin()),
                                 std::make_move_iterator(leased.end()));
}

// Leased client frames go back once the frame that sampled them is done.
void Engine::Impl::releaseClientWindowFrames() {
    if (!drmCtx_ || !drmCtx_->compositor || drmCtx_->leasedFrames.empty()) return;
    // A present returns once its flip is committed; the flip landing is when
    // these client frames reach the screen, so they wait for it
    // (drmFlipLanded). Without a flip in flight (a failed commit) they go
    // back now, with frame callbacks only.
#ifdef __linux__
    if (auto* kms = vulkanPresenter_ ? vulkanPresenter_->kmsDirectPresenter() : nullptr) {
        if (kms->flipPending()) {
            auto& held = drmCtx_->flipLeases;
            held.insert(held.end(), std::make_move_iterator(drmCtx_->leasedFrames.begin()),
                        std::make_move_iterator(drmCtx_->leasedFrames.end()));
            drmCtx_->leasedFrames.clear();
            return;
        }
    }
#endif
    drmCtx_->compositor->releaseClientLayers(drmCtx_->leasedFrames, nullptr);
    drmCtx_->leasedFrames.clear();
}

// A frame that is one client buffer covering the screen, with nothing drawn
// over it (no shell bar or pill, no software cursor: anything drawn after the
// buffer lands in the segment above it), is flipped to as that buffer: no
// composite, no GPU work, and the client's frame reaches the screen without a
// copy. Its framebuffer stays alive while it is on screen (the presenter
// keeps it), and its lease until the next flip has replaced it
// (drmFlipLanded). What is under it does not show.
bool Engine::Impl::presentDirectScanout() {
#ifdef __linux__
    const FrameComposite& fc = *composite_;
    if (displayMode_ != DisplayMode::Drm || !drmCtx_ || fc.directBlocker() < 0) return false;
    auto* kms = vulkanPresenter_ ? vulkanPresenter_->kmsDirectPresenter() : nullptr;
    if (!kms) return false;
    uint8_t& miss = trace_.frameTrace->current().scanoutMiss;
    // 1: something GPU-drawn above it; 2: something drawn on the CPU above it.
    if (const int blocker = fc.directBlocker(); blocker > 0) return miss = static_cast<uint8_t>(blocker), false;
    if (static_cast<uint32_t>(fc.width()) != kms->width() || static_cast<uint32_t>(fc.height()) != kms->height())
        return miss = 3, false;
    if (!kms->canDirectScanout(fc.directSource(), fc.directQuad(), kms->width(), kms->height())) return miss = 4, false;
    if (!kms->directScanout(fc.directSource())) return miss = 5, false;
    drmCtx_->flipIsDirect = true;
    return true;
#else
    return false;
#endif
}

bool Engine::Impl::holdUnchangedFrame() {
    if (!composite_->unchanged()) return false;
    // Flash reduction still letting the frame's light up: presented again,
    // it comes up to what was drawn (held, it would stay dimmed).
    if (vulkanPresenter_ && vulkanPresenter_->flashSettling()) return false;
    if (displayMode_ == DisplayMode::Drm) {
#ifdef __linux__
        auto* kms = vulkanPresenter_ ? vulkanPresenter_->kmsDirectPresenter() : nullptr;
        if (!kms) return false;
        // The pointer moved over a picture that did not change: the cursor
        // plane alone, at the next vblank.
        if (kms->cursorChanged()) {
            if (!kms->presentCursorOnly()) return false;
            if (drmCtx_) drmCtx_->flipFrame = trace_.frameNumber;
            trace_.frameTrace->current().presented = 3;
        }
#else
        return false;
#endif
    } else if (!windowedPipeline() || (!window_ && !headless_.pipeline)) {
        return false;
    } else if (headless_.pipeline || !window_->holdFrame()) {
        // The window system cannot pace a loop that presents nothing
        // itself: hold only when nothing is about to change, and let the
        // loop wait for work (engine_idle.cpp). Otherwise the present keeps
        // the beat, as before.
        if (!windowIdle()) return false;
        headless_.idleHeld = true;
    }
    composite_->drop();
    engine_.releaseHeapOnHeldFrame();
    heldFrame_ = trace_.frameNumber;
    if (headless_.pipeline) ++headless_.pipelineRun.held;
    return true;
}

void Engine::presentNextFrame() {
    impl_->composite_->invalidatePresented();
}

bool Engine::Impl::presentCurrentFrame(bool mayHold) {
    if (mayHold && holdUnchangedFrame()) {
        util::bootPresent("held");  // the window shows the last frame, unchanged
        return false;
    }
    FrameComposite& fc = *composite_;
    if (vulkanPresenter_ && !fc.unchanged()) vulkanPresenter_->flashOwe();
    fc.invalidatePresented();
    if (presentDirectScanout()) {
        fc.drop();
        noteFramePresented();
        if (drmCtx_) drmCtx_->flipFrame = trace_.frameNumber;
        trace_.frameTrace->current().presented = 2;  // scanned out directly; its flip fills in the vblank
        fc.notePresented(mayHold);
        return true;
    }
    const render::PresentFrame frame = fc.describe();
    updatePresentComfort();
    bool presented = false;
    if (vulkanPresenter_ && !vulkanPresenter_->isHeadless()) {
        if (!vulkanPresenter_->present(frame)) {
            LOG_ERROR("Engine: presenting the frame failed");
        } else {
            noteFramePresented();  // the first one logs the launch's time to it
            util::bootPresent(presentWhat_);
            if (drmCtx_) drmCtx_->flipFrame = trace_.frameNumber;  // a KMS flip landing later belongs to this frame
            presented = true;
            if (remote_.host && !remote_.frameViews.empty())
                remote_.host->presented(remote_.frameViews.data(), remote_.frameViews.size());
        }
        fc.releaseSubmitted();
    } else if (headless_.pipeline) {
        // Headless frames of the windowed pipeline present to the offscreen
        // target, paced as a 60 Hz FIFO swapchain would pace them.
        presented = presentHeadlessPipelineFrame(frame);
    }
    // Only a frame presented by the path that may hold its repeats keys
    // them: a compile or panel frame in between always re-presents.
    fc.notePresented(presented && mayHold);
    // The frame's GPU work is all submitted: the refinement held for the
    // gap before the next frame starts after it (VulkanCompute::
    // beginBackground).
    // (Not from inside a frame, whose own work is still to be submitted.)
    if (vulkanContext_ && !nestedPresent_) vulkanContext_->compute().releaseBackground();
    return presented;
}

// Headless capture of the composited frame as RGBA8. A frame that is only the
// CPU composite is read straight from it; one with GPU layers is composited by
// the presenter and read back, in one submission and one wait.
std::vector<uint8_t> Engine::Impl::readCompositedFrame(uint64_t* held) {
    headless_.pipelinePresentedLast = false;  // the presenter's readback (or the CPU frame) is this capture now
    FrameComposite& fc = *composite_;
    const bool cpuOnly = !fc.hasImages();
    if (cpuOnly) fc.segmentCanvas();  // a frame nothing was drawn into is black
    const render::PresentFrame frame = fc.describe();
    updatePresentComfort();
    if (!cpuOnly && vulkanPresenter_ && vulkanPresenter_->isHeadless()) {
        std::vector<uint8_t> pixels;
        uint32_t w = 0, h = 0;
        if (held) {
            // Submitted, read later (takeHeldCapture): nothing waits here.
            const bool presented = vulkanPresenter_->present(frame);
            fc.releaseSubmitted();
            if (presented) *held = vulkanPresenter_->holdReadback();
            if (*held) return {};
            LOG_ERROR("Engine: GPU frame composite failed");
            return {};
        }
        const bool ok = vulkanPresenter_->present(frame) && vulkanPresenter_->readbackPixels(pixels, w, h);
        fc.releaseSubmitted();
        if (ok) {
            if (transparentFrames()) unpremultiplyRgba(pixels);
            return pixels;
        }
        LOG_ERROR("Engine: GPU frame composite/readback failed");
        return {};
    }
    auto pixels = fc.basePixels();
    if (transparentFrames()) unpremultiplyRgba(pixels);
    return pixels;
}

// A transparent window's frame is premultiplied, as the desktop composites
// it; a capture (screenshot's PNG, frameImage's ImageData, getPixel) is
// straight alpha, as those formats are.
void Engine::Impl::unpremultiplyRgba(std::vector<uint8_t>& rgba) {
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
        const uint32_t a = rgba[i + 3];
        if (a == 255 || a == 0) continue;
        for (size_t c = 0; c < 3; ++c)
            rgba[i + c] = static_cast<uint8_t>(std::min<uint32_t>(255, (rgba[i + c] * 255u + a / 2) / a));
    }
}

bool Engine::capturePresentsRequested() {
    // Agent control reads back only while it needs to (a screenshot turns
    // capture on for one present, a recording for its length), so serving
    // the control socket costs no frame a readback.
    const char* v = std::getenv("BRO_CAPTURE_PRESENTS");
    return v && std::strcmp(v, "1") == 0;
}

std::vector<uint8_t> Engine::headlessPresentedPixels() {
    if (impl_->displayMode_ != DisplayMode::Headless) return {};
    // A capture since (frameImage, a screenshot) composited a frame of its own.
    if (!impl_->headless_.pipelinePresentedLast) return {};
    if (impl_->vulkanPresenter_ && impl_->vulkanPresenter_->isHeadless()) {
        std::vector<uint8_t> pixels;
        uint32_t w = 0, h = 0;
        if (!impl_->vulkanPresenter_->readbackPixels(pixels, w, h)) return {};
        if (impl_->transparentFrames()) impl_->unpremultiplyRgba(pixels);
        return pixels;
    }
    // Composited on the CPU: the frame is the bottom segment.
    auto pixels = impl_->composite_->basePixels();
    if (impl_->transparentFrames()) impl_->unpremultiplyRgba(pixels);
    return pixels;
}

std::vector<uint8_t> Engine::presentedPixels(uint64_t hostId, int& outW, int& outH) {
    outW = outH = 0;
    render::VulkanPresenter* presenter = nullptr;
    if (hostId == 0) {
        presenter = impl_->vulkanPresenter_.get();
    } else if (WindowHost* h = impl_->windowHosts_->byId(hostId)) {
        presenter = h->presenter.get();
    }
    if (!presenter || presenter->isHeadless()) return {};
    std::vector<uint8_t> pixels;
    uint32_t w = 0, h = 0;
    if (!presenter->readbackPixels(pixels, w, h)) return {};
    outW = static_cast<int>(w);
    outH = static_cast<int>(h);
    return pixels;
}

} // namespace bro::engine
