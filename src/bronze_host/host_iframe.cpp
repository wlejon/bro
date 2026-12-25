// <iframe src=dir>: a sub-document running as a compartment of its own
// (host_compartment.h). It is the app's own, so the host page reaches its
// window and document as the web's same-origin frames are reached; an
// <appview> is another app, reached only by message: its contentWindow is a
// window proxy carrying postMessage (host_membrane.h), and its contentDocument
// is null, as a cross-origin frame's is.

#include "bronze_host/host_iframe.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/eval.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_form_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_membrane.h"
#include "bronze_host/host_appview.h"
#include "bronze_host/host_storage.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event_dispatch.h"
#include "engine/app_loader.h"
#include "engine/classic_scripts.h"
#include "engine/engine.h"
#include "engine/host_runtime_bridge.h"
#include "engine/window_host.h"
#include "util/log.h"
#include "util/sha.h"

#include <filesystem>

namespace bro::bronze_host {

namespace {

// The compartment an <iframe> / <appview> element's sub-document runs in, or
// null before it has loaded (or once it is stopped).
Compartment* frameCompartment(dom::Element* el) {
    engine::Engine* eng = hostEngine();
    if (!el || !eng) return nullptr;
    engine::IframeDoc* d = eng->iframes().forElement(el);
    if (!d || !d->document) return nullptr;
    Compartment* c = compartmentForDocument(d->document.get());
    return c && c->document == d->document.get() && !c->dying ? c : nullptr;
}

// The same for an element of the page that asks now: an <iframe> in a document
// has a page from the start (Iframes::ensure), one out of it none. Not from an
// app's fiber, where another realm's scripts could not yield: a frame in an
// <appview> has its window once it has loaded.
Compartment* openFrame(dom::Element* el) {
    engine::Engine* eng = hostEngine();
    if (!el || !eng || !dom::isConnected(el)) return nullptr;
    if (!ev::runningCompartment()) eng->iframes().ensure(el);
    return frameCompartment(el);
}

// A frame's document, to the app's own page; null to another app's, as a
// cross-origin frame's is.
Value frameDocument(Compartment* c) {
    if (!c || !c->realm || !sameApp(currentCompartment(), c)) return ev::null();
    ev::Persistent global(ev::getRealmGlobal(c->realm));
    return ev::getProperty(global.get(), "document");
}

// The compartment of the page an <embed> or <object> shows; null for a picture.
Compartment* embeddedCompartment(dom::Element* el) {
    engine::Engine* eng = hostEngine();
    engine::IframeDoc* d = el && eng ? eng->iframes().forElement(el) : nullptr;
    return d && !d->image ? frameCompartment(el) : nullptr;
}

// getSVGDocument(): the document it shows when that is an SVG image's.
void defGetSvgDocument(ObjectBuilder& b) {
    b.def("getSVGDocument", 0, [](Value self, std::span<const Value>) -> Value {
        Compartment* c = embeddedCompartment(hostElementOf(self));
        return c && c->document && c->document->contentType() == "image/svg+xml" ? frameDocument(c) : ev::null();
    });
}

}  // namespace

void decorateEmbedProto(ObjectBuilder& b) { defGetSvgDocument(b); }

void decorateObjectProto(ObjectBuilder& b) {
    decorateListedProto(b);
    defGetSvgDocument(b);
    b.accessor("contentWindow",
        [](Value self, std::span<const Value>) -> Value {
            Compartment* c = embeddedCompartment(hostElementOf(self));
            return c ? windowProxyFor(c) : ev::null();
        },
        nullptr);
    b.accessor("contentDocument",
        [](Value self, std::span<const Value>) -> Value {
            return frameDocument(embeddedCompartment(hostElementOf(self)));
        },
        nullptr);
}

void decorateIFrameProto(ObjectBuilder& b) {
    defGetSvgDocument(b);
    b.accessor("src",
        [](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            return el ? ev::fromUtf8(el->getAttribute("src")) : ev::fromUtf8("");
        },
        [](Value self, std::span<const Value> a) -> Value {
            dom::Element* el = hostElementOf(self);
            if (!el) return ev::undefined();
            std::string src = ev::toUtf8(argAt(a, 0));
            el->setAttribute("src", src);
            // The old document's compartment goes with it at the drain
            // (teardownSubDoc); the new one is made when its scripts run.
            if (engine::Engine* engine = hostEngine()) {
                engine->iframes().holdSource(el);
                engine->iframes().reload(el);
            }
            return ev::undefined();
        });

    // The frame's window: itself to the app's own page, a proxy carrying
    // postMessage (and `closed`) to another app's (windowProxyFor). Null
    // outside a document, and for an <appview> until it has loaded.
    b.accessor("contentWindow",
        [](Value self, std::span<const Value>) -> Value {
            Compartment* c = openFrame(hostElementOf(self));
            return c ? windowProxyFor(c) : ev::null();
        },
        nullptr);

    b.accessor("contentDocument",
        [](Value self, std::span<const Value>) -> Value { return frameDocument(openFrame(hostElementOf(self))); },
        nullptr);

    b.def("reload", 0, [](Value self, std::span<const Value>) -> Value {
        dom::Element* el = hostElementOf(self);
        if (el && el->isFrameHost()) {
            if (engine::Engine* engine = hostEngine()) engine->iframes().reload(el);
        }
        return ev::undefined();
    });

    b.def("capture", 0, [](Value self, std::span<const Value>) -> Value {
        dom::Element* el = hostElementOf(self);
        if (!el || !el->isFrameHost()) return ev::null();
        engine::Engine* engine = hostEngine();
        if (!engine) return ev::null();
        int w = 0, h = 0;
        auto pixels = engine->captureIframe(el, w, h);
        if (pixels.empty() || w <= 0 || h <= 0) return ev::null();
        return makeImageDataValue(w, h, pixels.data());
    });
}

void runHostSubDocScripts(engine::Engine& engine, dom::Document* subDoc,
                          const std::vector<engine::ScriptEntry>& scripts,
                          const std::string& appDir, const std::string& basePath,
                          bool /*isChild*/) {
    if (!subDoc) return;
    if (!isWebHostGlobalsInstalled()) installWebHostGlobals(engine);

    // Every sub-document is a compartment of its own, made here as its
    // scripts are about to run (a scriptless one too: its window still
    // receives messages, and its events dispatch in its own realm).
    Compartment* c = compartmentForDocument(subDoc);
    if (c->document != subDoc || c->kind == CompartmentKind::App) {
        CompartmentSetup setup;
        setup.document = subDoc;
        setup.appDir = appDir;
        setup.basePath = basePath;
        if (engine::IframeDoc* f = engine.iframes().forDocument(subDoc)) {
            // The document it is in is its parent, whose grants it runs under
            // (an appview's frame has the appview's, not the page's).
            dom::Element* frameEl = f->element.get();
            if (!frameEl) return;  // freed with its document: nobody's grants to run under
            setup.parent = compartmentForDocument(frameEl->document());
            setup.hostElement = frameEl;
            if (frameEl->tagName() == "appview" || frameEl->tagName() == "APPVIEW") {
                setup.kind = CompartmentKind::AppView;
                prepareAppView(engine, setup);
            } else {
                setup.kind = CompartmentKind::Frame;
                if (!engine.aotDir().empty() && !appDir.empty()) {
                    const std::string key = engine::canonicalPath(appDir);
                    util::Sha256 h;
                    h.update(key.data(), key.size());
                    setup.aotDir = (std::filesystem::path(engine.aotDir()) / "frames" / h.hex().substr(0, 16)).string();
                }
            }
        } else if (engine::WindowHost* wh = engine.windowHosts().forDocument(subDoc)) {
            setup.kind = CompartmentKind::Window;
            setup.windowHostId = wh->id;
            setup.storageFolder = wh->opts.storageFolder;
        } else {
            setup.kind = CompartmentKind::Panel;
        }
        c = createCompartment(engine, std::move(setup));
    }

    // As the main document runs its scripts (Engine::initAppRealm): the
    // classic ones first, joined into one unit so that a top-level let, const
    // or class of one is seen by the next (engine/classic_scripts.h), while
    // the document is loading; then, parsing over, the module scripts
    // (deferred on the web), each a module of its own, and the end of the
    // load: DOMContentLoaded, readiness "complete" and the window's `load`.
    // Imports resolve against the script's own file, or against the frame's
    // document for an inline one (the "<inline>" name sits in basePath). One
    // entry of the compartment's: an appview's may yield at its slice and
    // finish on later frames.
    runEntry(c, EntryKind::Async, [&engine, c, scripts, basePath, subDoc] {
        reloadHostStorage(basePath);
        const std::string inlineName = basePath + "/<inline>";
        const engine::ClassicScripts classic(scripts, inlineName);
        if (!classic.empty()) {
            engine::HostRuntimeBridge& bridge = engine.hostBridge();
            classic.run(bridge, classic.unit(bridge), inlineName,
                        [&engine, c](const std::string& code, const std::string& name) {
                            return evalSubDocScript(engine, *c, code, name, false, ScriptGoal::ClassicScripts);
                        });
        }
        // The entry may finish on a later frame (an appview's slice), by
        // which time the frame can be gone.
        if (dom::Document::isLiveDocument(subDoc)) dom::advanceDocumentReadiness(subDoc, "interactive");
        for (const auto& s : scripts) {
            if (!s.isModule) continue;
            const std::string code = s.isInline() ? s.code : engine::AppLoader::loadFile(s.path);
            if (code.empty()) continue;
            evalSubDocScript(engine, *c, code, s.isInline() ? inlineName : s.path, !s.isInline(), ScriptGoal::Module);
        }
        if (!dom::Document::isLiveDocument(subDoc)) return;
        dom::completeDocumentLoad(subDoc, [&engine, subDoc] {
            // On an app's fiber the frames in it load at the next frame instead
            // (openFrame). A system panel has none.
            if (ev::runningCompartment()) engine.iframes().markStructureChanged();
            else if (engine.iframes().isDocument(subDoc) || engine.windowHosts().isDocument(subDoc))
                engine.iframes().syncDocument(subDoc);
        });
    });
}

namespace {
// globalThis.<hook>() in the document's compartment. The global is rooted
// across the property read (a getter may allocate) so the call's receiver is
// current.
void callRealmHook(dom::Document* doc, const char* hook) {
    if (!doc) return;
    runEntry(doc, EntryKind::Sync, [hook] {
        ev::GlobalValue gt = ev::globalValue("globalThis");
        if (!gt.found || !ev::isObject(gt.value)) return;
        ev::Persistent global(gt.value);
        ev::Persistent fn(ev::getProperty(global.get(), hook));
        if (ev::isFunction(fn.get())) {
            ev::CallResult r = ev::call(fn.get(), global.get(), {});
            if (r.thrown) reportBronzeError(hook, r.value);
        }
    });
}
}  // namespace

void triggerPanelsReady(dom::Document* doc) { callRealmHook(doc, "__onPanelsReady"); }

void triggerPanelHook(dom::Document* doc, const char* hook) { callRealmHook(doc, hook); }

void triggerSplashDismiss(dom::Document* doc) { callRealmHook(doc, "__onDismiss"); }

} // namespace bro::bronze_host
