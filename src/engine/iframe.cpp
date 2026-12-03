// <iframe> and <appview> sub-documents (iframe.h): embedded, isolated
// documents rendered into a frame element's box. Structurally they mirror the
// system panels (system_panels.cpp) but each is bound to an element of the app
// document and laid out at its content box.
//
// The build/teardown/record/replay machinery lives in sub_document.cpp, shared
// with secondary-window hosts (bro.window.open). What is here is what is
// frame-shaped: reconciliation against the frame elements, the element-box
// geometry, reload/stop/start, and the load event on the host element.

#include "engine/iframe.h"
#include "engine/engine.h"
#include "engine/sub_document.h"
#include "engine/app_loader.h"
#include "util/log.h"
#include "layout/box.h"
#include "layout/skia_text_metrics.h"
#include "layout/element_ref_adapter.h"
#include "render/renderer.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/node.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "canvas/canvas_scene.h"

#include <algorithm>

namespace bro::engine {

IframeDoc::IframeDoc() = default;
IframeDoc::~IframeDoc() = default;

SubDocRef IframeDoc::subDoc() {
    return SubDocRef{canvasScenes, document, hoveredElement, boxW, boxH, cmdBuffer,
                     surface, spare, surfW, surfH, published, recorded, animations};
}

namespace {

// Depth-first collect every <iframe> and <appview> element in a document
// subtree: both host a sub-document, each its own compartment.
void collectFrames(dom::Element* el, std::vector<dom::Element*>& out) {
    if (!el) return;
    if (el->isFrameHost()) out.push_back(el);
    for (auto* child : el->childNodes()) {
        if (child->nodeType() == dom::NodeType::Element)
            collectFrames(static_cast<dom::Element*>(child), out);
    }
}

}  // namespace

Iframes::Iframes(Engine& engine) : engine_(engine) {}
Iframes::~Iframes() = default;

IframeDoc* Iframes::forElement(const dom::Element* el) const {
    if (!el) return nullptr;
    for (auto& d : docs_)
        if (d->element.get() == el) return d.get();
    return nullptr;
}

IframeDoc* Iframes::byId(uint64_t id) const {
    for (auto& d : docs_)
        if (d->id == id) return d.get();
    return nullptr;
}

IframeDoc* Iframes::forDocument(const dom::Document* doc) const {
    if (!doc) return nullptr;
    for (auto& d : docs_)
        if (d && d->document.get() == doc) return d.get();
    return nullptr;
}

void Iframes::syncIfNeeded() {
    if (!syncNeeded_) return;
    sync();
    syncNeeded_ = false;
}

void Iframes::sync() {
    dom::Document* appDoc = engine_.document();
    if (!appDoc) return;

    std::vector<dom::Element*> frames;
    collectFrames(appDoc->documentElement(), frames);
    auto inTree = [&](const dom::Element* el) {
        return el && std::find(frames.begin(), frames.end(), el) != frames.end();
    };

    // Tear down sub-docs whose frame element has left the tree.
    for (auto it = docs_.begin(); it != docs_.end();) {
        if (inTree((*it)->element.get())) {
            ++it;
            continue;
        }
        // Hand the GPU surface to its owning context before the IframeDoc
        // (and with it the surface) is destroyed on this thread: erasing it
        // here would free it off its thread (Engine::queueLayerSurfaceFree).
        engine_.queueLayerSurfaceFree(std::move((*it)->surface));
        engine_.queueLayerSurfaceFree(std::move((*it)->spare));
        teardown(it->get());
        it = docs_.erase(it);
    }

    // Forget load failures and stops of elements that are gone; also what
    // keeps stale Element* keys from accumulating as the DOM churns
    // (addresses get reused).
    std::erase_if(loadFailed_, [&](const auto& kv) { return !inTree(kv.first); });
    std::erase_if(stopped_, [&](dom::Element* el) { return !inTree(el); });

    // Create sub-docs for new src'd frames.
    for (auto* f : frames) {
        std::string src = f->getAttribute("src");
        if (src.empty()) continue;
        if (forElement(f)) continue;
        if (stopped_.count(f)) continue;  // an appview stopped by its page
        // Don't re-attempt a src that already failed. sync runs on every DOM
        // structure change, so without this a single bad src re-hits the
        // filesystem and re-logs the error on every mutation, forever. An
        // explicit reload() or src= clears the record and does retry.
        auto failed = loadFailed_.find(f);
        if (failed != loadFailed_.end() && failed->second == src) continue;
        create(f, src);
        if (forElement(f)) loadFailed_.erase(f);
        else loadFailed_[f] = src;
    }
}

// The media viewport follows the box too, so resizing a frame re-evaluates
// the sub-document's @media rules and its realm's matchMedia lists. The
// counterpart of Engine::syncWindowHostBox.
void Iframes::syncBox(IframeDoc& d) {
    dom::Element* frameEl = d.element.get();
    if (!frameEl || !d.document) return;
    auto& lb = frameEl->layoutBox();
    // A not-yet-laid-out element measures 0; keep the creation-time fallback
    // rather than collapsing the sub-document to nothing.
    if (lb.contentRect.width <= 0 || lb.contentRect.height <= 0) return;
    int w = std::max(1, static_cast<int>(lb.contentRect.width));
    int h = std::max(1, static_cast<int>(lb.contentRect.height));
    if (w == d.boxW && h == d.boxH) return;
    d.boxW = w;
    d.boxH = h;

    d.document->setMediaViewport(static_cast<float>(w), static_cast<float>(h));
    d.document->markDirty();

    // Restyle + re-lay-out the sub-document here rather than waiting for the
    // next record pass. setMediaViewport rebuilt the cascade and left a restyle
    // pending; matchMedia delivery is gated on that pending flag, so a headless
    // flush() (which never records iframe layers) would otherwise never see the
    // change events. resolveStyles() consumes the flag.
    if (layout::SkiaTextMetrics* metrics = engine_.textMetrics()) {
        layout::ElementRefAdapter::setHoveredElement(d.hoveredElement.get());
        d.document->resolveStyles();
        d.document->performLayout(static_cast<float>(w), static_cast<float>(h), *metrics);
        // Put the thread-local back on the host document's target: a sub-doc
        // pass must not leave :hover pointing into another document.
        layout::ElementRefAdapter::setHoveredElement(engine_.hoveredElement());
    }

    // Per-realm innerWidth/innerHeight + a 'resize' event: the same bridge the
    // app realm gets in handleResize() and a secondary window gets in
    // syncWindowHostBox().
    dom::Event resizeEvt("resize", /*bubbles=*/false, /*cancelable=*/false);
    resizeEvt.setIsTrusted(true);
    dom::dispatchWindowEvent(d.document.get(), resizeEvt);
}

void Iframes::syncAllBoxes() {
    for (auto& d : docs_) syncBox(*d);
}

void Iframes::create(dom::Element* el, const std::string& srcAttr) {
    SubDocSource source = loadSubDocSource(engine_.manifest().basePath, srcAttr, &engine_.assetMounts(), "iframe");
    if (!source.ok) return;

    auto doc = std::make_unique<IframeDoc>();
    IframeDoc* dp = doc.get();
    dp->element.assign(el->document(), el);
    dp->id = nextId_++;
    dp->src = source.resolvedSrc;

    // Content-box size from the laid-out frame element (fallback 300x150).
    auto& lbox = el->layoutBox();
    dp->boxW = lbox.contentRect.width  > 0 ? static_cast<int>(lbox.contentRect.width)  : 300;
    dp->boxH = lbox.contentRect.height > 0 ? static_cast<int>(lbox.contentRect.height) : 150;

    SubDocRef ref = dp->subDoc();
    Engine& engine = engine_;
    buildSubDocDocument(ref, source, engine.effectiveColorScheme(), engine.displayScale(),
                        [&engine] { return engine.clock().now(); });
    if (std::string url = engine.appUrlForPath(source.resolvedSrc); !url.empty())
        ref.document->setUrl(url + source.urlSuffix);

    // Register before finishSubDocLoad so element hooks resolve.
    docs_.push_back(std::move(doc));
    el->setIframeDoc(dp, dp->id);

    runSubDocScripts(ref, source, &engine, /*isChild=*/true);

    finishSubDocLoad(ref, source, engine.renderer(), engine.audioEngineSource(), *engine.textMetrics());

    LOG_INFO("iframe: loaded sub-document '%s' (%dx%d, id=%llu)",
             source.appDir.c_str(), dp->boxW, dp->boxH,
             static_cast<unsigned long long>(dp->id));

    // A non-bubbling "load" event on the host-side frame element once the
    // sub-document is parsed and laid out.
    dom::Event loadEvent("load", /*bubbles=*/false, /*cancelable=*/false);
    dom::dispatchDomEvent(el, loadEvent);
}

// The create→look→refine hook: host code rewrites the embedded app's files,
// then reload() re-renders them. Called from JS (iframe.reload() / src=), so it
// only QUEUES: tearing the sub-document down here would free JS/DOM/canvas
// state the raster thread may be mid-replay on (replayIframeLayers), a
// use-after-free.
void Iframes::reload(dom::Element* el) {
    if (!el) return;
    if (std::find(pendingReloads_.begin(), pendingReloads_.end(), el) == pendingReloads_.end())
        pendingReloads_.push_back(el);
    // A frame runs and reaches the raster-idle point that drains the queue
    // (the host document may otherwise be idle).
    engine_.requestPresent();
}

void Iframes::stop(dom::Element* el) {
    if (!el) return;
    stopped_.insert(el);
    reload(el);
}

void Iframes::start(dom::Element* el) {
    if (!el) return;
    stopped_.erase(el);
    reload(el);
}

bool Iframes::stopped(const dom::Element* el) const {
    return stopped_.count(const_cast<dom::Element*>(el)) != 0;
}

bool Iframes::reloadForDocument(const dom::Document* doc) {
    IframeDoc* d = forDocument(doc);
    dom::Element* frameEl = d ? d->element.get() : nullptr;
    if (!frameEl) return false;
    reload(frameEl);
    return true;
}

void Iframes::navigate(dom::Element* el, std::string src) {
    if (!el) return;
    navigations_[el] = std::move(src);
    reload(el);
}

// MUST run only at the raster-idle point in the frame loop (next to
// recordIframeLayers): it mutates docs_ and frees sub-doc state.
void Iframes::processPendingReloads() {
    if (pendingReloads_.empty()) return;
    std::vector<dom::Element*> reloads;
    reloads.swap(pendingReloads_);
    for (dom::Element* el : reloads) {
        if (!el) continue;
        std::string src = el->getAttribute("src");
        // A frame its document navigated loads that page.
        if (auto nav = navigations_.find(el); nav != navigations_.end()) {
            src = nav->second;
            navigations_.erase(nav);
        }
        // An explicit reload()/src= is a request to retry, so drop any record
        // of a previous failure for this element.
        loadFailed_.erase(el);
        // Salvage the existing layer surface across the reload: the raster
        // thread may be the one drawing into it, so it is not released here.
        // The rebuilt sub-doc gets it (replayIframeLayers resizes it if the
        // box changed), and keeping its published frame means the preview
        // shows the old frame until the new one paints instead of flashing.
        render::LayerSurface salvaged, salvagedSpare;
        int salvagedW = 0, salvagedH = 0;
        render::SkiaImageRef salvagedGpuFrame;
        bool haveSalvage = false;
        for (auto it = docs_.begin(); it != docs_.end(); ++it) {
            if ((*it)->element.get() != el) continue;
            salvaged = std::move((*it)->surface);
            salvagedSpare = std::move((*it)->spare);
            salvagedW = (*it)->surfW;
            salvagedH = (*it)->surfH;
            salvagedGpuFrame = (*it)->published.gpu();
            haveSalvage = true;
            teardown(it->get());
            docs_.erase(it);
            break;
        }
        // A stopped appview is torn down and stays down until start().
        if (stopped_.count(el)) src.clear();
        if (!src.empty()) {
            create(el, src);
            // A failed rebuild is recorded so sync does not retry it on the
            // next DOM mutation.
            if (!forElement(el)) loadFailed_[el] = src;
        }
        if (!haveSalvage) continue;
        // The surface goes to the rebuilt sub-doc, or, without one, back to
        // the raster thread to destroy: dropping it here would release a Skia
        // GPU surface off its thread.
        if (IframeDoc* nd = src.empty() ? nullptr : forElement(el)) {
            nd->surface = std::move(salvaged);
            nd->spare = std::move(salvagedSpare);
            nd->surfW = salvagedW;
            nd->surfH = salvagedH;
            if (salvagedGpuFrame) nd->published.publish(std::move(salvagedGpuFrame));
        } else {
            engine_.queueLayerSurfaceFree(std::move(salvaged));
            engine_.queueLayerSurfaceFree(std::move(salvagedSpare));
        }
    }
}

// Iframe activity has no other path to a frame (the host document may be idle
// while a preview animates or was just reloaded), so it is reported here:
// otherwise the compositor never records the sub-doc and it publishes no
// frame, giving a blank preview and a null iframe.capture().
bool Iframes::tick(double nowMs) {
    bool active = false;
    for (auto& d : docs_)
        if (tickSubDoc(d->subDoc(), nowMs)) active = true;
    return active;
}

// Destroy order mirrors destroySystemPanels: timers, then the document.
// canvasScenes (a member declared before `document`) destruct when the owning
// IframeDoc is erased.
//
// Deliberately does NOT touch doc->surface: it belongs to whichever thread
// replayed the sub-doc. Both callers account for it: processPendingReloads
// moves the surface out first, and destroyAll runs after the surfaces were
// released on their owning context.
void Iframes::teardown(IframeDoc* doc) {
    if (!doc) return;
    if (dom::Element* frameEl = doc->element.get()) frameEl->setIframeDoc(nullptr, 0);
    teardownSubDoc(doc->subDoc());
}

void Iframes::destroyAll() {
    for (auto& d : docs_) teardown(d.get());
    docs_.clear();
}

void Iframes::reset() {
    destroyAll();
    pendingReloads_.clear();
    navigations_.clear();
    loadFailed_.clear();
    syncNeeded_ = false;
}

} // namespace bro::engine
