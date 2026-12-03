// Shared sub-document core — see sub_document.h for why this is a set of free
// functions over a SubDocRef view rather than a common base struct.

#include "engine/sub_document.h"
#include "engine/iframe.h"

#include "bronze_host/bronze_host.h"

#include "engine/default_styles.h"
#include "engine/app_loader.h"
#include "engine/replaced_elements.h"
#include "engine/settings.h"
#include "util/log.h"
#include "util/remote_asset.h"
#include "util/subresource_access.h"
#include "layout/box.h"
#include "layout/element_ref_adapter.h"
#include "layout/draw_traversal.h"
#include "layout/skia_text_metrics.h"
#include "render/renderer.h"
#include "render/command_buffer.h"
#include "engine/device_scale.h"
#include "render/command_replayer.h"
#include "render/recording_renderer.h"
#include "render/skia_backend.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/node.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "canvas/canvas_scene.h"

#include <include/core/SkCanvas.h>
#include <include/core/SkImage.h>
#include <include/core/SkSamplingOptions.h>
#include <include/core/SkSurface.h>

#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;

namespace bro::engine {

// Main thread, raster-idle only. An iframe's or window host's surface belongs
// to the raster thread's GPU context; it is released there.
void Engine::queueLayerSurfaceFree(render::LayerSurface&& surf) {
    if (!surf.surface) return;
    layerSurfaceFrees_.push_back(std::move(surf));
}

// Raster thread.
void Engine::drainLayerSurfaceFrees(render::SkiaRenderer* renderer) {
    if (layerSurfaceFrees_.empty()) return;
    if (renderer) {
        for (auto& s : layerSurfaceFrees_) renderer->releaseLayerSurface(s);
    }
    layerSurfaceFrees_.clear();
}

SubDocRef Engine::windowHostSubDoc(WindowHost& h) {
    return SubDocRef{h.canvasScenes, h.document,
                     h.hoveredElement, h.boxW, h.boxH, h.cmdBuffer,
                     h.surface, h.spare, h.surfW, h.surfH, h.published, h.recorded, h.animations};
}

dom::WebAnimationManager& Engine::webAnimationManagerFor(const dom::Document* doc) {
    if (doc && doc != document_.get()) {
        for (auto& d : iframes_->docs())
            if (d && d->document.get() == doc) return d->animations.web;
        for (auto& h : windowHosts_)
            if (h && h->document.get() == doc) return h->animations.web;
        for (auto& s : systemDocs_)
            if (s.animations && s.document.get() == doc) return s.animations->web;
    }
    return webAnimationManager_;
}

dom::WebAnimationManager* Engine::webAnimationManagerOf(uint64_t id) {
    if (webAnimationManager_.find(id)) return &webAnimationManager_;
    for (auto& d : iframes_->docs())
        if (d && d->animations.web.find(id)) return &d->animations.web;
    for (auto& h : windowHosts_)
        if (h && h->animations.web.find(id)) return &h->animations.web;
    for (auto& s : systemDocs_)
        if (s.animations && s.animations->web.find(id)) return &s.animations->web;
    return nullptr;
}

void Engine::forEachWebAnimationManager(const std::function<void(dom::WebAnimationManager&)>& fn) {
    fn(webAnimationManager_);
    for (auto& d : iframes_->docs())
        if (d) fn(d->animations.web);
    for (auto& h : windowHosts_)
        if (h) fn(h->animations.web);
    for (auto& s : systemDocs_)
        if (s.animations) fn(s.animations->web);
}

void SubDocAnimations::attach(dom::Document* doc, std::function<double()> clock) {
    if (!doc) return;
    doc->setTransitionManager(&transitions, clock ? clock() : 0.0);
    doc->setAnimationManager(&animations);
    doc->setWebAnimationManager(&web);
    animations.setKeyframes(&doc->cascade().keyframes());
    doc->setAnimationClock(std::move(clock));
}

bool SubDocAnimations::tick(dom::Document* doc, double nowMs) {
    if (doc) animations.setKeyframes(&doc->cascade().keyframes());
    // Each of them, then: the CSS ones queue their events, the web one
    // names what is animating and what finished.
    const bool t = transitions.tick(nowMs);
    const bool a = animations.tick(nowMs);
    const bool w = web.tick(nowMs);
    return t || a || w;
}

void SubDocAnimations::markForNextPass() {
    for (dom::Element* e : web.activeThisTick()) e->markDirty();
    for (dom::Element* e : web.finishedThisTick()) e->markDirty();
}

void SubDocAnimations::deliverEvents() {
    for (auto& ev : transitions.takePendingEvents()) {
        dom::TransitionEvent tevt(ev.type, true, false);
        tevt.setPropertyName(ev.name);
        tevt.setElapsedTime(ev.elapsedTime);
        tevt.setIsTrusted(true);
        dom::dispatchDomEvent(ev.element, tevt);
    }
    for (auto& ev : animations.takePendingEvents()) {
        dom::AnimationEvent aevt(ev.type, true, false);
        aevt.setAnimationName(ev.name);
        aevt.setElapsedTime(ev.elapsedTime);
        aevt.setIsTrusted(true);
        dom::dispatchDomEvent(ev.element, aevt);
    }
}

void SubDocAnimations::clear() {
    web.clearAll();
    animations.clearAll();
    transitions.clearAll();
}

SubDocSource loadSubDocSource(const std::string& basePath, const std::string& srcAttr,
                              const util::AssetMounts* mounts, const char* what) {
    SubDocSource out;
    if (srcAttr.empty()) return out;

    // A query or fragment is the page's URL, not part of its file's path.
    std::string srcPath = srcAttr;
    if (!util::hasUrlScheme(srcAttr)) {
        const size_t cut = srcAttr.find_first_of("?#");
        if (cut != std::string::npos) {
            out.urlSuffix = srcAttr.substr(cut);
            srcPath = srcAttr.substr(0, cut);
        }
    }
    out.resolvedSrc = AppLoader::resolvePath(basePath, srcPath, mounts);
    // The page named the folder (or file): the host's access gate decides
    // whether it may be read, before anything in it is (subresource_access.h).
    if (const std::string refused = util::subresourceRefusal(out.resolvedSrc); !refused.empty()) {
        LOG_WARN("%s: %s", what, refused.c_str());
        return out;
    }

    std::error_code ec;
    out.appDir = out.resolvedSrc;
    if (!fs::is_directory(out.resolvedSrc, ec)) {
        if (!fs::is_regular_file(out.resolvedSrc, ec)) {
            LOG_WARN("%s: failed to resolve '%s'", what, srcAttr.c_str());
            return out;
        }
        out.appDir = fs::path(out.resolvedSrc).parent_path().string();
    }

    // A folder is its index.html; a page file (.html) is that page.
    const std::string ext = fs::path(out.resolvedSrc).extension().string();
    const bool pageFile = out.appDir != out.resolvedSrc && (ext == ".html" || ext == ".htm");
    out.manifest = AppLoader::loadApp(pageFile ? out.resolvedSrc : out.appDir, mounts);
    out.html = AppLoader::loadFile(out.manifest.htmlPath);
    if (out.html.empty()) {
        LOG_WARN("%s: no index.html at '%s' (src='%s')", what,
                 out.appDir.c_str(), srcAttr.c_str());
        return out;
    }
    for (auto& cssPath : out.manifest.stylePaths) {
        std::string css = AppLoader::loadFile(cssPath);
        if (!css.empty()) {
            out.authorStyles += css + "\n";
        }
    }
    out.ok = true;
    return out;
}

void buildSubDocDocument(SubDocRef d, const SubDocSource& src,
                         const std::string& colorScheme, float resolution, std::function<double()> clock) {
    d.document = std::make_unique<dom::Document>();
    // Its transitions and animations, on the engine's clock.
    d.animations.attach(d.document.get(), std::move(clock));
    d.document->setBasePath(src.manifest.basePath);
    d.document->setImportMap(src.manifest.importMap);
    d.document->setMediaColorScheme(colorScheme);
    d.document->setMediaResolution(resolution);
    d.document->setMediaViewport(static_cast<float>(d.boxW), static_cast<float>(d.boxH));
    d.document->parse(src.html, src.authorStyles, kDefaultStyles);
    d.document->setReadyState("loading");  // until runSubDocScripts' run ends
}

void runSubDocScripts(SubDocRef d, const SubDocSource& src, Engine* engine, bool isChild) {
    if (!engine || !d.document) return;
    bro::bronze_host::runHostSubDocScripts(*engine, d.document.get(),
                                           src.manifest.scripts,
                                           src.appDir, src.manifest.basePath,
                                           isChild);
}

void finishSubDocLoad(SubDocRef d, const SubDocSource& src,
                      render::Renderer* renderer, const std::function<broaudio::Engine*()>& audio,
                      layout::SkiaTextMetrics& metrics) {
    bro::engine::ensureReplacedElements(d.document->documentElement(), renderer, audio);
    d.document->resolveStyles();
    d.document->performLayout(static_cast<float>(d.boxW),
                              static_cast<float>(d.boxH), metrics);
    d.document->setBasePath(src.manifest.basePath);
}

static void collectNestedIframes(dom::Element* el, std::vector<dom::Element*>& out) {
    if (!el) return;
    if (el->isFrameHost()) out.push_back(el);
    for (auto* child : el->childNodes()) {
        if (child->nodeType() == dom::NodeType::Element)
            collectNestedIframes(static_cast<dom::Element*>(child), out);
    }
}

void warnNestedIframes(SubDocRef d, const char* what) {
    if (!d.document) return;
    std::vector<dom::Element*> frames;
    collectNestedIframes(d.document->documentElement(), frames);
    for (auto* f : frames) {
        std::string src = f->getAttribute("src");
        LOG_WARN("%s: nested <%s src=\"%s\"> is not supported — "
                 "the element renders as an empty box", what, f->tagName().c_str(), src.c_str());
    }
}

bool tickSubDoc(SubDocRef d, double /*nowMs*/) {
    if (d.document && d.document->documentElement() && d.document->isDirty()) {
        // Its transitions and animations advance with the frame even when
        // nothing records it (a headless advanceTime, a minimized window):
        // what changed is resolved and they are ticked as the record would.
        // The record resolves it again; the document stays dirty for it.
        layout::ElementRefAdapter::setHoveredElement(d.hoveredElement.get());
        d.document->resolveStyles();
        d.animations.tick(d.document.get(), d.document->animationTime());
        d.animations.markForNextPass();
    }
    // Their events, queued by the last tick: here, at the start of the frame
    // and outside its record, where a listener may change anything.
    d.animations.deliverEvents();
    if (d.cmdBuffer.commandCount() == 0) return true;
    if (d.document && d.document->isDirty()) return true;
    return false;
}

void recordSubDoc(SubDocRef d, render::RecordingRenderer* rec,
                  layout::DrawTraversal* traversal, layout::SkiaTextMetrics& metrics) {
    // Nothing in it changed since it was last recorded (its document is
    // clean, no canvas in it drew, the same box and hover): the recording
    // stands, and replaySubDoc keeps the frame it published. Every record
    // block used to re-record and re-replay every sub-document whatever
    // changed in it, and its document was never cleaned, so an idle iframe
    // also kept the frame loop busy (tickSubDoc).
    if (d.document && d.document->documentElement() && d.cmdBuffer.commandCount() > 0 &&
        !d.document->isDirty() && d.recorded.boxW == d.boxW && d.recorded.boxH == d.boxH &&
        d.recorded.hovered == d.hoveredElement.get() &&
        std::none_of(d.canvasScenes.begin(), d.canvasScenes.end(),
                     [](const auto& s) { return s && s->isDirty(); }))
        return;
    d.cmdBuffer.clear();
    d.recorded.needsReplay = true;
    if (!d.document || !d.document->documentElement()) return;
    layout::ElementRefAdapter::setHoveredElement(d.hoveredElement.get());
    d.document->resolveStyles();
    // Its transitions and animations, after the resolve that starts them (as
    // the app's layout pass ticks its own), at the time it resolved at.
    d.animations.tick(d.document.get(), d.document->animationTime());
    d.document->performLayout(static_cast<float>(d.boxW),
                              static_cast<float>(d.boxH), metrics);
    for (auto& scene : d.canvasScenes) {
        if (scene) scene->stageCommandsForRaster();
    }
    rec->setBuffer(&d.cmdBuffer);
    // A sub-document is one surface: its canvases draw inline. (WebGL, 3D
    // scenes and nested iframes are not hosted in sub-documents.)
    traversal->setLayerBreakCallback([rec](const layout::DrawTraversal::LayerBreak& lb) {
        if (!std::holds_alternative<render::CanvasLayerSource>(lb.source)) return;
        if (void* scene = lb.element->canvasScene())
            rec->recordBlitCanvasInline(scene, lb.quad.x, lb.quad.y, lb.quad.w, lb.quad.h);
    });
    traversal->setBasePath(d.document->basePath());
    traversal->draw(d.document->documentElement(), 0, 0,
                    static_cast<float>(d.boxW), static_cast<float>(d.boxH),
                    /*viewportTop=*/0);
    traversal->setLayerBreakCallback(nullptr);
    rec->setBuffer(nullptr);
    d.document->clearDirty();
    // What is animating records again next frame (its next value), and what
    // just finished settles (tickSubDoc sees the document dirty).
    d.animations.markForNextPass();
    d.recorded.boxW = d.boxW;
    d.recorded.boxH = d.boxH;
    d.recorded.hovered = d.hoveredElement.get();
}

static void replayBufferWithInlineCanvas(render::SkiaRenderer* renderer,
                                         const render::CommandBuffer& buffer) {
    render::CommandReplayer replayer(renderer);
    replayer.setBlitCanvasInlineHandler(
        [&](void* scenePtr, float x, float y, float w, float h) {
            auto* scene = static_cast<canvas::CanvasScene*>(scenePtr);
            if (!scene || w <= 0 || h <= 0) return;
            // The canvas's own surface is drawn and snapshotted directly.
            render::SkiaGpu::Lock lock = renderer->skiaGpu()->lock();
            scene->flushStaged();
            auto img = scene->displayImage();
            if (!img) return;
            auto* c = renderer->getCanvas();
            if (!c) return;
            c->drawImageRect(img, SkRect::MakeXYWH(x, y, w, h),
                             SkSamplingOptions(SkFilterMode::kLinear));
            scene->clearDirty();
        });
    replayer.replay(buffer);
}

void replaySubDoc(SubDocRef d, render::SkiaRenderer* renderer) {
    if (d.cmdBuffer.commandCount() == 0) { d.published.clear(); return; }
    // The surface is in device px at the renderer's current scale; the box
    // (and the compositor quad sampling it) stay in CSS px.
    DeviceScale ds;
    ds.render = renderer->deviceScale();
    int bw = ds.toDevice(std::max(1, d.boxW)), bh = ds.toDevice(std::max(1, d.boxH));
    if (d.surfW != bw || d.surfH != bh) {
        d.spare.reset();
        d.surfW = bw; d.surfH = bh;
    } else if (!d.recorded.needsReplay && d.published.generation() > 0) {
        return;  // recorded as before and drawn at this size: what is published stands
    }
    d.recorded.needsReplay = false;
    renderer->fitLayerSurface(d.surface, bw, bh);
    if (!d.surface) { d.published.clear(); return; }
    auto prev = renderer->switchSurface(d.surface.surface);
    replayBufferWithInlineCanvas(renderer, d.cmdBuffer);
    renderer->switchSurface(prev);
    // The compositor reads what is published, never the surface being drawn:
    // the GPU image once the frame's work is submitted.
    renderer->afterSubmit([&published = d.published, image = d.surface.image]() mutable {
        published.publish(std::move(image));
    });
    std::swap(d.surface, d.spare);
}

std::vector<uint8_t> captureSubDoc(SubDocRef d, render::SkiaRenderer* skia,
                                   int& outW, int& outH) {
    outW = 0;
    outH = 0;
    if (d.cmdBuffer.commandCount() == 0) return {};
    int w = std::max(1, d.boxW), h = std::max(1, d.boxH);

    render::LayerSurface surf = skia->createLayerSurface(w, h);
    if (!surf.surface) return {};
    // capture() hands back CSS-px pixels whatever the display scale.
    const float prevScale = skia->deviceScale();
    skia->setDeviceScale(1.0f);
    auto prev = skia->switchSurface(surf.surface);
    if (auto* c = skia->getCanvas()) c->clear(SK_ColorTRANSPARENT);

    replayBufferWithInlineCanvas(skia, d.cmdBuffer);
    // Switching away applies (on the GPU, also finishes) what was drawn.
    skia->switchSurface(prev);
    skia->setDeviceScale(prevScale);

    std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
    SkImageInfo info = SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    {
        render::SkiaGpu::Lock lock = skia->skiaGpu()->lock();
        if (!surf.surface->readPixels(info, pixels.data(), w * 4, 0, 0)) pixels.clear();
    }
    skia->releaseLayerSurface(surf);

    if (pixels.empty()) return {};
    outW = w;
    outH = h;
    return pixels;
}

void teardownSubDoc(SubDocRef d) {
    if (d.document) {
        dom::Document* doc = d.document.get();
        bro::bronze_host::clearHostTimersForDocument(doc);
        bro::bronze_host::clearHostAnimationFramesForDocument(doc);
        bro::bronze_host::clearHostElementsForDocument(doc);
        bro::bronze_host::destroyCompartmentForDocument(doc);
        bro::bronze_host::clearHostDocument(doc);
    }
    d.animations.clear();  // their records name its elements
    d.document.reset();
}

} // namespace bro::engine
