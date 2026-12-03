// Engine <iframe> sub-document hosting — embedded, isolated documents rendered
// into an <iframe> element's box. Structurally mirrors the system-panel
// sub-document mechanism (system_panels.cpp) but binds each sub-document to a
// DOM element in the app document and lays it out at that element's content box
// instead of an engine overlay slot. Each iframe is a full, isolated bro app:
// its own JS realm, DOM tree, timers, and canvas scenes.
//
// The build/teardown/record/replay machinery itself lives in sub_document.cpp,
// shared with secondary-window hosts (bro.window.open). What stays here is what
// is genuinely iframe-shaped: reconciliation against <iframe> elements, the
// element-box geometry, reload(), and the load event on the host element.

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

// Depth-first collect every <iframe> and <appview> element in a document
// subtree: both host a sub-document, each its own compartment.
static void collectIframes(dom::Element* el, std::vector<dom::Element*>& out) {
    if (!el) return;
    if (el->isFrameHost()) out.push_back(el);
    for (auto* child : el->childNodes()) {
        if (child->nodeType() == dom::NodeType::Element)
            collectIframes(static_cast<dom::Element*>(child), out);
    }
}

Engine::IframeDoc* Engine::iframeDocForElement(const dom::Element* el) {
    for (auto& d : iframeDocs_)
        if (el && d->element.get() == el) return d.get();
    return nullptr;
}

Engine::IframeDoc* Engine::iframeDocById(uint64_t id) {
    for (auto& d : iframeDocs_)
        if (d->id == id) return d.get();
    return nullptr;
}

// captureIframe() lives in engine_compositor.cpp, next to the record/replay
// helpers it reuses to render the sub-document synchronously on the main thread.

// Reconcile iframeDocs_ with the <iframe> elements currently in the app document.
void Engine::syncIframes() {
    if (!document_) return;

    std::vector<dom::Element*> frames;
    collectIframes(document_->documentElement(), frames);

    // Tear down sub-docs whose <iframe> element has left the tree.
    for (auto it = iframeDocs_.begin(); it != iframeDocs_.end();) {
        bool present = false;
        dom::Element* frameEl = (*it)->element.get();
        for (auto* f : frames) if (frameEl && f == frameEl) { present = true; break; }
        if (!present) {
            // Hand the GPU surface to its owning context before the IframeDoc
            // (and with it the surface) is destroyed on this thread — see
            // queueIframeSurfaceFree. Erasing it here would free it off its thread.
            queueIframeSurfaceFree(std::move((*it)->surface));
            queueIframeSurfaceFree(std::move((*it)->spare));
            teardownIframeDoc(it->get());
            it = iframeDocs_.erase(it);
        }
        else ++it;
    }

    // Forget load failures for elements that are gone. Also what keeps stale
    // Element* keys from accumulating as the DOM churns (addresses get reused).
    for (auto it = iframeLoadFailed_.begin(); it != iframeLoadFailed_.end();) {
        bool present = false;
        for (auto* f : frames) if (f == it->first) { present = true; break; }
        if (!present) it = iframeLoadFailed_.erase(it);
        else ++it;
    }
    for (auto it = stoppedIframes_.begin(); it != stoppedIframes_.end();) {
        bool present = false;
        for (auto* f : frames) if (f == *it) { present = true; break; }
        if (!present) it = stoppedIframes_.erase(it);
        else ++it;
    }

    // Create sub-docs for new src'd iframes.
    for (auto* f : frames) {
        std::string src = f->getAttribute("src");
        if (src.empty()) continue;
        if (iframeDocForElement(f)) continue;
        if (stoppedIframes_.count(f)) continue;  // an appview stopped by its page
        // Don't re-attempt a src that already failed. syncIframes runs on every
        // DOM structure change, so without this a single bad src re-hits the
        // filesystem and re-logs the error on every mutation, forever. An
        // explicit reload() or src= clears the record and does retry.
        auto failed = iframeLoadFailed_.find(f);
        if (failed != iframeLoadFailed_.end() && failed->second == src) continue;
        createIframeDoc(f, src);
        if (iframeDocForElement(f)) iframeLoadFailed_.erase(f);
        else iframeLoadFailed_[f] = src;
    }
}

// Catch a sub-document up with its <iframe> element's current content box.
// The box was previously refreshed only in recordIframeLayers(), and only for
// layout — the media viewport stayed frozen at whatever the element measured
// when the sub-doc was created, so resizing an <iframe> never re-evaluated the
// sub-document's CSS @media rules or its realm's matchMedia lists. This is the
// iframe counterpart of syncWindowHostBox().
void Engine::syncIframeBox(IframeDoc& d) {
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
    if (textMetrics_) {
        layout::ElementRefAdapter::setHoveredElement(d.hoveredElement.get());
        d.document->resolveStyles();
        d.document->performLayout(static_cast<float>(w), static_cast<float>(h),
                                  *textMetrics_);
        // Put the thread-local back on the host document's target — the next
        // host resolveStyles would do it anyway, but a sub-doc pass must not
        // leave :hover pointing into another document in between.
        layout::ElementRefAdapter::setHoveredElement(hoveredElement_.get());
    }

    // Per-realm innerWidth/innerHeight + a 'resize' event — the same bridge the
    // app realm gets in handleResize() and a secondary window gets in
    // syncWindowHostBox().
    dom::Event resizeEvt("resize", /*bubbles=*/false, /*cancelable=*/false);
    resizeEvt.setIsTrusted(true);
    dom::dispatchWindowEvent(d.document.get(), resizeEvt);
}

void Engine::syncAllIframeBoxes() {
    for (auto& d : iframeDocs_) syncIframeBox(*d);
}

void Engine::createIframeDoc(dom::Element* el, const std::string& srcAttr) {
    SubDocSource source = loadSubDocSource(manifest_.basePath, srcAttr,
                                           &assetMounts_, "iframe");
    if (!source.ok) return;

    auto doc = std::make_unique<IframeDoc>();
    IframeDoc* dp = doc.get();
    dp->element.assign(el->document(), el);
    dp->id = nextIframeId_++;
    dp->src = source.resolvedSrc;

    // Content-box size from the laid-out <iframe> element (fallback 300x150).
    auto& lbox = el->layoutBox();
    dp->boxW = lbox.contentRect.width  > 0 ? static_cast<int>(lbox.contentRect.width)  : 300;
    dp->boxH = lbox.contentRect.height > 0 ? static_cast<int>(lbox.contentRect.height) : 150;

    SubDocRef ref = iframeSubDoc(*dp);
    buildSubDocDocument(ref, source, effectiveColorScheme(), deviceScale_.ratio,
                        [this] { return clock_.now(); });
    if (std::string url = appUrlForPath(source.resolvedSrc); !url.empty())
        ref.document->setUrl(url + source.urlSuffix);

    // Register before finishSubDocLoad so element hooks resolve.
    iframeDocs_.push_back(std::move(doc));
    el->setIframeDoc(dp, dp->id);

    runSubDocScripts(ref, source, this, /*isChild=*/true);

    finishSubDocLoad(ref, source, renderer_.get(), audioEngineSource(), *textMetrics_);

    LOG_INFO("iframe: loaded sub-document '%s' (%dx%d, id=%llu)",
             source.appDir.c_str(), dp->boxW, dp->boxH,
             static_cast<unsigned long long>(dp->id));

    // Fire a non-bubbling "load" event on the host-side <iframe> element once the
    // sub-document is parsed and laid out.
    dom::Event loadEvent("load", /*bubbles=*/false, /*cancelable=*/false);
    dom::dispatchDomEvent(el, loadEvent);
}

// Request an <iframe>'s sub-document be reloaded from its current src. This is
// the create→look→refine hook — host code rewrites the embedded app's files,
// then reload() to re-render them. Called from JS (iframe.reload() / src=), so
// it only QUEUES: tearing the sub-document down here would free JS/DOM/canvas
// state the raster thread may be mid-replay on (replayIframeLayers), a
// use-after-free. processPendingIframeReloads() does the real work at the
// raster-idle point in the frame loop.
void Engine::reloadIframe(dom::Element* el) {
    if (!el) return;
    if (std::find(pendingIframeReloads_.begin(), pendingIframeReloads_.end(), el)
        == pendingIframeReloads_.end())
        pendingIframeReloads_.push_back(el);
    // Ensure a frame runs and reaches the isRasterIdle block that drains the
    // queue (the host document may otherwise be idle).
    uiDirty_ = true;
}

// An <appview>'s stop() and start(): queued like a reload, since the teardown
// must wait for the raster-idle drain as a reload's does.
void Engine::stopIframe(dom::Element* el) {
    if (!el) return;
    stoppedIframes_.insert(el);
    reloadIframe(el);
}

void Engine::startIframe(dom::Element* el) {
    if (!el) return;
    stoppedIframes_.erase(el);
    reloadIframe(el);
}

bool Engine::iframeStopped(const dom::Element* el) const {
    return stoppedIframes_.count(const_cast<dom::Element*>(el)) != 0;
}

bool Engine::reloadIframeForDocument(const dom::Document* doc) {
    if (!doc) return false;
    for (auto& d : iframeDocs_) {
        if (d && d->document.get() == doc) {
            dom::Element* frameEl = d->element.get();
            if (!frameEl) return false;
            reloadIframe(frameEl);
            return true;
        }
    }
    return false;
}

IframeDoc* Engine::iframeForDocument(const dom::Document* doc) {
    if (!doc) return nullptr;
    for (auto& d : iframeDocs_) {
        if (d && d->document.get() == doc) return d.get();
    }
    return nullptr;
}

bool Engine::isIframeDocument(const dom::Document* doc) const {
    if (!doc) return false;
    for (auto& d : iframeDocs_) {
        if (d && d->document.get() == doc) return true;
    }
    return false;
}

// Drain queued iframe reloads: tear each sub-document down and rebuild it from
// src. MUST run only at the raster-idle point in the frame loop (next to
// recordIframeLayers) — it mutates iframeDocs_ and frees sub-doc state.
void Engine::processPendingIframeReloads() {
    if (pendingIframeReloads_.empty()) return;
    std::vector<dom::Element*> reloads;
    reloads.swap(pendingIframeReloads_);
    for (dom::Element* el : reloads) {
        if (!el) continue;
        std::string src = el->getAttribute("src");
        // A frame its document navigated loads that page.
        if (auto nav = iframeNavigations_.find(el); nav != iframeNavigations_.end()) {
            src = nav->second;
            iframeNavigations_.erase(nav);
        }
        // An explicit reload()/src= is a request to retry, so drop any record of
        // a previous failure for this element.
        iframeLoadFailed_.erase(el);
        // Salvage the existing layer surface across the reload: the raster
        // thread may be the one drawing into it, so it is not released here.
        // Hand it to the rebuilt sub-doc; replayIframeLayers resizes it if the
        // box changed, and keeping its published frame means the preview shows the old frame
        // until the new one paints instead of flashing blank.
        render::LayerSurface salvaged, salvagedSpare;
        int salvagedW = 0, salvagedH = 0;
        render::SkiaImageRef salvagedGpuFrame;
        bool haveSalvage = false;
        for (auto it = iframeDocs_.begin(); it != iframeDocs_.end(); ++it) {
            if (el && (*it)->element.get() == el) {
                salvaged = std::move((*it)->surface);
                salvagedSpare = std::move((*it)->spare);
                salvagedW = (*it)->surfW;
                salvagedH = (*it)->surfH;
                salvagedGpuFrame = (*it)->published.gpu();
                haveSalvage = true;
                teardownIframeDoc(it->get());
                iframeDocs_.erase(it);
                break;
            }
        }
        // A stopped appview is torn down and stays down until start().
        if (stoppedIframes_.count(el)) src.clear();
        if (!src.empty()) {
            createIframeDoc(el, src);
            // Record a failed rebuild so syncIframes doesn't immediately retry it
            // on the next DOM mutation.
            if (!iframeDocForElement(el)) iframeLoadFailed_[el] = src;
        }
        if (!haveSalvage) continue;
        // Hand the surface to the rebuilt sub-doc — or, if there is no rebuilt
        // sub-doc (empty src, or createIframeDoc bailed on a missing/broken
        // app), give it back to the raster thread to destroy. Dropping it here
        // would release a Skia GPU surface off its thread.
        if (IframeDoc* nd = src.empty() ? nullptr : iframeDocForElement(el)) {
            nd->surface = std::move(salvaged);
            nd->spare = std::move(salvagedSpare);
            nd->surfW = salvagedW;
            nd->surfH = salvagedH;
            if (salvagedGpuFrame) nd->published.publish(std::move(salvagedGpuFrame));
        } else {
            queueIframeSurfaceFree(std::move(salvaged));
            queueIframeSurfaceFree(std::move(salvagedSpare));
        }
    }
}

// Main thread, raster-idle only. See the header for why an iframe surface is
// released on the raster thread. Secondary-window hosts route their surfaces
// through the same queue.
void Engine::queueIframeSurfaceFree(render::LayerSurface&& surf) {
    if (!surf.surface) return;
    iframeSurfaceFrees_.push_back(std::move(surf));
}

// Raster thread.
void Engine::drainIframeSurfaceFrees(render::SkiaRenderer* renderer) {
    if (iframeSurfaceFrees_.empty()) return;
    if (renderer) {
        for (auto& s : iframeSurfaceFrees_) renderer->releaseLayerSurface(s);
    }
    iframeSurfaceFrees_.clear();
}

// Advance each iframe sub-document's timers + requestAnimationFrame callbacks,
// and report whether any sub-document needs (re)recording this frame. Iframe
// activity has no other path to uiDirty_ (the host document may be idle while a
// preview animates or was just reloaded), so surface it here — otherwise the
// compositor never records the sub-doc and it publishes no frame, giving a
// blank preview and a null iframe.capture().
bool Engine::tickIframes(double nowMs) {
    if (iframeDocs_.empty()) return false;
    bool active = false;
    for (auto& d : iframeDocs_) {
        if (tickSubDoc(iframeSubDoc(*d), nowMs)) active = true;
    }
    return active;
}

// Tear down one iframe sub-document. Destroy order mirrors destroySystemPanels:
// timers → document. canvasScenes (a member, declared before `document`)
// destruct when the owning IframeDoc unique_ptr is finally erased.
//
// Deliberately does NOT touch doc->surface: it belongs to whichever thread
// replayed the sub-doc, which is not necessarily this thread's (see
// queueIframeSurfaceFree). Both callers already account for it —
// processPendingIframeReloads moves the surface out first, and destroyAllIframes
// runs from ~Engine() after the surfaces have been released on their owning
// context (the raster thread's exit cleanup windowed; ~Engine() itself, via the
// main renderer, headless).
void Engine::teardownIframeDoc(IframeDoc* doc) {
    if (!doc) return;
    if (dom::Element* frameEl = doc->element.get()) frameEl->setIframeDoc(nullptr, 0);
    teardownSubDoc(iframeSubDoc(*doc));
}

void Engine::destroyAllIframes() {
    for (auto& d : iframeDocs_) teardownIframeDoc(d.get());
    iframeDocs_.clear();
}

} // namespace bro::engine
