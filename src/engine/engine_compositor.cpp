#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/inspector.h"
#include "engine/replaced_elements.h"
#include "engine/frame_presenter.h"
#include "engine/sub_document.h"
#include "engine/terminal_layers.h"
#include "engine/inspector_highlight.h"
#include "engine/overflow.h"
#include "engine/title_tooltip.h"

#include "canvas/canvas_scene.h"
#include "dom/document.h"
#include "dom/element.h"
#include "layout/box.h"
#include "layout/draw_traversal.h"
#include "layout/element_ref_adapter.h"
#include "layout/skia_text_metrics.h"
#include "platform/window.h"
#include "render/command_buffer.h"
#include "render/command_replayer.h"
#include "render/recording_renderer.h"
#include "render/pixel_convert.h"
#include "render/skia_backend.h"
#include "webgl/webgl2_context.h"

#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"

#include <include/core/SkCanvas.h>
#include <include/core/SkData.h>
#include <include/core/SkImage.h>
#include <include/core/SkPaint.h>
#include <include/core/SkRect.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <thread>
#include <utility>

namespace bro::engine {

void Engine::Impl::recordAppLayers(render::CommandBuffer& outBuffer,
                             int vpW, int vpH,
                             int insetTop, int insetRight, int insetBottom,
                             float scrollY,
                             const std::unordered_set<dom::Element*>* promotedSet,
                             bool promotedOnly, ScrollLayerSet* scrollLayers) {
    if (!recordingRenderer_ || !drawTraversal_) return;
    // Scroll layers for this pass (with the paint cache: off, a pass is the
    // plain whole record a test compares against). Every layer the pass does
    // not record again is dropped at its end.
    if (scrollLayers && !layout::DrawTraversal::paintCacheEnabled()) scrollLayers = nullptr;
    if (scrollLayers) scrollLayers->beginPass();
    drawTraversal_->setScrollLayerHost(scrollLayers);
    // Overflow clips on whole device pixels of the app's surfaces.
    drawTraversal_->setSnapScale(deviceScale_.render);

    int contentW = vpW - insetRight;
    int contentH = vpH - insetTop - insetBottom;

    // Compositor-layer paint mode. promotedSet==nullptr → the default single
    // pass (All). Base pass skips promoted subtrees (leaving holes the on-top
    // promoted layer fills); promoted pass paints ONLY those subtrees. Reset to
    // All at the end so system-panel recording and any other caller is
    // unaffected.
    using PaintMode = layout::DrawTraversal::PaintMode;
    drawTraversal_->setPromotedElements(promotedSet);
    drawTraversal_->setPaintMode(
        !promotedSet ? PaintMode::All
                     : (promotedOnly ? PaintMode::PromotedOnly
                                     : PaintMode::BaseSkipPromoted));

    outBuffer.clear();
    recordingRenderer_->setBuffer(&outBuffer);

    // A layer break records Cmd_LayerBreak; the replayer's handler splits
    // the HTML surfaces around it.
    drawTraversal_->setLayerBreakCallback([this](const layout::DrawTraversal::LayerBreak& lb) {
        recordingRenderer_->recordLayerBreak(lb.source, lb.quad);
    });
    drawTraversal_->setTerminalLayers(!promotedOnly);
    // A shell host's client windows go where its desktop level ends,
    // interleaved with the frames it draws for them (window_frames.h).
    const bool hasCompositor = engine_.isShellApp() && drmCtx_ && drmCtx_->compositor;
    const bool clientWindows = !promotedOnly && hasCompositor;
    drawTraversal_->setShellClientWindowsLayer(clientWindows);
    std::vector<layout::DrawTraversal::ClientWindowSlot> clientSlots;
    if (clientWindows) {
        clientSlots = drmCtx_->frames.slots();
        uint32_t listId = 0;
        auto& refs = drmCtx_->frames.beginList(listId);
        drawTraversal_->setClientWindows(&clientSlots, &refs, listId);
    }

    // Everything below records in *content space*: the app layer surfaces are
    // content-sized (contentW × contentH) and origin-based; the engine-reserved
    // inset is applied exactly once, by the compositor, which places these
    // layers at (0, insetTop). The traversal root offset is therefore just the
    // document scroll, and lastDrawPos_ / overlay anchors / layer-break quads
    // all land in content space automatically.
    if (document_ && document_->documentElement()) {
        drawTraversal_->setBasePath(document_->basePath());
        auto walk = [&] {
            drawTraversal_->draw(document_->documentElement(),
                                 0, -scrollY,
                                 contentW, contentH, /*viewportTop=*/0);
        };
        // The element scrollbars are the base's, each where its scroller is in the paint order.
        if (promotedOnly) walk();
        else drawWithElementScrollbars(*drawTraversal_, recordingRenderer_.get(), document_->documentElement(),
                                       0.0f, -scrollY, deviceScale_.render, scrollLayers, recordingRenderer_.get(), walk);

        // Selection / inspector / overlay are base-only chrome —
        // they belong to the cached base, never the on-top promoted layer.
        if (!promotedOnly) {
            drawSelectionHighlight(recordingRenderer_.get(), -scrollY);

            if (inspector_->visible()) {
                dom::Element* highlight = inspector_->highlighted();
                if (highlight) {
                    drawInspectorHighlight(recordingRenderer_.get(), highlight, scrollY,
                                           /*insetLeft=*/0, /*insetTop=*/0,
                                           contentW, contentH);
                }
            }
        }
    }

    if (!promotedOnly) {
        overlayMgr_->drawIfContext(OverlayContext::App, recordingRenderer_.get());
        titleTooltip_->draw(recordingRenderer_.get(), static_cast<float>(contentW), static_cast<float>(contentH));

        if (document_) {
            float vh = static_cast<float>(contentH);
            auto& vs = viewportScrollbar_.style();
            auto m = viewportScrollbar_.layout(
                static_cast<float>(contentW) - vs.width - vs.margin,
                0.0f, vh, userScrollHeight(), vh, scrollY);
            // The viewport scrollbar belongs to the root element, whose
            // color-scheme (and scrollbar-color) themes it.
            auto* rootEl = document_->documentElement();
            viewportScrollbar_.draw(recordingRenderer_.get(), m,
                rootEl ? Scrollbar::colorsFor(rootEl->computedStyle(),
                             document_->mediaContext().colorScheme == "dark")
                       : Scrollbar::schemeColors(
                             document_->mediaContext().colorScheme == "dark"));
        }
    }

    drawTraversal_->setLayerBreakCallback(nullptr);
    drawTraversal_->setTerminalLayers(false);
    drawTraversal_->setShellClientWindowsLayer(false);
    drawTraversal_->setClientWindows(nullptr, nullptr, 0);
    recordingRenderer_->setBuffer(nullptr);
    // Restore default paint mode so subsequent recorders (system panels, the
    // next full pass) aren't affected.
    drawTraversal_->setPaintMode(PaintMode::All);
    drawTraversal_->setPromotedElements(nullptr);
    drawTraversal_->setScrollLayerHost(nullptr);
    drawTraversal_->setSnapScale(0.0f);
    if (scrollLayers) scrollLayers->endPass();
}

bool Engine::Impl::absorbLayerScroll(dom::Element* e, float scrollLeft, float scrollTop) {
    if (!e || !document_ || e->document() != document_.get() || !raster_.baseValid ||
        !layout::DrawTraversal::paintCacheEnabled())
        return false;
    // What the base paints where a scroll inside it puts it: a selection
    // highlight or caret, the inspector's highlight, an overlay.
    const auto& sel = input_.selectionSnapshot;
    if (!sel.rects.empty() || sel.hasCaret || !sel.compUnderlines.empty()) return false;
    if (inspector_->visible() || overlayMgr_->hasActive()) return false;
    bool rasterDue = false;
    if (!raster_.baseScrollLayers.scrollTo(e, scrollLeft, scrollTop, deviceScale_.render, &rasterDue)) return false;
    if (rasterDue) uiDirty_ = true;  // a raster pass, no record: the layer at its new phase
    return true;
}

namespace {

// The UILayer for an HTML layer surface: its GPU image.
UILayer htmlLayerOf(const render::LayerSurface& s) {
    HtmlLayer html;
    html.image = s.image;
    UILayer layer;
    layer.content = std::move(html);
    return layer;
}

} // namespace

render::Damage Engine::Impl::recordDamage(const render::CommandBuffer& older,
                                    const render::CommandBuffer& newer) const {
    if (!layout::DrawTraversal::paintCacheEnabled()) {
        render::Damage all;
        all.setFull();
        return all;
    }
    return render::diffDamage(older, newer);
}

void Engine::Impl::replayAppLayers(render::SkiaRenderer* renderer,
                             const render::CommandBuffer& buffer,
                             std::vector<render::SkiaRenderer::LayerSurface>& pool,
                             int& poolW, int& poolH,
                             int surfW, int surfH,
                             std::vector<UILayer>& outLayers,
                             const render::CommandBuffer* promotedBuffer,
                             HtmlPoolState* held, uint64_t baseGen, float scale,
                             const render::DamageHistory* history) {
    if (!renderer) return;

    // surfW/surfH are the *content* dimensions (viewport minus engine-reserved
    // insets) — app layer surfaces are content-sized. The pool compare below
    // must use these dims so a menu show/hide (contentH change) reallocates.
    if (poolW != surfW || poolH != surfH) {
        pool.clear();
        poolW = surfW;
        poolH = surfH;
        if (held) held->baseGen = 0;
    }
    if (pool.empty()) {
        pool.push_back(renderer->createLayerSurface(surfW, surfH));
        if (held) held->baseGen = 0;  // fresh surfaces hold nothing yet
    }

    int htmlLayerIdx = 0;
    sk_sp<SkSurface> origSurface = sk_ref_sp(renderer->surface());

    // What of the base this pool copy has to draw again. Its surfaces are
    // drawn only here, so when it holds an earlier recording at this scale,
    // only what changed since (render/damage.h) is cleared and replayed, and
    // when it holds this one, nothing: its HTML layers stand and only the
    // promoted layer above them is drawn again.
    render::Damage damage;
    damage.setFull();
    if (held && held->baseGen != 0 && held->scale == scale &&
        held->htmlLayerIdx < static_cast<int>(pool.size())) {
        if (held->baseGen == baseGen) damage = render::Damage{};
        else if (!history || !history->since(held->baseGen, baseGen, damage)) damage.setFull();
    }
    if (damage.full && held) raster_.pageWholeHistory.fetch_add(1, std::memory_order_relaxed);
    // Clamp a CSS-scaled rect to [0, surfW] x [0, surfH] BEFORE 16px grid alignment and
    // outset so huge/saturated float coordinates never trigger signed int32 overflow.
    auto clampAlignToGrid = [&](const SkRect& devRect, int outsetPx, SkIRect& outRect) -> bool {
        if (!std::isfinite(devRect.fLeft) || !std::isfinite(devRect.fTop) ||
            !std::isfinite(devRect.fRight) || !std::isfinite(devRect.fBottom)) {
            return false;
        }
        const double l = std::floor(static_cast<double>(devRect.fLeft)) - outsetPx;
        const double t = std::floor(static_cast<double>(devRect.fTop)) - outsetPx;
        const double r = std::ceil(static_cast<double>(devRect.fRight)) + outsetPx;
        const double b = std::ceil(static_cast<double>(devRect.fBottom)) + outsetPx;
        if (r <= 0.0 || b <= 0.0 || l >= static_cast<double>(surfW) || t >= static_cast<double>(surfH)) {
            outRect = SkIRect::MakeEmpty();
            return true;
        }
        const int64_t cl = std::clamp<int64_t>(static_cast<int64_t>(std::max<double>(0.0, l)), 0, surfW);
        const int64_t ct = std::clamp<int64_t>(static_cast<int64_t>(std::max<double>(0.0, t)), 0, surfH);
        const int64_t cr = std::clamp<int64_t>(static_cast<int64_t>(std::min<double>(static_cast<double>(surfW), r)), 0, surfW);
        const int64_t cb = std::clamp<int64_t>(static_cast<int64_t>(std::min<double>(static_cast<double>(surfH), b)), 0, surfH);
        constexpr int64_t kGrid = 16;
        const int64_t gl = cl & ~(kGrid - 1);
        const int64_t gt = ct & ~(kGrid - 1);
        const int64_t gr = std::min<int64_t>(surfW, (cr + kGrid - 1) & ~(kGrid - 1));
        const int64_t gb = std::min<int64_t>(surfH, (cb + kGrid - 1) & ~(kGrid - 1));
        if (gr <= gl || gb <= gt) {
            outRect = SkIRect::MakeEmpty();
            return true;
        }
        outRect = SkIRect::MakeLTRB(static_cast<int>(gl), static_cast<int>(gt),
                                    static_cast<int>(gr), static_cast<int>(gb));
        return true;
    };

    SkIRect clip = SkIRect::MakeEmpty();
    if (!damage.full && !damage.empty) {
        const SkRect devClip = SkRect::MakeLTRB(damage.x0 * scale, damage.y0 * scale,
                                                damage.x1 * scale, damage.y1 * scale);
        if (!clampAlignToGrid(devClip, 0, clip)) damage.setFull();
        else if (clip.isEmpty()) damage = render::Damage{};
    }
    // What a partial pass draws: the damage and everything that reaches it,
    // whole, with the clips it is under that are not rects (render::
    // coveringBounds), on the same 16 px grid. Drawn into a scratch that
    // size, nothing that touches the damage is cut by the scratch's edge
    // (the CPU antialiases a cut path otherwise), nor a rounded clip over
    // it (Ganesh draws under one by what cuts it), and the scratch sits a
    // multiple of 16 device px from the pool's corner (a gradient's dither
    // and the GPU's 2x2-quad derivatives line up). What cannot be bounded,
    // or most of the surface, is a whole pass.
    SkIRect area = clip;
    if (!damage.full && !damage.empty) {
        const SkRect cssClip = SkRect::MakeLTRB(clip.fLeft / scale, clip.fTop / scale, clip.fRight / scale,
                                                clip.fBottom / scale);
        SkRect cover;
        if (!render::coveringBounds(buffer, cssClip, cover)) {
            damage.setFull();
            raster_.pageWholeCover.fetch_add(1, std::memory_order_relaxed);
        } else {
            const SkRect devCover = SkRect::MakeLTRB(cover.fLeft * scale, cover.fTop * scale,
                                                     cover.fRight * scale, cover.fBottom * scale);
            if (!clampAlignToGrid(devCover, 2, area)) {
                damage.setFull();
                raster_.pageWholeCover.fetch_add(1, std::memory_order_relaxed);
            } else {
                area.join(clip);
                if (area.isEmpty() ||
                    static_cast<int64_t>(area.width()) * area.height() * 10 >
                        static_cast<int64_t>(surfW) * surfH * 6) {
                    damage.setFull();
                    raster_.pageWholeArea.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    }
    if (!damage.full && damage.empty) {
        outLayers = held->layers;
        htmlLayerIdx = held->htmlLayerIdx;
        held->baseGen = baseGen;
    } else {
    // A partial pass draws each HTML surface's area (above) into a scratch
    // surface of its own, then puts the damage rect back into the pool's
    // surface pixel for pixel. Drawn under a clip in place, the pixels along
    // the clip's edge came out antialiased differently from a whole pass
    // and stayed so, kept by every pass after.
    const bool partialPass = !damage.full;
    if (held) held->baseGen = 0;
    bool structureChanged = false;  // a surface new to the pool: the pass has to be whole
    auto enterHtml = [&](int k) {
        if (!partialPass) {
            renderer->switchSurface(pool[k].surface);
            return;
        }
        // The pool surface's own size, drawn under a clip to the area: its
        // device places, and the device it rasters against (the GPU maps
        // positions through the target's size), are exactly the pool's.
        auto& temps = held->scratch;
        if (static_cast<int>(temps.size()) <= k) temps.resize(k + 1);
        auto& t = temps[k];
        if (!t.surface || t.surface->width() != surfW || t.surface->height() != surfH)
            t = renderer->createLayerSurface(surfW, surfH);
        renderer->switchSurface(t.surface, &area);
    };
    auto leaveHtml = [&](int k) {
        if (!partialPass) return;
        renderer->putSurfaceRect(held->scratch[k].surface, {0, 0}, pool[k].surface, clip);
    };
    enterHtml(0);

    render::CommandReplayer replayer(renderer);
    // An HTML layer above a break that nothing drew into is left out: it
    // would composite as a transparent surface, and a frame that is one
    // client window with nothing over it can then be shown as that window's
    // buffer alone (direct scanout).
    uint64_t drawsAtSwitch = 0;
    // A scroll layer's thumbs split the page like any layer: they are
    // recorded where their scroller's bars are in the paint order, so what
    // paints over the scroller (a popup) is over its thumb too.
    replayer.setLayerBreakHandler([&](const render::LayerSource& source, const render::LayerQuad& quad) {
        int prevIdx = htmlLayerIdx;
        htmlLayerIdx++;
        // A partial pass splits at the same breaks as the recording its pool
        // holds (damage is whole wherever the breaks differ): a surface new
        // to the pool means this one did not, and is drawn again whole.
        while (htmlLayerIdx >= static_cast<int>(pool.size())) {
            pool.push_back(renderer->createLayerSurface(surfW, surfH));
            if (partialPass) structureChanged = true;
        }
        leaveHtml(prevIdx);
        enterHtml(htmlLayerIdx);

        if (prevIdx == 0 || replayer.draws() != drawsAtSwitch) outLayers.push_back(htmlLayerOf(pool[prevIdx]));
        drawsAtSwitch = replayer.draws();
        outLayers.push_back(UILayer::of(source, quad));
    });

    replayer.replay(buffer);
    leaveHtml(htmlLayerIdx);

    // Capture the trailing HTML layer.
    renderer->switchSurface(origSurface);
    if (structureChanged) {
        // Not what a partial pass may do: the whole pass, from scratch.
        outLayers.clear();
        held->baseGen = 0;
        held->scale = 0.0f;
        replayAppLayers(renderer, buffer, pool, poolW, poolH, surfW, surfH, outLayers, promotedBuffer, held,
                        baseGen, scale, nullptr);
        return;
    }
    if (partialPass) raster_.pagePartialRasters.fetch_add(1, std::memory_order_relaxed);
    if (partialPass && ScrollLayerSet::verifyPartial()) {
        // A check for tests (setScrollLayerVerify): the same recording whole,
        // split at the same breaks, beside the pool; every pixel the same.
        std::vector<render::SkiaRenderer::LayerSurface> whole;
        whole.push_back(renderer->createLayerSurface(surfW, surfH));
        renderer->switchSurface(whole[0].surface);
        render::CommandReplayer wr(renderer);
        wr.setLayerBreakHandler([&](const render::LayerSource&, const render::LayerQuad&) {
            whole.push_back(renderer->createLayerSurface(surfW, surfH));
            renderer->switchSurface(whole.back().surface);
        });
        wr.replay(buffer);
        renderer->switchSurface(origSurface);
        const SkImageInfo info = SkImageInfo::MakeN32Premul(surfW, surfH);
        std::vector<uint32_t> a(static_cast<size_t>(surfW) * surfH), b(a.size());
        render::SkiaGpu::Lock lock = renderer->skiaGpu() ? renderer->skiaGpu()->lock() : render::SkiaGpu::Lock{};
        for (size_t k = 0; k < whole.size() && k <= static_cast<size_t>(htmlLayerIdx); ++k) {
            if (!whole[k].surface || !pool[k].surface) continue;
            if (!pool[k].surface->readPixels(info, a.data(), surfW * 4, 0, 0) ||
                !whole[k].surface->readPixels(info, b.data(), surfW * 4, 0, 0))
                continue;
            // Allow ±1 LSB per channel: under a partial-pass clip rect, Ganesh's
            // GrQuadUtils::CropToRect crops full-screen gradient quads to `area`,
            // shifting hardware barycentric interpolation (e.g. AMD RDNA over
            // non-power-of-two heights) by ~1 ULP in float32 across .5/255 boundaries.
            auto differ = [](uint32_t x, uint32_t y) {
                if (x == y) return false;
                for (int s = 0; s < 32; s += 8) {
                    const int d = static_cast<int>((x >> s) & 0xffu) - static_cast<int>((y >> s) & 0xffu);
                    if (d < -1 || d > 1) return true;
                }
                return false;
            };
            uint64_t n = 0;
            for (size_t i = 0; i < a.size(); ++i) n += differ(a[i], b[i]);
            raster_.pagePartialMismatch.fetch_add(n, std::memory_order_relaxed);
        }
    }
    if (htmlLayerIdx == 0 || replayer.draws() != drawsAtSwitch) outLayers.push_back(htmlLayerOf(pool[htmlLayerIdx]));
    if (held) {
        held->baseGen = baseGen;
        held->scale = scale;
        held->htmlLayerIdx = htmlLayerIdx;
        held->layers = outLayers;
    }
    }

    // Compositor-promoted layer: replay the promoted subtrees into one extra
    // pool surface and append it as the topmost HTML layer, filling the holes
    // the base pass left. Painted in content space at absolute offsets (same
    // walk as the base), so a full-surface quad lines up 1:1.
    if (promotedBuffer && promotedBuffer->commandCount() > 0) {
        int promotedIdx = htmlLayerIdx + 1;
        while (promotedIdx >= static_cast<int>(pool.size())) {
            pool.push_back(renderer->createLayerSurface(surfW, surfH));
        }
        renderer->switchSurface(pool[promotedIdx].surface);
        render::CommandReplayer promotedReplayer(renderer);
        // A canvas/WebGL element inside a promoted subtree would emit a break;
        // capability-1 promoted layers are plain CSS subtrees, so swallow any
        // break (no-op) rather than risk a null-handler call. Refined later.
        promotedReplayer.setLayerBreakHandler([](const render::LayerSource&, const render::LayerQuad&) {});
        promotedReplayer.replay(*promotedBuffer);
        renderer->switchSurface(origSurface);

        if (promotedReplayer.draws() != 0) outLayers.push_back(htmlLayerOf(pool[promotedIdx]));
    }
}

void Engine::Impl::replayPlacedPromoted(render::SkiaRenderer* renderer, LayerBuffer& slot, HtmlPoolState& held,
                                  int surfW, int surfH, float scale) {
    for (auto& [id, h] : held.placed) h.seen = false;
    uint64_t piece = 0;
    for (render::PlacedRecording& rec : slot.placed) {
        // A piece painted in is kept by its place in the order.
        const uint64_t key = rec.placed ? rec.nodeId : (uint64_t{1} << 63) | piece++;
        if (!renderer || rec.commands.commandCount() == 0) continue;
        if (rec.placed) raster_.placedLayers.fetch_add(1, std::memory_order_relaxed);
        HtmlPoolState::Placed& h = held.placed[key];
        h.seen = true;
        // What it paints at rest is the same frame to frame while it
        // animates: the surface stands unless the recording drew otherwise.
        bool same = h.surface.surface && h.scale == scale;
        if (same) {
            const render::Damage d = recordDamage(h.commands, rec.commands);
            same = !d.full && d.empty;
        }
        if (!same) {
            // A surface the size of what it paints (all of the page's when
            // that cannot be bounded: a layer inside it), on whole pixels.
            const SkIRect page = SkIRect::MakeWH(surfW, surfH);
            SkIRect b = page;
            SkRect cover;
            if (render::coveringBounds(rec.commands, SkRect::MakeWH(surfW / scale, surfH / scale), cover)) {
                b = SkRect::MakeLTRB(cover.fLeft * scale, cover.fTop * scale, cover.fRight * scale,
                                     cover.fBottom * scale)
                        .roundOut()
                        .makeOutset(2, 2);
                if (!b.intersect(page)) b.setEmpty();
            }
            h.scale = 0.0f;
            if (b.isEmpty()) continue;
            if (!h.surface.surface || h.surface.surface->width() != b.width() ||
                h.surface.surface->height() != b.height())
                h.surface = renderer->createLayerSurface(b.width(), b.height());
            sk_sp<SkSurface> orig = sk_ref_sp(renderer->surface());
            renderer->switchSurface(h.surface.surface, nullptr, {b.fLeft, b.fTop});
            render::CommandReplayer replayer(renderer);
            replayer.setLayerBreakHandler([](const render::LayerSource&, const render::LayerQuad&) {});
            replayer.replay(rec.commands);
            renderer->switchSurface(orig);
            // The slot's recording is the surface's now; the slot is
            // recorded again from clear.
            std::swap(h.commands, rec.commands);
            h.scale = scale;
            h.bounds = b;
            if (rec.placed) raster_.placedRasters.fetch_add(1, std::memory_order_relaxed);
        }
        if (!h.surface.image) continue;
        UILayer layer = htmlLayerOf(h.surface);
        HtmlLayer& html = std::get<HtmlLayer>(layer.content);
        html.originX = h.bounds.fLeft;
        html.originY = h.bounds.fTop;
        html.place = rec.place;
        slot.appLayers.push_back(std::move(layer));
    }
    std::erase_if(held.placed, [](const auto& kv) { return !kv.second.seen; });
}

void Engine::Impl::recordSystemPanelLayers(render::CommandBuffer& outBuffer,
                                     int vpW, int vpH) {
    outBuffer.clear();
    systemPanels_->clearDirty();
    if (!recordingRenderer_ || !drawTraversal_ || !systemPanels_->anyVisible()) return;

    // Layout still runs on main thread using textMetrics_ (paired with
    // renderer_, which the recording renderer also delegates to).
    systemPanels_->layout(*textMetrics_);

    recordingRenderer_->setBuffer(&outBuffer);

    bool first = true;
    for (auto& sdoc : systemPanels_->docs()) {
        if (!systemPanels_->visible(sdoc) || !sdoc.document) continue;

        // Between panels, a surface break: the replayer captures the current
        // panel into a UILayer and starts a new surface.
        if (!first) recordingRenderer_->recordSurfaceBreak();
        first = false;

        drawSystemPanelDoc(recordingRenderer_.get(), *drawTraversal_, sdoc, vpW, vpH);
    }
    // A panel's open dropdown, over the panels (on the last panel's surface).
    overlayMgr_->drawIfContext(OverlayContext::System, recordingRenderer_.get());

    recordingRenderer_->setBuffer(nullptr);
    systemPanels_->clearDirty();
}

void Engine::Impl::replaySystemPanelLayers(render::SkiaRenderer* renderer,
                                     const render::CommandBuffer& buffer,
                                     std::vector<render::SkiaRenderer::LayerSurface>& pool,
                                     int& poolW, int& poolH,
                                     int vpW, int vpH,
                                     std::vector<UILayer>& outLayers) {
    if (!renderer) return;
    if (buffer.commandCount() == 0) return;

    if (poolW != vpW || poolH != vpH) {
        pool.clear();
        poolW = vpW;
        poolH = vpH;
    }

    auto ensurePoolAt = [&](size_t idx) {
        while (idx >= pool.size()) {
            pool.push_back(renderer->createLayerSurface(vpW, vpH));
        }
    };

    size_t panelIdx = 0;
    ensurePoolAt(panelIdx);
    renderer->fitLayerSurface(pool[panelIdx], vpW, vpH);
    auto origSurface = renderer->switchSurface(pool[panelIdx].surface);

    render::CommandReplayer replayer(renderer);
    replayer.setSurfaceBreakHandler([&]() {
        // Capture current panel into a UILayer, advance to next surface.
        outLayers.push_back(htmlLayerOf(pool[panelIdx]));

        panelIdx++;
        ensurePoolAt(panelIdx);
        renderer->fitLayerSurface(pool[panelIdx], vpW, vpH);
        renderer->switchSurface(pool[panelIdx].surface);
    });
    replayer.setBlitCanvasInlineHandler(
        [&](void* scenePtr, float x, float y, float w, float h) {
            auto* scene = static_cast<canvas::CanvasScene*>(scenePtr);
            if (!scene || w <= 0 || h <= 0) return;
            // The canvas's own surface is drawn and snapshotted directly.
            render::SkiaGpu::Lock lock = renderer->skiaGpu() ? renderer->skiaGpu()->lock() : render::SkiaGpu::Lock{};
            scene->flushStaged();
            auto img = scene->displayImage();
            if (!img) return;
            auto* c = renderer->getCanvas();
            if (!c) return;
            SkRect dst = SkRect::MakeXYWH(x, y, w, h);
            c->drawImageRect(img, dst, SkSamplingOptions(SkFilterMode::kLinear));
            scene->clearDirty();
        });

    replayer.replay(buffer);

    // Capture the final panel.
    outLayers.push_back(htmlLayerOf(pool[panelIdx]));

    renderer->switchSurface(origSurface);
}

// Main thread: record each iframe sub-document's paint into its own command
// buffer. Its own <canvas>es blit inline into the iframe surface (they are not
// app-level canvas layers). Called after recordAppLayers so the app's layer-
// break callbacks are already cleared and won't fire on the sub-doc traversal.
void Engine::Impl::recordIframeLayers() {
    if (iframes_->empty() || !recordingRenderer_ || !drawTraversal_) return;
    for (auto& d : iframes_->docs()) {
        // Refresh the box from the host <iframe> element's current layout, so a
        // resized preview re-lays-out (and re-rasterizes) at the new size instead
        // of stretching a stale-size texture. The element was laid out by the
        // host pass earlier this frame; contentRect is current here. Goes
        // through Iframes::syncBox so the media viewport moves with the box
        // too, and @media / matchMedia follow the size.
        iframes_->syncBox(*d);
        if (d->document && d->document->isDirty()) noteHoverRecheck();  // laid out again
        recordSubDoc(d->subDoc(), recordingRenderer_.get(), drawTraversal_.get(),
                     *textMetrics_);
    }
}

// Raster thread: replay each iframe sub-document's command buffer into a box-
// sized layer surface, and publish a snapshot of it on the IframeDoc for the
// app compositor to draw at the <iframe> element's box.
void Engine::Impl::replayIframeLayers(render::SkiaRenderer* renderer) {
    if (!renderer) return;
    // Whoever replays the sub-docs OWNS their surfaces — the raster thread
    // windowed, the main thread headless (screenshot() replays inline, there
    // being no raster thread). So this is exactly the right place to release the
    // ones orphaned since the last replay: nothing else can be drawing into
    // them. Ahead of the empty check, or churn that removed
    // the last iframe would leave its surface queued forever.
    drainLayerSurfaceFrees(renderer);
    for (auto& d : iframes_->docs()) replaySubDoc(d->subDoc(), renderer);
}

// Main thread: record each secondary window host's document, exactly like an
// iframe sub-document but sized to the OS window's client area rather than an
// element box. Runs in the same raster-idle record block.
void Engine::Impl::recordWindowHostLayers() {
    windowHosts_->rebuildRasterHosts();
    if (windowHosts_->empty() || !recordingRenderer_ || !drawTraversal_) return;
    for (auto& h : windowHosts_->all()) {
        if (!h->document || h->pendingClose) continue;
        // A minimized host is not presented, so there is nothing to record —
        // but keep the last recording (and its texture) so a restore shows the
        // old frame until the next one paints, rather than flashing blank.
        if (h->minimized) continue;
        if (h->window && displayMode_ == DisplayMode::Windowed)
            h->renderScale = h->window->getPixelDensity();
        windowHosts_->syncBox(*h);
        if (h->document->isDirty()) noteHoverRecheck();  // laid out again
        recordSubDoc(h->subDoc(), recordingRenderer_.get(),
                     drawTraversal_.get(), *textMetrics_);
    }
}

// Raster thread: replay each host document into its window-sized surface ->
// WindowHost::published, which WindowHosts::present() presents on that host's
// window. It walks the raster hosts, never all(), which script may be
// appending to meanwhile.
void Engine::Impl::replayWindowHostLayers(render::SkiaRenderer* renderer) {
    if (!renderer) return;
    const float appScale = renderer->deviceScale();
    for (WindowHost* h : windowHosts_->rasterHosts()) {
        renderer->setDeviceScale(h->renderScale);
        replaySubDoc(h->subDoc(), renderer);
    }
    renderer->setDeviceScale(appScale);
}

// Authoritative, synchronous capture of an <iframe> sub-document's pixels for
// iframe.capture() (the maker-agent's "look"). Rather than sampling whatever the
// async raster thread last published — which lags a reload() by a
// frame or two, so the first look after a write returns the OLD view — this
// brings the sub-doc fully current on the calling (main) thread: quiesce the
// raster worker, apply any queued reload(), re-record at the element's CURRENT
// box, and render with the main-thread Skia renderer into a throwaway surface.
// Result: look()==reload()+capture() returns the just-written app on the FIRST
// call, and a resized preview is captured at its new size — no rAF timing games.
std::vector<uint8_t> Engine::captureIframe(dom::Element* el, int& outW, int& outH) {
    outW = 0;
    outH = 0;
    if (!el) return {};

    auto* skia = dynamic_cast<render::SkiaRenderer*>(impl_->renderer_.get());
    if (!skia || !impl_->recordingRenderer_ || !impl_->drawTraversal_) return {};

    impl_->quiesceRasterForCapture();
    impl_->iframes_->processPendingReloads();
    impl_->recordIframeLayers();

    IframeDoc* d = impl_->iframes_->forElement(el);
    if (!d) return {};
    return captureSubDoc(d->subDoc(), skia, outW, outH);
}

// The same "look" for a secondary window host, keyed by host id: quiesce the
// raster worker, re-record the host document at its CURRENT window size, and
// render it on the main thread. Used by the parent-side handle's capture(),
// which is how a headless test observes a secondary window at all.
std::vector<uint8_t> Engine::captureWindowHost(uint64_t id, int& outW, int& outH) {
    outW = 0;
    outH = 0;
    WindowHost* h = impl_->windowHosts_->byId(id);
    if (!h || !h->document) return {};

    auto* skia = dynamic_cast<render::SkiaRenderer*>(impl_->renderer_.get());
    if (!skia || !impl_->recordingRenderer_ || !impl_->drawTraversal_) return {};

    impl_->quiesceRasterForCapture();
    impl_->windowHosts_->syncBox(*h);
    recordSubDoc(h->subDoc(), impl_->recordingRenderer_.get(),
                 impl_->drawTraversal_.get(), *impl_->textMetrics_);
    return captureSubDoc(h->subDoc(), skia, outW, outH);
}

// Wait until the raster worker is neither Requested nor Busy, so it is not
// mid-replay reading the sub-doc registries / command buffers while a capture
// mutates them. We deliberately do NOT claim a ResultReady fence — that belongs
// to the frame loop's consumeIfReady(); a finished-but-unclaimed worker has
// already stopped touching our state, which is all we need.
void Engine::Impl::quiesceRasterForCapture() {
    if (!framePresenter_) return;
    while (framePresenter_->isRasterBusyOrRequested())
        std::this_thread::yield();
}

} // namespace bro::engine
