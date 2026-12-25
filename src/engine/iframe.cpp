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
#include "render/surface.h"
#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/sub_document.h"
#include "engine/app_loader.h"
#include "util/log.h"
#include "util/object_url.h"
#include "layout/box.h"
#include "layout/shaped_text_metrics.h"
#include "layout/element_ref_adapter.h"
#include "render/renderer.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/control_state.h"
#include "dom/embedded_content.h"
#include "dom/shadow_root.h"
#include "engine/host_runtime_bridge.h"
#include "engine/window_host.h"
#include "render/image_source.h"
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

// Depth-first collect every element of a document subtree that hosts a
// sub-document (Element::isFrameHost), each its own compartment.
void collectFrames(dom::Element* el, std::vector<dom::Element*>& out) {
    if (!el) return;
    if (el->isFrameHost()) out.push_back(el);
    if (dom::ShadowRoot* shadow = el->shadowRoot()) {
        for (auto* child : shadow->childNodes())
            if (child->nodeType() == dom::NodeType::Element) collectFrames(static_cast<dom::Element*>(child), out);
    }
    for (auto* child : el->childNodes()) {
        if (child->nodeType() == dom::NodeType::Element)
            collectFrames(static_cast<dom::Element*>(child), out);
    }
}

bool isIframe(const dom::Element* el) { return el->tagName() == "iframe" || el->tagName() == "IFRAME"; }
bool isAppView(const dom::Element* el) { return el->tagName() == "appview" || el->tagName() == "APPVIEW"; }

// What marks a source as an <iframe>'s srcdoc rather than its src: no URL
// has a NUL in it.
const std::string kSrcdoc("srcdoc\0", 7);

// What a frame element says it shows: an <iframe>'s srcdoc over its src.
std::string frameKey(const dom::Element* el) {
    if (isIframe(el) && el->hasAttribute("srcdoc")) return kSrcdoc + el->getAttribute("srcdoc");
    return el->frameSource();
}

bool isBlank(const std::string& key) {
    return key.empty() || (key.compare(0, 11, "about:blank") == 0 &&
                           (key.size() == 11 || key[11] == '?' || key[11] == '#'));
}

// Whether an <embed> is in the fallback of an <object> that shows its data.
bool hidden(const dom::Element* el) { return dom::isEmbedTag(el->tagName()) && dom::insideShownObject(el); }

// A page's URL less its fragment, or its file for one outside the app's
// folder; "" for srcdoc and blank pages, which are of no address.
std::string pageOf(const Engine& engine, const SubDocSource& source) {
    if (source.resolvedSrc.rfind("about:", 0) == 0) return {};
    std::string page = util::isInlineURL(source.resolvedSrc) ? std::string() : engine.appUrlForPath(source.resolvedSrc);
    if (page.empty()) page = source.resolvedSrc;
    return page + source.urlSuffix.substr(0, source.urlSuffix.find('#'));
}

std::string basePathOf(const Engine& engine, const dom::Document* doc) {
    return doc == engine.document() ? engine.manifest().basePath : doc->basePath();
}

}  // namespace

bool Iframes::refused(const dom::Element* el, const std::string& page) const {
    int depth = 0;
    const dom::Document* doc = el->document();
    for (const IframeDoc* d = forDocument(doc); d; d = forDocument(doc)) {
        const dom::Element* frameEl = d->element.get();
        if (!frameEl) return true;
        // An app the page runs with less than it has itself cannot run others,
        // whose prompts it would answer.
        if (isAppView(frameEl) && isAppView(el)) {
            LOG_WARN("appview: an <appview> inside an <appview> does not run");
            return true;
        }
        if (++depth >= 16 || (!page.empty() && d->page == page)) {
            LOG_WARN("iframe: '%s' is not loaded inside itself", page.c_str());
            return true;
        }
        doc = frameEl->document();
    }
    if (page.empty() || doc != engine_.document()) return false;
    const std::string& top = engine_.pageUrl();
    if (page != top.substr(0, top.find('#'))) return false;
    LOG_WARN("iframe: '%s' is not loaded inside itself", page.c_str());
    return true;
}

// At the frame elements, once each sub-document is parsed and laid out. A
// listener may make another frame load at once (ensure), whose `load` follows.
void Iframes::fireLoads(const dom::Document* host) {
    if (!host && busy_ > 0) return;
    for (int round = 0; round < 64 && !loads_.empty(); ++round) {
        std::vector<dom::ElementHandle> due;
        std::erase_if(loads_, [&](const dom::ElementHandle& h) {
            const dom::Element* el = h.get();
            if (el && host && el->document() != host) return false;
            if (el) due.push_back(h);
            return true;
        });
        if (due.empty()) return;
        for (const dom::ElementHandle& h : due) {
            dom::Element* el = h.get();
            if (!el || !dom::isConnected(el)) continue;
            dom::Event loadEvent("load", /*bubbles=*/false, /*cancelable=*/false);
            loadEvent.setIsTrusted(true);
            dom::dispatchDomEvent(el, loadEvent);
        }
    }
}

// The recordings a frame's is drawn into, on up to the page's own.
void Iframes::forgetRecordingsOf(uint64_t id) {
    const auto draws = [id](const SubDocRecord& r) {
        return std::any_of(r.layers.begin(), r.layers.end(), [id](const SubDocRecord::Layer& layer) {
            const auto* s = std::get_if<render::IframeLayerSource>(&layer.source);
            return s && s->docId == id;
        });
    };
    const auto forget = [](SubDocRecord& r, render::CommandBuffer& commands) {
        commands.clear();
        r.paint.reset();
        r.layers.clear();
        r.done = false;
        r.needsReplay = true;
        ++r.serial;
    };
    for (auto& d : docs_) {
        if (!draws(d->recorded)) continue;
        forget(d->recorded, d->cmdBuffer);
        forgetRecordingsOf(d->id);
    }
    for (auto& h : engine_.windowHosts().all())
        if (h && draws(h->recorded)) forget(h->recorded, h->cmdBuffer);
}

void Iframes::remove(IframeDoc* doc) {
    removeFramesOf(doc->document.get());
    forgetRecordingsOf(doc->id);
    teardown(doc);
    std::erase_if(docs_, [doc](const auto& d) { return d.get() == doc; });
}

void Iframes::removeFramesOf(const dom::Document* doc) {
    if (!doc) return;
    const auto next = [&]() -> IframeDoc* {
        for (auto& d : docs_)
            if (const dom::Element* el = d->element.get(); el && el->document() == doc) return d.get();
        return nullptr;
    };
    while (IframeDoc* d = next()) remove(d);
}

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
    bool due = syncNeeded_ || !loads_.empty();
    for (auto& d : docs_) due = due || (d->document && d->document->isStructureDirty());
    for (auto& h : engine_.windowHosts().all()) due = due || (h && h->document && h->document->isStructureDirty());
    if (due) sync();
}

void Iframes::syncDocument(dom::Document* doc) {
    if (!doc) return;
    engine_.impl_->quiesceRasterForCapture();
    std::vector<dom::Element*> frames;
    collectFrames(doc->documentElement(), frames);
    std::vector<dom::ElementHandle> wanted;
    wanted.reserve(frames.size());
    for (dom::Element* f : frames) wanted.emplace_back(doc, f);
    for (const dom::ElementHandle& handle : wanted)
        if (dom::Element* f = handle.get()) loadFrame(f);
    fireLoads(doc);
}

void Iframes::sync() {
    dom::Document* appDoc = engine_.document();
    if (!appDoc) return;
    syncNeeded_ = busy_ > 0;
    if (busy_ > 0) return;

    // Tear down sub-docs whose frame element has left its document, with the
    // frames in them.
    for (size_t i = 0; i < docs_.size();) {
        const dom::Element* el = docs_[i]->element.get();
        if (el && dom::isConnected(el) && el->isFrameHost() && !hidden(el)) {
            ++i;
            continue;
        }
        remove(docs_[i].get());
        i = 0;
    }

    std::vector<dom::Element*> frames;
    collectFrames(appDoc->documentElement(), frames);
    for (auto& h : engine_.windowHosts().all())
        if (h && h->document && !h->pendingClose) collectFrames(h->document->documentElement(), frames);
    for (auto& d : docs_)
        if (d->document) collectFrames(d->document->documentElement(), frames);

    std::unordered_set<uint64_t> liveIds;
    liveIds.reserve(frames.size());
    for (const dom::Element* f : frames) liveIds.insert(f->nodeId());

    // Forget load failures, navigations, and stops of elements that left the tree.
    std::erase_if(loadFailed_, [&](const auto& kv) { return liveIds.count(kv.first) == 0; });
    std::erase_if(navigations_, [&](const auto& kv) { return liveIds.count(kv.first) == 0; });
    std::erase_if(stopped_, [&](uint64_t id) { return liveIds.count(id) == 0; });
    std::erase_if(held_, [&](const auto& kv) { return liveIds.count(kv.first) == 0; });

    // Create sub-docs for new src'd frames. By handle: a frame's scripts and
    // its load event may take the others out of the page.
    std::vector<dom::ElementHandle> wanted;
    wanted.reserve(frames.size());
    for (dom::Element* f : frames) wanted.emplace_back(f->document(), f);
    for (const dom::ElementHandle& handle : wanted)
        if (dom::Element* f = handle.get()) loadFrame(f);
    processPendingReloads();  // the frames given another source
    fireLoads();
}

void Iframes::loadFrame(dom::Element* f) {
    const uint64_t id = f->nodeId();
    const std::string src = frameKey(f);
    if (const IframeDoc* d = forElement(f)) {
        if (d->attribute != src) reload(f);  // given another source by its attribute
        return;
    }
    if ((src.empty() && !isIframe(f)) || !dom::isConnected(f)) return;
    // An <object>'s fallback loads once the object's own data has not,
    // which the frames before this one in the tree have settled.
    if (!f->isFrameHost() || hidden(f)) return;
    if (stopped_.count(id)) return;  // an appview stopped by its page
    // Don't re-attempt a src that already failed. sync runs on every DOM
    // structure change, so without this a single bad src re-hits the
    // filesystem and re-logs the error on every mutation, forever. An
    // explicit reload() or src= clears the record and does retry.
    if (auto failed = loadFailed_.find(id); failed != loadFailed_.end() && failed->second == src) return;
    if (navigations_.count(id)) return;  // its queued reload loads that
    std::erase_if(pendingReloads_, [f](const dom::ElementHandle& h) { return h.get() == f; });
    const dom::ElementHandle handle(f->document(), f);
    create(f, src);
    if (!handle.get() || forElement(f)) loadFailed_.erase(id);
    else loadFailed_[id] = src;
}

// The media viewport follows the box too, so resizing a frame re-evaluates
// the sub-document's @media rules and its realm's matchMedia lists. The
// counterpart of WindowHosts::syncBox.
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
    if (layout::ShapedTextMetrics* metrics = engine_.textMetrics()) {
        layout::ElementRefAdapter::setHoveredElement(d.hoveredElement.get());
        d.document->resolveStyles();
        d.document->performLayout(static_cast<float>(w), static_cast<float>(h), *metrics);
        // Put the thread-local back on the host document's target: a sub-doc
        // pass must not leave :hover pointing into another document.
        layout::ElementRefAdapter::setHoveredElement(engine_.hoveredElement());
    }

    // Per-realm innerWidth/innerHeight + a 'resize' event: the same bridge the
    // app realm gets in handleResize() and a secondary window gets in
    // WindowHosts::syncBox().
    dom::Event resizeEvt("resize", /*bubbles=*/false, /*cancelable=*/false);
    resizeEvt.setIsTrusted(true);
    dom::dispatchWindowEvent(d.document.get(), resizeEvt);
}

void Iframes::syncAllBoxes() {
    // By index: a resize listener may load another (ensure).
    for (size_t i = 0; i < docs_.size(); ++i) syncBox(*docs_[i]);
}

void Iframes::holdSource(const dom::Element* el) {
    if (!el || !el->isFrameHost()) return;
    const std::string& src = el->frameSource();
    if (!util::isObjectURL(src)) {
        held_.erase(el->nodeId());
        return;
    }
    if (auto data = util::lookupObjectURL(src)) held_[el->nodeId()] = {src, std::move(data)};
}

void Iframes::create(dom::Element* el, const std::string& srcAttr) {
    std::shared_ptr<const util::ObjectURLData> bytes;
    if (auto it = held_.find(el->nodeId()); it != held_.end()) {
        if (it->second.url == srcAttr) bytes = std::move(it->second.data);
        held_.erase(it);
    }
    dom::Document* const host = el->document();
    const dom::ElementHandle handle(host, el);
    const bool iframe = isIframe(el);
    if (iframe && isBlank(srcAttr)) {  // its document is made when it is asked for (ensure)
        loads_.push_back(handle);
        return;
    }
    // An <appview> is another app, named by its folder; the page's own bytes
    // are not one.
    if (util::isObjectURL(srcAttr) && isAppView(el)) {
        LOG_WARN("appview: a blob: URL is not an app");
        return;
    }
    if (isAppView(el) && refused(el, {})) return;
    // What it names is read as the document it is in would read it: a frame
    // in an appview has the appview's grants, not the page's.
    SubDocSource source;
    const std::string basePath = basePathOf(engine_, host);
    engine_.hostBridge().runAsDocument(engine_, host, [&] {
        source = iframe && srcAttr.rfind(kSrcdoc, 0) == 0
                     ? srcdocSource(basePath, srcAttr.substr(kSrcdoc.size()), &engine_.assetMounts())
                     : loadSubDocSource(basePath, srcAttr, &engine_.assetMounts(), "iframe", std::move(bytes));
    });
    const bool embed = dom::isEmbedTag(el->tagName());
    if (!source.ok || refused(el, pageOf(engine_, source))) {
        if (iframe) loads_.push_back(handle);  // a frame whose page failed has loaded an error
        // An <object> shows its children instead.
        if (embed) {
            el->setFailedFrameSource(el->frameSource());
            el->markStructureDirty();
            const std::string& tag = el->tagName();
            if (tag == "object" || tag == "OBJECT") el->document()->queueElementEvent(el, "error");
            engine_.requestPresent();
        }
        return;
    }
    if (embed) {
        // A picture fills the box, which is of its natural size unless told.
        int w = 0, h = 0, orientation = 1;
        bool isSvg = false;
        if (source.image || source.xmlType == "image/svg+xml")
            render::probeImageSource(render::resolveImageSource(source.resolvedSrc, source.manifest.basePath), w, h,
                                     orientation, isSvg);
        el->setImageNaturalSize(srcAttr, w, h);
        if (source.image)
            source.html.insert(source.html.find("</style>"), " img { display: block; width: 100vw; height: 100vh; }");
    }
    show(el, source);
    loads_.push_back(handle);
}

void Iframes::ensure(dom::Element* el) {
    if (!el || !isIframe(el) || forElement(el) || !dom::isConnected(el)) return;
    if (!engine_.impl_->aotBuildDir_.empty()) return;  // compiling the app, not showing it
    const dom::ElementHandle handle(el->document(), el);
    // The raster thread walks the list of sub-documents this adds to.
    engine_.impl_->quiesceRasterForCapture();
    const uint64_t id = el->nodeId();
    std::erase_if(pendingReloads_, [el](const dom::ElementHandle& h) { return h.get() == el; });
    std::string key = frameKey(el);
    const auto settled = loadFailed_.find(id);
    bool load = settled == loadFailed_.end() || settled->second != key;
    if (auto nav = navigations_.find(id); nav != navigations_.end()) {
        key = std::move(nav->second);
        navigations_.erase(nav);
        load = true;
    }
    if (load) {
        loadFailed_.erase(id);
        create(el, key);
        if (!handle.get()) return;  // its own scripts took it out
        if (!forElement(el)) loadFailed_[id] = frameKey(el);
    }
    if (!forElement(el)) {
        SubDocSource blank = blankSource(basePathOf(engine_, el->document()));
        show(el, blank);
    }
    syncNeeded_ = true;  // the next frame fires its load
    engine_.requestPresent();
}

void Iframes::show(dom::Element* el, SubDocSource& source) {
    struct Busy {
        int& n;
        explicit Busy(int& count) : n(count) { ++n; }
        ~Busy() { --n; }
    } busy(busy_);
    engine_.flushLayoutForRead(el->document());  // the box it is laid out at

    auto doc = std::make_unique<IframeDoc>();
    IframeDoc* dp = doc.get();
    dp->element.assign(el->document(), el);
    dp->id = nextId_++;
    dp->src = source.resolvedSrc;
    dp->page = pageOf(engine_, source);
    dp->attribute = frameKey(el);
    dp->image = source.image;

    // Content-box size from the laid-out frame element (fallback 300x150).
    auto& lbox = el->layoutBox();
    dp->boxW = lbox.contentRect.width  > 0 ? static_cast<int>(lbox.contentRect.width)  : 300;
    dp->boxH = lbox.contentRect.height > 0 ? static_cast<int>(lbox.contentRect.height) : 150;

    SubDocRef ref = dp->subDoc();
    Engine& engine = engine_;
    buildSubDocDocument(ref, source, engine.effectiveColorScheme(), engine.viewerPrefs(), engine.displayScale(),
                        [&engine] { return engine.clock().now(); });
    if (!dp->page.empty() && !util::isInlineURL(source.resolvedSrc)) {
        if (std::string url = engine.appUrlForPath(source.resolvedSrc); !url.empty())
            ref.document->setUrl(url + source.urlSuffix);
    }

    // Register before finishSubDocLoad so element hooks resolve.
    docs_.push_back(std::move(doc));
    el->setIframeDoc(dp, dp->id);
    el->markPaintDirty();  // it is a layer now, in a document that may be still

    runSubDocScripts(ref, source, &engine, /*isChild=*/true);

    // (Not for an app its own scripts already had stopped.)
    engine.hostBridge().runAsDocument(engine, ref.document.get(), [&] {
        finishSubDocLoad(ref, source, engine.renderer(), engine.audioEngineSource(), *engine.textMetrics());
    });

    LOG_INFO("iframe: loaded sub-document '%s' (%dx%d, id=%llu)",
             source.appDir.c_str(), dp->boxW, dp->boxH,
             static_cast<unsigned long long>(dp->id));
}

// The create→look→refine hook: host code rewrites the embedded app's files,
// then reload() re-renders them. Called from JS (iframe.reload() / src=), so it
// only QUEUES: tearing the sub-document down here would free JS/DOM/canvas
// state the raster thread may be mid-replay on (replayIframeLayers), a
// use-after-free.
void Iframes::reload(dom::Element* el) {
    if (!el) return;
    const bool already = std::any_of(pendingReloads_.begin(), pendingReloads_.end(),
                                     [el](const dom::ElementHandle& h) { return h.get() == el; });
    if (!already) pendingReloads_.emplace_back(el->document(), el);
    // A frame runs and reaches the raster-idle point that drains the queue
    // (the host document may otherwise be idle).
    engine_.requestPresent();
}

void Iframes::stop(dom::Element* el) {
    if (!el) return;
    stopped_.insert(el->nodeId());
    reload(el);
}

void Iframes::start(dom::Element* el) {
    if (!el) return;
    stopped_.erase(el->nodeId());
    reload(el);
}

bool Iframes::stopped(const dom::Element* el) const {
    return el && stopped_.count(el->nodeId()) != 0;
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
    navigations_[el->nodeId()] = std::move(src);
    reload(el);
}

// MUST run only at the raster-idle point in the frame loop (next to
// recordIframeLayers): it mutates docs_ and frees sub-doc state.
void Iframes::processPendingReloads() {
    if (pendingReloads_.empty() || busy_ > 0) return;
    std::vector<dom::ElementHandle> reloads;
    reloads.swap(pendingReloads_);
    for (const dom::ElementHandle& handle : reloads) {
        dom::Element* el = handle.get();
        if (!el) continue;
        const uint64_t id = el->nodeId();
        std::string src = frameKey(el);
        // A frame its document navigated loads that page.
        if (auto nav = navigations_.find(id); nav != navigations_.end()) {
            src = nav->second;
            navigations_.erase(nav);
        }
        // An explicit reload()/src= is a request to retry, so drop any record
        // of a previous failure for this element.
        loadFailed_.erase(id);
        // Salvage the existing layer surface across the reload: the raster
        // thread may be the one drawing into it. The rebuilt sub-doc gets it (replayIframeLayers resizes it if the
        // box changed), and keeping its published frame means the preview
        // shows the old frame until the new one paints instead of flashing.
        render::LayerSurface salvaged, salvagedSpare;
        int salvagedW = 0, salvagedH = 0;
        render::LayerSurface salvagedFrame;
        bool haveSalvage = false;
        if (IframeDoc* old = forElement(el)) {
            salvaged = std::move(old->surface);
            salvagedSpare = std::move(old->spare);
            salvagedW = old->surfW;
            salvagedH = old->surfH;
            salvagedFrame = old->published.surface();
            haveSalvage = true;
            remove(old);
        }
        // A stopped appview (or detached element) is torn down and stays down.
        // So is an <embed> or <object> whose source is no longer one to show.
        const bool loads = !stopped_.count(id) && dom::isConnected(el) && el->isFrameHost() &&
                           (isIframe(el) || !src.empty());
        if (loads) {
            create(el, src);
            // A failed rebuild is recorded so sync does not retry it on the
            // next DOM mutation: by what the element names, which is what
            // sync compares, wherever its document navigated to.
            if (!handle.get()) continue;  // its own scripts took it out
            if (!forElement(el)) loadFailed_[id] = frameKey(el);
        }
        if (!haveSalvage) continue;
        if (IframeDoc* nd = loads ? forElement(el) : nullptr) {
            nd->surface = std::move(salvaged);
            nd->spare = std::move(salvagedSpare);
            nd->surfW = salvagedW;
            nd->surfH = salvagedH;
            if (salvagedFrame) nd->published.publish(std::move(salvagedFrame));
        }
    }
    fireLoads();
}

// Iframe activity has no other path to a frame (the host document may be idle
// while a preview animates or was just reloaded), so it is reported here:
// otherwise the compositor never records the sub-doc and it publishes no
// frame, giving a blank preview and a null iframe.capture().
bool Iframes::tick(double nowMs) {
    bool active = syncNeeded_ || !loads_.empty();
    // By index: a listener may load another (ensure).
    for (size_t i = 0; i < docs_.size(); ++i)
        if (tickSubDoc(docs_[i]->subDoc(), nowMs)) active = true;
    return active;
}

// Destroy order mirrors SystemPanels::destroy: timers, then the document.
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
    engine_.impl_->releaseCanvasesOf(doc->document.get());
    teardownSubDoc(doc->subDoc());
}

void Iframes::destroyAll() {
    // The last made first: a frame before the one it is in.
    while (!docs_.empty()) remove(docs_.back().get());
}

void Iframes::reset() {
    destroyAll();
    pendingReloads_.clear();
    navigations_.clear();
    held_.clear();
    loadFailed_.clear();
    loads_.clear();
    syncNeeded_ = false;
}

} // namespace bro::engine
