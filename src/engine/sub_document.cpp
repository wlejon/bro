#include "engine/engine_impl.h"
#include "render/surface_renderer.h"
#include "gfx/canvas.h"
// Shared sub-document core — see sub_document.h for why this is a set of free
// functions over a SubDocRef view rather than a common base struct.

#include "engine/sub_document.h"
#include "engine/iframe.h"

#include "engine/host_runtime_bridge.h"

#include "engine/default_styles.h"
#include "engine/app_loader.h"
#include "engine/page_source.h"
#include "engine/replaced_elements.h"
#include "engine/settings.h"
#include "util/log.h"
#include "util/object_url.h"
#include "util/string_utils.h"
#include "util/remote_asset.h"
#include "util/subresource_access.h"
#include "layout/box.h"
#include "layout/element_ref_adapter.h"
#include "layout/draw_traversal.h"
#include "layout/shaped_text_metrics.h"
#include "render/renderer.h"
#include "render/command_buffer.h"
#include "engine/device_scale.h"
#include "render/command_replayer.h"
#include "render/recording_renderer.h"
#include "dom/declarative_shadow.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/embedded_content.h"
#include "dom/node.h"
#include "dom/selected_content.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "canvas/canvas_scene.h"


#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace fs = std::filesystem;

namespace bro::engine {

dom::WebAnimationManager& Engine::webAnimationManagerFor(const dom::Document* doc) {
    if (doc && doc != impl_->document_.get()) {
        for (auto& d : impl_->iframes_->docs())
            if (d && d->document.get() == doc) return d->animations.web;
        for (auto& h : impl_->windowHosts_->all())
            if (h && h->document.get() == doc) return h->animations.web;
        for (auto& s : impl_->systemPanels_->docs())
            if (s.animations && s.document.get() == doc) return s.animations->web;
    }
    return impl_->webAnimationManager_;
}

dom::WebAnimationManager* Engine::webAnimationManagerOf(uint64_t id) {
    if (impl_->webAnimationManager_.find(id)) return &impl_->webAnimationManager_;
    for (auto& d : impl_->iframes_->docs())
        if (d && d->animations.web.find(id)) return &d->animations.web;
    for (auto& h : impl_->windowHosts_->all())
        if (h && h->animations.web.find(id)) return &h->animations.web;
    for (auto& s : impl_->systemPanels_->docs())
        if (s.animations && s.animations->web.find(id)) return &s.animations->web;
    return nullptr;
}

void Engine::forEachWebAnimationManager(const std::function<void(dom::WebAnimationManager&)>& fn) {
    fn(impl_->webAnimationManager_);
    for (auto& d : impl_->iframes_->docs())
        if (d) fn(d->animations.web);
    for (auto& h : impl_->windowHosts_->all())
        if (h) fn(h->animations.web);
    for (auto& s : impl_->systemPanels_->docs())
        if (s.animations) fn(s.animations->web);
}

void Engine::updateAnimations(bool cssOnly) {
    const double now = impl_->clock_.now();
    if (impl_->document_ && impl_->webAnimationManager_.hasRecords()) {
        impl_->animationManager_.setKeyframes(&impl_->document_->cascade().keyframes());
        impl_->transitionManager_.tick(now);
        impl_->animationManager_.tick(now);
        if (!cssOnly) impl_->webAnimationManager_.tick(now);
    }
    const auto update = [now, cssOnly](SubDocAnimations& a, dom::Document* doc) {
        if (!doc || !a.web.hasRecords()) return;
        if (!cssOnly) {
            a.tick(doc, now);
            return;
        }
        a.transitions.tick(now);
        a.animations.tick(now);
    };
    for (auto& d : impl_->iframes_->docs())
        if (d) update(d->animations, d->document.get());
    for (auto& h : impl_->windowHosts_->all())
        if (h) update(h->animations, h->document.get());
    for (auto& s : impl_->systemPanels_->docs())
        if (s.animations) update(*s.animations, s.document.get());
}

void Engine::takeCssEvents(const std::function<void(dom::PendingCSSEvent&& ev, bool ofTransition)>& fn) {
    const auto take = [&fn](dom::TransitionManager& transitions, dom::AnimationManager& animations) {
        for (dom::PendingCSSEvent& ev : transitions.takePendingEvents()) fn(std::move(ev), true);
        for (dom::PendingCSSEvent& ev : animations.takePendingEvents()) fn(std::move(ev), false);
    };
    take(impl_->transitionManager_, impl_->animationManager_);
    for (auto& d : impl_->iframes_->docs())
        if (d) take(d->animations.transitions, d->animations.animations);
    for (auto& h : impl_->windowHosts_->all())
        if (h) take(h->animations.transitions, h->animations.animations);
    for (auto& s : impl_->systemPanels_->docs())
        if (s.animations) take(s.animations->transitions, s.animations->animations);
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
    web.markSvgAnimating();
}

void SubDocAnimations::deliverEvents() {
    dom::dispatchCssEvents(transitions, animations, &dom::dispatchDomEvent);
    web.deliverSvgEvents();
}

void SubDocAnimations::clear() {
    web.clearAll();
    animations.clearAll();
    transitions.clearAll();
}

// By its name, or by how it begins.
static bool isPdfFile(const std::string& path, std::string ext) {
    for (char& c : ext) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    if (ext == ".pdf") return true;
    char head[5] = {};
    std::ifstream in(fs::path(path), std::ios::binary);
    return in.read(head, 5) && std::string_view(head, 5) == "%PDF-";
}

// The page a PDF is shown in: bro.pdf.view over all of it (docs/pdf-read-api.js),
// at the page that "#page=3" names.
static void makePdfPage(SubDocSource& out) {
    const bool blob = util::isInlineURL(out.resolvedSrc);
    std::string path = "\"";
    for (const char c : out.resolvedSrc) {
        if (c == '"' || c == '\\') path += '\\';
        if (static_cast<unsigned char>(c) >= 0x20) path += c;
    }
    path += '"';
    int page = 1;
    if (const size_t at = out.urlSuffix.find("page="); at != std::string::npos) {
        int n = 0;
        for (size_t i = at + 5; i < out.urlSuffix.size() && out.urlSuffix[i] >= '0' && out.urlSuffix[i] <= '9' && n < 1000000; ++i)
            n = n * 10 + (out.urlSuffix[i] - '0');
        page = std::max(1, n);
    }
    out.html = "<!DOCTYPE html><html><head><style>html, body { margin: 0; height: 100vh; overflow: hidden; }</style></head><body></body></html>";
    if (!blob) {
        out.manifest.htmlPath = out.resolvedSrc;
        out.manifest.basePath = out.appDir;
    }
    const std::string options = ", { page: " + std::to_string(page) + " }); ";
    const std::string failed = "document.body.textContent = String(e && e.message || e);";
    ScriptEntry script;
    script.code = blob ? "fetch(" + path + ").then(r => r.arrayBuffer()).then(b => { bro.pdf.view(document.body, b" + options +
                             "}).catch(e => { " + failed + " });"
                       : "try { bro.pdf.view(document.body, " + path + options + "} catch (e) { " + failed + " }";
    out.manifest.scripts.push_back(std::move(script));
    out.ok = true;
}

static std::string escapeMarkup(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '"') out += "&quot;";
        else out += c;
    }
    return out;
}

// The page a picture is shown in, at its own size.
static void makeImagePage(SubDocSource& out, const std::string& url) {
    out.html = "<!DOCTYPE html><html><head><style>body { margin: 0; }</style></head><body><img src=\"" +
               escapeMarkup(url) + "\"></body></html>";
    out.image = true;
}

static void loadAuthorStyles(SubDocSource& out) {
    for (const std::string& cssPath : out.manifest.stylePaths)
        out.sheets.push_back({AppLoader::loadFile(cssPath), {}, cssPath});
}

// The page behind a blob: or data: URL, `out.resolvedSrc`, by its type (one with
// none is markup when it begins as markup does).
static void makeBlobPage(SubDocSource& out, const util::ObjectURLData& data, const std::string& basePath,
                         const util::AssetMounts* mounts, const char* what) {
    std::string type = util::toLower(util::trim(data.type.substr(0, data.type.find(';'))));
    const std::string text(data.bytes.begin(), data.bytes.end());
    if (type.empty()) {
        const size_t first = text.find_first_not_of(" \t\r\n\f");
        type = first != std::string::npos && text[first] == '<' ? "text/html" : "text/plain";
    }
    out.manifest.basePath = basePath;
    const bool xml = type == "text/xml" || type == "application/xml" ||
                     (type.size() > 4 && type.compare(type.size() - 4, 4, "+xml") == 0);
    if (type == "application/pdf") {
        makePdfPage(out);
        return;
    }
    if (xml || type == "text/html") {
        out.html = text;
        if (xml) out.xmlType = type;
        out.manifest = AppLoader::pageManifest(out.html, basePath, xml, mounts);
        loadAuthorStyles(out);
    } else if (type.rfind("image/", 0) == 0) {
        makeImagePage(out, out.resolvedSrc);
    } else if (type.rfind("text/", 0) == 0 || type == "application/json" || type == "application/javascript") {
        out.html = "<!DOCTYPE html><html><head></head><body><pre>\n" + escapeMarkup(text) + "</pre></body></html>";
    } else {
        LOG_WARN("%s: what is of type '%s' is not a page", what, type.c_str());
        return;
    }
    out.ok = true;
}

SubDocSource srcdocSource(const std::string& basePath, const std::string& html, const util::AssetMounts* mounts) {
    SubDocSource out;
    out.resolvedSrc = "about:srcdoc";
    out.html = html;
    out.manifest = AppLoader::pageManifest(html, basePath, /*xml=*/false, mounts);
    loadAuthorStyles(out);
    out.ok = true;
    return out;
}

SubDocSource blankSource(const std::string& basePath) {
    SubDocSource out;
    out.resolvedSrc = "about:blank";
    out.html = "<html><head></head><body></body></html>";
    out.manifest.basePath = basePath;
    out.ok = true;
    return out;
}

SubDocSource dataSource(const std::string& basePath, const std::string& url, const util::AssetMounts* mounts,
                        const char* what) {
    SubDocSource out;
    const size_t cut = std::min(url.find('#'), url.size());
    out.resolvedSrc = url.substr(0, cut);
    out.urlSuffix = url.substr(cut);
    util::ObjectURLData data;
    if (!util::inlineURLBytes(out.resolvedSrc, data.bytes, &data.type)) {
        LOG_WARN("%s: a data: URL with no data", what);
        return out;
    }
    if (data.type.empty()) data.type = "text/plain";
    makeBlobPage(out, data, basePath, mounts, what);
    return out;
}

SubDocSource loadSubDocSource(const std::string& basePath, const std::string& srcAttr,
                              const util::AssetMounts* mounts, const char* what,
                              std::shared_ptr<const util::ObjectURLData> held) {
    SubDocSource out;
    if (srcAttr.empty()) return out;

    if (util::isInlineURL(srcAttr)) {
        const size_t cut = std::min(srcAttr.find('#'), srcAttr.size());
        out.resolvedSrc = srcAttr.substr(0, cut);
        out.urlSuffix = srcAttr.substr(cut);
        if (srcAttr.compare(0, 11, "data:image/") == 0) {
            out.resolvedSrc = srcAttr;
            out.urlSuffix.clear();
            out.manifest.basePath = basePath;
            makeImagePage(out, srcAttr);
            out.ok = true;
            return out;
        }
        if (!util::isObjectURL(srcAttr)) {
            LOG_WARN("%s: a data: URL is not loaded as a page", what);
            return out;
        }
        if (!held) held = util::lookupObjectURL(srcAttr);
        if (held) makeBlobPage(out, *held, basePath, mounts, what);
        else LOG_WARN("%s: nothing behind '%s' (revoked?)", what, srcAttr.c_str());
        return out;
    }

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

    // A folder is its index.html; a page file (.html, .xhtml, .svg) is that page.
    const std::string ext = fs::path(out.resolvedSrc).extension().string();
    const bool pageFile = out.appDir != out.resolvedSrc && isPageFile(out.resolvedSrc);
    if (out.appDir != out.resolvedSrc && !pageFile && isPdfFile(out.resolvedSrc, ext)) {
        makePdfPage(out);
        return out;
    }
    if (out.appDir != out.resolvedSrc && dom::isImagePath(out.resolvedSrc)) {
        out.manifest.htmlPath = out.resolvedSrc;
        out.manifest.basePath = out.appDir;
        makeImagePage(out, out.resolvedSrc);
        out.ok = true;
        return out;
    }
    out.manifest = AppLoader::loadApp(pageFile ? out.resolvedSrc : out.appDir, mounts);
    out.html = AppLoader::loadFile(out.manifest.htmlPath);
    if (out.html.empty()) {
        LOG_WARN("%s: no index.html at '%s' (src='%s')", what,
                 out.appDir.c_str(), srcAttr.c_str());
        return out;
    }
    loadAuthorStyles(out);
    out.xmlType = xmlPageType(out.manifest.htmlPath);
    out.ok = true;
    return out;
}

void buildSubDocDocument(SubDocRef d, const SubDocSource& src, const std::string& colorScheme,
                         const dom::ViewerPrefs& viewer, float resolution, std::function<double()> clock) {
    d.document = std::make_unique<dom::Document>();
    // Its transitions and animations, on the engine's clock.
    d.animations.attach(d.document.get(), std::move(clock));
    d.document->setBasePath(src.manifest.basePath);
    d.document->setImportMap(src.manifest.importMap);
    d.document->setMediaColorScheme(colorScheme);
    d.document->setViewerPrefs(viewer);
    d.document->setMediaResolution(resolution);
    d.document->setMediaViewport(static_cast<float>(d.boxW), static_cast<float>(d.boxH));
    if (!src.xmlType.empty()) {
        d.document->setXml(true);
        d.document->setContentType(src.xmlType);
    }
    if (util::isInlineURL(src.resolvedSrc) || src.resolvedSrc.rfind("about:", 0) == 0)
        d.document->setUrl(src.resolvedSrc + src.urlSuffix);
    d.document->parse(src.html, src.sheets, kDefaultStyles);
    dom::attachDeclarativeShadowRoots(d.document.get());
    dom::fillSelectedContents(d.document.get());
    d.document->markDirty();  // so a script that reads layout as it loads has it laid out
    d.document->setReadyState("loading");  // until runSubDocScripts' run ends
}

void runSubDocScripts(SubDocRef d, const SubDocSource& src, Engine* engine, bool isChild) {
    if (!engine || !d.document) return;
    engine->hostBridge().runHostSubDocScripts(*engine, d.document.get(),
                                           src.manifest.scripts,
                                           src.appDir, src.manifest.basePath,
                                           isChild);
}

void finishSubDocLoad(SubDocRef d, const SubDocSource& src,
                      render::Renderer* renderer, const std::function<broaudio::Engine*()>& audio,
                      layout::ShapedTextMetrics& metrics) {
    bro::engine::ensureReplacedElements(d.document->documentElement(), renderer, audio);
    d.document->resolveStyles();
    d.document->performLayout(static_cast<float>(d.boxW),
                              static_cast<float>(d.boxH), metrics);
    d.document->setBasePath(src.manifest.basePath);
}

bool tickSubDoc(SubDocRef d, double /*nowMs*/) {
    if (d.document) d.animations.web.updateTimelines();  // what scrolled since marks its elements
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
    return !d.recorded.done || (d.document && d.document->isDirty());
}

void drawCanvasInline(render::SurfaceRenderer& renderer, canvas::CanvasScene& scene, float x, float y, float w, float h) {
    const gfx::ImageRef img = scene.displayImage();
    gfx::Canvas* const c = renderer.canvas();
    if (!img || !c) return;
    c->drawImage(img, gfx::Rect::xywh(0, 0, float(img->width()), float(img->height())), gfx::Rect::xywh(x, y, w, h),
                 {gfx::Sampling::Filter::Linear, false});
}

static void replayBufferWithInlineCanvas(render::SurfaceRenderer* renderer,
                                         const render::CommandBuffer& buffer) {
    render::CommandReplayer replayer(renderer);
    replayer.setBlitCanvasInlineHandler(
        [&](void* scenePtr, float x, float y, float w, float h) {
            auto* scene = static_cast<canvas::CanvasScene*>(scenePtr);
            if (!scene || w <= 0 || h <= 0) return;
            scene->flushStaged();
            drawCanvasInline(*renderer, *scene, x, y, w, h);
            scene->clearDirty();
        });
    replayer.replay(buffer);
}

void replaySubDoc(SubDocRef d, render::SurfaceRenderer* renderer) {
    if (d.cmdBuffer.commandCount() == 0) {  // nothing to draw: a blank page
        if (d.recorded.needsReplay) d.published.clear();
        d.recorded.needsReplay = false;
        return;
    }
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
    auto prev = renderer->switchSurface(d.surface);
    replayBufferWithInlineCanvas(renderer, d.cmdBuffer);
    renderer->switchSurface(prev);
    // The compositor reads what is published, never the surface being drawn:
    // it is published once the frame's work is submitted.
    renderer->afterSubmit([&published = d.published, image = d.surface]() mutable {
        published.publish(std::move(image));
    });
    std::swap(d.surface, d.spare);
}

std::vector<uint8_t> captureSubDoc(SubDocRef d, render::SurfaceRenderer* surfaces,
                                   int& outW, int& outH) {
    outW = 0;
    outH = 0;
    if (!d.recorded.done) return {};
    int w = std::max(1, d.boxW), h = std::max(1, d.boxH);

    render::LayerSurface surf = surfaces->createLayerSurface(w, h);
    if (!surf) return {};
    // capture() hands back CSS-px pixels whatever the display scale.
    const float prevScale = surfaces->deviceScale();
    surfaces->setDeviceScale(1.0f);
    auto prev = surfaces->switchSurface(surf);

    replayBufferWithInlineCanvas(surfaces, d.recorded.paint ? *d.recorded.paint : d.cmdBuffer);
    // Switching away applies (on the GPU, also finishes) what was drawn.
    surfaces->switchSurface(prev);
    surfaces->setDeviceScale(prevScale);

    std::vector<uint8_t> pixels(static_cast<size_t>(w) * h * 4);
    if (!render::readSurface(surfaces->gpu(), surf, pixels.data())) return {};
    outW = w;
    outH = h;
    return pixels;
}

void teardownSubDoc(SubDocRef d) {
    if (d.document) {
        dom::Document* doc = d.document.get();
        hostRuntimeBridge().teardownSubDocument(doc);
    }
    d.animations.clear();  // their records name its elements
    d.document.reset();
}

} // namespace bro::engine
