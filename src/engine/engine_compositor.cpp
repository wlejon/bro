#include "engine/engine.h"
#include "render/surface_renderer.h"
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
#include "layout/shaped_text_metrics.h"
#include "platform/window.h"
#include "render/command_buffer.h"
#include "render/command_replayer.h"
#include "render/recording_renderer.h"
#include "render/pixel_convert.h"
#include "webgl/webgl2_context.h"

#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"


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
    // A view transition draws the page whole, as one layer.
    const bool transition = viewTransitions_ && viewTransitions_->showing();
    if (transition) {
        if (promotedOnly) {
            outBuffer.clear();
            return;
        }
        promotedSet = nullptr;
        scrollLayers = nullptr;
    }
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
    if (transition) {
        viewTransitions_->record(contentW, contentH, scrollY);
    } else if (document_ && document_->documentElement()) {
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

            if (dom::Element* highlight = inspector_->outlined()) {
                drawInspectorHighlight(recordingRenderer_.get(), highlight, scrollY,
                                       /*insetLeft=*/0, /*insetTop=*/0,
                                       contentW, contentH);
            }
            for (dom::Element* container : inspector_->layoutOverlays())
                drawLayoutOverlay(recordingRenderer_.get(), container, scrollY);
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
        !layout::DrawTraversal::paintCacheEnabled() || (viewTransitions_ && viewTransitions_->showing()))
        return false;
    // What the base paints where a scroll inside it puts it: a selection
    // highlight or caret, the inspector's highlight, an overlay.
    const auto& sel = input_.selectionSnapshot;
    if (!sel.rects.empty() || sel.hasCaret || !sel.compUnderlines.empty()) return false;
    if (inspector_->visible() || inspector_->outlined() || !inspector_->layoutOverlays().empty() ||
        overlayMgr_->hasActive())
        return false;
    return raster_.baseScrollLayers.scrollTo(e, scrollLeft, scrollTop, deviceScale_.render);
}

namespace {

// The UILayer for an HTML layer surface.
UILayer htmlLayerOf(const render::LayerSurface& s) {
    HtmlLayer html;
    html.image = s;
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

void Engine::Impl::replayAppLayers(render::SurfaceRenderer* renderer,
                             const render::CommandBuffer& buffer,
                             std::vector<render::LayerSurface>& pool,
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
    const render::LayerSurface origSurface = renderer->surface();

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
    // Clamp a CSS-scaled rect to [0, surfW] x [0, surfH] BEFORE 16px grid alignment
    // so huge/saturated float coordinates never trigger signed int32 overflow.
    auto clampAlignToGrid = [&](const gfx::Rect& devRect, gfx::IRect& outRect) -> bool {
        if (!devRect.finite()) return false;
        const double l = std::floor(static_cast<double>(devRect.left));
        const double t = std::floor(static_cast<double>(devRect.top));
        const double r = std::ceil(static_cast<double>(devRect.right));
        const double b = std::ceil(static_cast<double>(devRect.bottom));
        if (r <= 0.0 || b <= 0.0 || l >= static_cast<double>(surfW) || t >= static_cast<double>(surfH)) {
            outRect = gfx::IRect{};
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
            outRect = gfx::IRect{};
            return true;
        }
        outRect = {static_cast<int>(gl), static_cast<int>(gt), static_cast<int>(gr), static_cast<int>(gb)};
        return true;
    };

    gfx::IRect clip;
    if (!damage.full && !damage.empty) {
        if (!clampAlignToGrid({damage.x0 * scale, damage.y0 * scale, damage.x1 * scale, damage.y1 * scale}, clip)) {
            damage.setFull();
        } else if (clip.empty()) {
            damage = render::Damage{};
        } else if (static_cast<int64_t>(clip.width()) * clip.height() * 10 > static_cast<int64_t>(surfW) * surfH * 6) {
            damage.setFull();  // most of the surface
            raster_.pageWholeArea.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (!damage.full && damage.empty) {
        outLayers = held->layers;
        htmlLayerIdx = held->htmlLayerIdx;
        held->baseGen = baseGen;
    } else {
    // A partial pass draws only the damage, in place: what it does not cover
    // keeps the pixels it has (SurfaceRenderer::switchSurface).
    const bool partialPass = !damage.full;
    if (held) held->baseGen = 0;
    bool structureChanged = false;  // a surface new to the pool: the pass has to be whole
    auto enterHtml = [&](int k) { renderer->switchSurface(pool[k], partialPass ? &clip : nullptr); };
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
        enterHtml(htmlLayerIdx);

        if (prevIdx == 0 || replayer.draws() != drawsAtSwitch) outLayers.push_back(htmlLayerOf(pool[prevIdx]));
        drawsAtSwitch = replayer.draws();
        outLayers.push_back(UILayer::of(source, quad));
    });

    replayer.replay(buffer);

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
        std::vector<render::LayerSurface> whole;
        whole.push_back(renderer->createLayerSurface(surfW, surfH));
        renderer->switchSurface(whole[0]);
        render::CommandReplayer wr(renderer);
        wr.setLayerBreakHandler([&](const render::LayerSource&, const render::LayerQuad&) {
            whole.push_back(renderer->createLayerSurface(surfW, surfH));
            renderer->switchSurface(whole.back());
        });
        wr.replay(buffer);
        renderer->switchSurface(origSurface);
        // Read once the frame's drawing has been submitted.
        std::vector<render::LayerSurface> drawn(pool.begin(), pool.begin() + htmlLayerIdx + 1);
        renderer->afterSubmit([this, gpu = renderer->gpu(), drawn = std::move(drawn), whole = std::move(whole)] {
            for (size_t k = 0; k < whole.size() && k < drawn.size(); ++k) {
                std::vector<uint32_t> a(size_t(whole[k].width()) * size_t(whole[k].height())), b(a.size());
                if (drawn[k].width() != whole[k].width() || drawn[k].height() != whole[k].height() ||
                    !render::readSurface(gpu, drawn[k], reinterpret_cast<uint8_t*>(a.data())) ||
                    !render::readSurface(gpu, whole[k], reinterpret_cast<uint8_t*>(b.data()))) {
                    continue;
                }
                uint64_t n = 0;
                for (size_t i = 0; i < a.size(); ++i) n += a[i] != b[i];
                raster_.pagePartialMismatch.fetch_add(n, std::memory_order_relaxed);
            }
        });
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
        renderer->switchSurface(pool[promotedIdx]);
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

void Engine::Impl::replayPlacedPromoted(render::SurfaceRenderer* renderer, LayerBuffer& slot, HtmlPoolState& held,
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
        bool same = h.surface && h.scale == scale;
        if (same) {
            const render::Damage d = recordDamage(h.commands, rec.commands);
            same = !d.full && d.empty;
        }
        if (!same) {
            // A surface the size of what it paints (all of the page's when
            // that cannot be bounded: a layer inside it), on whole pixels.
            const gfx::IRect page{0, 0, surfW, surfH};
            gfx::IRect b = page;
            gfx::Rect cover;
            if (render::commandBufferBounds(rec.commands, cover)) {
                cover = cover.intersect({0, 0, surfW / scale, surfH / scale});
                b = gfx::Rect{cover.left * scale, cover.top * scale, cover.right * scale, cover.bottom * scale}
                        .roundOut().outset(2).intersect(page);
                if (cover.empty()) b = {};
            }
            h.scale = 0.0f;
            if (b.empty()) continue;
            renderer->fitLayerSurface(h.surface, b.width(), b.height());
            const render::LayerSurface orig = renderer->switchSurface(h.surface, nullptr, b.left, b.top);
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
        if (!h.surface) continue;
        UILayer layer = htmlLayerOf(h.surface);
        HtmlLayer& html = std::get<HtmlLayer>(layer.content);
        html.originX = h.bounds.left;
        html.originY = h.bounds.top;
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

void Engine::Impl::replaySystemPanelLayers(render::SurfaceRenderer* renderer,
                                     const render::CommandBuffer& buffer,
                                     std::vector<render::LayerSurface>& pool,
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
    auto origSurface = renderer->switchSurface(pool[panelIdx]);

    render::CommandReplayer replayer(renderer);
    replayer.setSurfaceBreakHandler([&]() {
        // Capture current panel into a UILayer, advance to next surface.
        outLayers.push_back(htmlLayerOf(pool[panelIdx]));

        panelIdx++;
        ensurePoolAt(panelIdx);
        renderer->fitLayerSurface(pool[panelIdx], vpW, vpH);
        renderer->switchSurface(pool[panelIdx]);
    });
    replayer.setBlitCanvasInlineHandler(
        [&](void* scenePtr, float x, float y, float w, float h) {
            auto* scene = static_cast<canvas::CanvasScene*>(scenePtr);
            if (!scene || w <= 0 || h <= 0) return;
            scene->flushStaged();
            drawCanvasInline(*renderer, *scene, x, y, w, h);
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
    // By index: a resize listener may load another frame (Iframes::ensure).
    for (size_t i = 0; i < iframes_->docs().size(); ++i) {
        IframeDoc* const d = iframes_->docs()[i].get();
        // A frame in a frame, or in a secondary window, is recorded with the
        // document it is in.
        const dom::Element* frameEl = d->element.get();
        if (!frameEl || frameEl->document() != document_.get()) continue;
        // Refresh the box from the host <iframe> element's current layout, so a
        // resized preview re-lays-out (and re-rasterizes) at the new size instead
        // of stretching a stale-size texture. The element was laid out by the
        // host pass earlier this frame; contentRect is current here. Goes
        // through Iframes::syncBox so the media viewport moves with the box
        // too, and @media / matchMedia follow the size.
        iframes_->syncBox(*d);
        if (d->document && d->document->isDirty()) noteHoverRecheck();  // laid out again
        recordHostedDoc(d->subDoc());
    }
}

// Raster thread: replay each iframe sub-document's command buffer into a box-
// sized layer surface, and publish a snapshot of it on the IframeDoc for the
// app compositor to draw at the <iframe> element's box.
void Engine::Impl::replayIframeLayers(render::SurfaceRenderer* renderer) {
    if (!renderer) return;
    for (auto& d : iframes_->docs())
        if (!d->recorded.nested) replaySubDoc(d->subDoc(), renderer);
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
        recordHostedDoc(h->subDoc());
    }
}

// Raster thread: replay each host document into its window-sized surface ->
// WindowHost::published, which WindowHosts::present() presents on that host's
// window. It walks the raster hosts, never all(), which script may be
// appending to meanwhile.
void Engine::Impl::replayWindowHostLayers(render::SurfaceRenderer* renderer) {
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
// box, and render with the main-thread renderer into a throwaway surface.
// Result: look()==reload()+capture() returns the just-written app on the FIRST
// call, and a resized preview is captured at its new size — no rAF timing games.
std::vector<uint8_t> Engine::captureIframe(dom::Element* el, int& outW, int& outH) {
    outW = 0;
    outH = 0;
    if (!el) return {};

    auto* surfaces = dynamic_cast<render::SurfaceRenderer*>(impl_->renderer_.get());
    if (!surfaces || !impl_->recordingRenderer_ || !impl_->drawTraversal_) return {};

    impl_->quiesceRasterForCapture();
    impl_->iframes_->processPendingReloads();
    if (impl_->sceneRenderPending_) beginReadFrame();
    renderPendingScenes();
    impl_->recordIframeLayers();
    if (el->document() != impl_->document_.get()) impl_->recordWindowHostLayers();  // it may be in one

    IframeDoc* d = impl_->iframes_->forElement(el);
    if (!d) return {};
    return captureSubDoc(d->subDoc(), surfaces, outW, outH);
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

    auto* surfaces = dynamic_cast<render::SurfaceRenderer*>(impl_->renderer_.get());
    if (!surfaces || !impl_->recordingRenderer_ || !impl_->drawTraversal_) return {};

    impl_->quiesceRasterForCapture();
    impl_->windowHosts_->syncBox(*h);
    if (impl_->sceneRenderPending_) beginReadFrame();
    renderPendingScenes();
    impl_->recordHostedDoc(h->subDoc());
    return captureSubDoc(h->subDoc(), surfaces, outW, outH);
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
