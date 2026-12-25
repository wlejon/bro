// Recording a hosted document (an iframe's or a secondary window's) with all
// that is in it: its 2D canvases, which draw where they lie; the canvases the
// GPU draws (WebGL, WebGPU, kernel, 3D scenes), copied in as they are now; and
// the frames in it, each recorded first and drawn in place from its recording.
//
// A document whose every part is as it was last recorded keeps its recording,
// so an idle frame costs a comparison (SubDocRecord::Layer).

#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/iframe.h"
#include "engine/sub_document.h"
#include "engine/view_transitions.h"

#include "canvas/canvas_scene.h"
#include "dom/document.h"
#include "dom/element.h"
#include "layout/draw_traversal.h"
#include "layout/element_ref_adapter.h"
#include "layout/shaped_text_metrics.h"
#include "render/command_buffer.h"
#include "render/kernel_canvas.h"
#include "render/recording_renderer.h"
#include "webgl/webgl2_context.h"
#include "webgpu/gpu/canvas_context.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace bro::engine {

namespace {

// The frames whose elements are in `doc`.
std::vector<IframeDoc*> framesIn(const Iframes& iframes, const dom::Document* doc) {
    std::vector<IframeDoc*> out;
    for (const auto& f : iframes.docs()) {
        const dom::Element* el = f ? f->element.get() : nullptr;
        if (el && el->document() == doc) out.push_back(f.get());
    }
    return out;
}

// What a layer has drawn, as a number that changes when it draws again.
// Nothing for one that may have drawn since, or is gone.
std::optional<uint64_t> drawnNow(const GpuCanvases& canvases, const Iframes& iframes, const render::LayerSource& source) {
    if (const auto* s = std::get_if<render::IframeLayerSource>(&source)) {
        const IframeDoc* f = iframes.byId(s->docId);
        if (f) return f->recorded.serial;
    } else if (const auto* s = std::get_if<render::KernelCanvasLayerSource>(&source)) {
        const render::KernelCanvas* canvas = canvases.kernelFor(s->elementId);
        if (canvas) return canvas->generation();
    } else if (const auto* s = std::get_if<render::WebGLLayerSource>(&source)) {
        const webgl::WebGL2RenderingContext* context = canvases.webglFor(s->elementId);
        if (context && !context->frameWaiting()) return 0;
    } else if (const auto* s = std::get_if<render::WebGPULayerSource>(&source)) {
        webgpu::GPUCanvasContext* context = canvases.webgpuFor(s->elementId);
        if (context) {
            context->frameEnd();
            return context->generation();
        }
    }
    return std::nullopt;
}

bool layersChanged(const GpuCanvases& canvases, const Iframes& iframes, const SubDocRecord& recorded) {
    return std::any_of(recorded.layers.begin(), recorded.layers.end(), [&](const SubDocRecord::Layer& layer) {
        const std::optional<uint64_t> now = drawnNow(canvases, iframes, layer.source);
        return !now || *now != layer.drawn;
    });
}

bool canvasesDrew(const std::vector<std::unique_ptr<canvas::CanvasScene>>& scenes) {
    return std::any_of(scenes.begin(), scenes.end(), [](const auto& s) { return s && s->isDirty(); });
}

}  // namespace

bool Engine::Impl::subDocLayersChanged() const {
    for (const auto& f : iframes_->docs())
        if (f && f->recorded.done && layersChanged(*gpuCanvases_, *iframes_, f->recorded)) return true;
    for (const auto& h : windowHosts_->all())
        if (h && h->recorded.done && layersChanged(*gpuCanvases_, *iframes_, h->recorded)) return true;
    return false;
}

void Engine::Impl::recordHostedDoc(SubDocRef d) {
    SubDocRecord& recorded = d.recorded;
    dom::Document* const doc = d.document.get();
    if (!doc || !doc->documentElement()) {
        if (!recorded.done && d.cmdBuffer.commandCount() == 0) return;
        d.cmdBuffer.clear();
        recorded.paint.reset();
        recorded.layers.clear();
        recorded.done = false;
        recorded.needsReplay = true;
        ++recorded.serial;
        return;
    }

    // A stopped app's is as it was last drawn, until it goes.
    if (!hostBridge().runAsDocument(engine_, doc, [] {})) return;

    const float w = static_cast<float>(d.boxW), h = static_cast<float>(d.boxH);
    const bool own = !recorded.done || doc->isDirty() || recorded.boxW != d.boxW || recorded.boxH != d.boxH ||
                     recorded.hovered != d.hoveredElement.get();
    const auto layOut = [&] {
        layout::ElementRefAdapter::setHoveredElement(d.hoveredElement.get());
        if (doc->isStructureDirty()) {
            ensureReplacedElements(doc->documentElement());
            iframes_->markStructureChanged();
        }
        doc->resolveStyles();
        // Its transitions and animations, after the resolve that starts them
        // (as the app's layout pass ticks its own), at the time it resolved at.
        d.animations.tick(doc, doc->animationTime());
        doc->performLayout(w, h, *textMetrics_);
        if (d.animations.web.hasTimelines()) dom::settleTimelines(*doc, d.animations.web, w, h, *textMetrics_);
        doc->noteLayoutCurrent();
    };
    if (own) layOut();

    // The frames in it, at the boxes they have now. Before its own drawing:
    // there is one traversal, and a frame's recording is drawn in its place.
    for (IframeDoc* frame : framesIn(*iframes_, doc)) {
        frame->recorded.nested = true;
        iframes_->syncBox(*frame);
        recordHostedDoc(frame->subDoc());
    }
    // A resize listener in one of them may have changed this document.
    if (doc->isDirty() && !doc->layoutIsCurrent()) layOut();

    if (!own && !doc->isDirty() && !canvasesDrew(d.canvasScenes) &&
        !layersChanged(*gpuCanvases_, *iframes_, recorded))
        return;

    for (auto& scene : d.canvasScenes)
        if (scene) scene->stageCommandsForRaster();

    d.cmdBuffer.clear();
    recorded.layers.clear();
    render::RecordingRenderer* const rec = recordingRenderer_.get();
    rec->setBuffer(&d.cmdBuffer);
    // Where the renderer's own transform and clips are: a break's quad is
    // already through them.
    drawTraversal_->setLayerBreakCallback([&](const layout::DrawTraversal::LayerBreak& lb) {
        if (lb.localW <= 0 || lb.localH <= 0) return;
        if (std::holds_alternative<render::CanvasLayerSource>(lb.source)) {
            if (void* scene = lb.element->canvasScene())
                rec->recordBlitCanvasInline(scene, lb.localX, lb.localY, lb.localW, lb.localH);
            return;
        }
        if (const auto* s = std::get_if<render::IframeLayerSource>(&lb.source)) {
            const IframeDoc* frame = iframes_->byId(s->docId);
            if (frame && frame->recorded.paint) {
                rec->save();
                rec->translate(lb.localX, lb.localY);
                rec->setClip(0, 0, lb.localW, lb.localH);
                rec->recordSpan(frame->recorded.paint);
                rec->restore();
            }
        } else if (const gfx::ImageRef still = engine_.viewTransitions().stillOf(lb)) {
            rec->drawPicture(still, 0, 0, static_cast<float>(still->width()), static_cast<float>(still->height()),
                             lb.localX, lb.localY, lb.localW, lb.localH);
        }
        recorded.layers.push_back({lb.source, drawnNow(*gpuCanvases_, *iframes_, lb.source).value_or(0)});
    });
    // The pictures its styles name are asked of its own grants.
    hostBridge().runAsDocument(engine_, doc, [&] {
        drawTraversal_->setBasePath(doc->basePath());
        drawTraversal_->draw(doc->documentElement(), 0, 0, w, h, /*viewportTop=*/0);
    });
    drawTraversal_->setLayerBreakCallback(nullptr);
    rec->setBuffer(nullptr);

    doc->clearDirty();
    // What is animating records again next frame (its next value), and what
    // just finished settles (tickSubDoc sees the document dirty).
    d.animations.markForNextPass();
    if (recorded.nested) {
        recorded.paint = std::make_shared<const render::CommandBuffer>(std::move(d.cmdBuffer));
        d.cmdBuffer.clear();
    }
    recorded.boxW = d.boxW;
    recorded.boxH = d.boxH;
    recorded.hovered = d.hoveredElement.get();
    recorded.done = true;
    recorded.needsReplay = true;
    ++recorded.serial;
}

} // namespace bro::engine
