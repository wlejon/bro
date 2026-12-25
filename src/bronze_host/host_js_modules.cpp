// bro's own JavaScript, shipped as bronze-compiled objects.
//
// Each module under js/ is compiled at build time by bro_compile_js
// (CMakeLists.txt) into an object with its own entry symbol and linked into
// this library, the way brokit ships its polyfills (../brokit/src/api). An
// installer here enters it through bronze::embed::runEntry — the module's top
// level runs in the realm the host has built so far — and then LIFTS the
// names it assigned onto `globalThis` into bronze's host-global registry.
// The lift is what makes them compiled-app globals: registeredHostGlobals()
// reads the registry back as the manifest every app is compiled against, and
// `bronze_global_get` asks the registry before the global object, so without
// it a compiled read of `MutationObserver` would miss a class that is right
// there on globalThis.
//
// Nothing here probes the filesystem for a .js at run time. The modules are
// in the binary.
//
// The sibling libraries' APIs (bro.mesh, bro.lm, bro.stt, bro.tensor, ...)
// are not entered from here: installCoreApis installs each of them
// exactly once from installBroRoots. There is no per-subsystem shell for
// them any more, because the shells were what called brosoundml's one
// installer nine times.

#include "bronze_host/host_js_modules.h"
#include "platform/desktop_notifications.h"
#include "bronze_host/host_web_globals.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_app_badge.h"
#include "bronze_host/host_broadcast_channel.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_cache_storage.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_cookies.h"
#include "bronze_host/host_devices.h"
#include "bronze_host/host_element_internals.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_extensions.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_performance_entries.h"
#include "bronze_host/host_permission_status.h"
#include "bronze_host/host_permissions.h"
#include "bronze_host/host_presence.h"
#include "bronze_host/host_scheduler.h"
#include "bronze_host/host_speech_synthesis.h"
#include "bronze_host/host_svg_dom_hooks.h"
#include "bronze_host/host_trusted_types.h"
#include "bronze_host/host_service_worker.h"
#include "bronze_host/host_shared_worker.h"
#include "bronze_host/host_web_locks.h"
#include "bronze_host/native_cad.h"
#include "bronze_host/native_creature.h"
#include "bronze_host/native_geo.h"
#include "bronze_host/native_linalg.h"
#include "bronze_host/native_lottie.h"
#include "bronze_host/native_office.h"
#include "bronze_host/native_scene_internal.h"
#include "bronze_host/native_score.h"
#include "bronze_host/webgl_internal.h"
#include "bronze_host/webgpu_bindings.h"
#include "embed/embed.h"

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

extern "C" void bro_observers_main();
extern "C" void bro_cssom_text_main();
extern "C" void bro_cssom_style_main();
extern "C" void bro_cssom_rules_main();
extern "C" void bro_cssom_sheets_main();
extern "C" void bro_dom_extras_main();
extern "C" void bro_xpath_main();
extern "C" void bro_traversal_main();
extern "C" void bro_font_face_main();
extern "C" void bro_interface_tags_main();
extern "C" void bro_attr_main();
extern "C" void bro_geometry_main();
extern "C" void bro_svg_dom_main();
extern "C" void bro_svg_dom_elements_main();
extern "C" void bro_intl_locale_main();
extern "C" void bro_events_main();
extern "C" void bro_clipboard_main();
extern "C" void bro_notification_main();
extern "C" void bro_image_gpu_main();
extern "C" void bro_latex_main();
extern "C" void bro_eye_why_main();
extern "C" void bro_eye_watch_main();
extern "C" void bro_pdf_view_main();
extern "C" void bro_scene_impostor_main();

namespace bro::bronze_host {

// bro.<ns>.<member> = globalThis.<global>, when both exist.
void mountOnNamespace(const char* ns, const char* member, const char* global) {
    ev::GlobalValue gt = ev::globalValue("globalThis");
    if (!gt.found || !ev::isObject(gt.value)) return;
    // globalThis and bro.<ns> are held across property reads, which allocate.
    const ev::Persistent globalObj(gt.value);
    Value broVal = ev::getProperty(globalObj.get(), "bro");
    if (!ev::isObject(broVal)) return;
    const ev::Persistent nsVal(ev::getProperty(broVal, ns));
    Value v = ev::getProperty(globalObj.get(), global);
    if (ev::isObject(nsVal.get()) && !ev::isUndefined(v)) {
        ev::setProperty(nsVal.get(), member, v);
    }
}

namespace {

}  // namespace

void adoptGlobalProperty(const char* name, ev::GlobalKind kind) {
    ev::GlobalValue gt = ev::globalValue("globalThis");
    if (!gt.found || !ev::isObject(gt.value)) return;
    Value v = ev::getProperty(gt.value, name);
    if (!ev::isUndefined(v)) registerHostGlobal(name, v, kind);
}

void markProcessBrowser() {
    ev::GlobalValue p = ev::globalValue("process");
    if (p.found && ev::isObject(p.value)) ev::setProperty(p.value, "browser", ev::fromBool(true));
}

void installObserversModule() {
    // The module reads `__bro_observers` at its top level, so the hook object
    // is registered first (host_observer_hooks.cpp).
    installObserverHooks();
    bronze::embed::runEntry(bro_observers_main);
    adoptGlobalProperty("MutationObserver");
    adoptGlobalProperty("MutationRecord");
    adoptGlobalProperty("ResizeObserver");
    adoptGlobalProperty("ResizeObserverEntry");
    adoptGlobalProperty("ResizeObserverSize");
    adoptGlobalProperty("IntersectionObserver");
    adoptGlobalProperty("IntersectionObserverEntry");
}

// js/events.js extends brokit's `Event`, so it runs after installBrokitGlobals.
void installCssomModule() {
    // The modules read `__bro_cssom` at their top level (host_cssom_hooks.cpp)
    // and each puts on it what the next ones use.
    installCssomHooks();
    bronze::embed::runEntry(bro_cssom_text_main);
    bronze::embed::runEntry(bro_cssom_style_main);
    bronze::embed::runEntry(bro_cssom_rules_main);
    bronze::embed::runEntry(bro_cssom_sheets_main);
    for (const char* name : {"CSSStyleSheet", "StyleSheet", "StyleSheetList", "CSSRuleList", "CSSRule",
                             "CSSStyleRule", "CSSGroupingRule", "CSSConditionRule", "CSSMediaRule",
                             "CSSSupportsRule", "CSSKeyframesRule", "CSSKeyframeRule", "CSSFontFaceRule",
                             "CSSImportRule", "CSSStyleDeclaration", "MediaList", "CSSNestedDeclarations",
                             "CSSContainerRule", "CSSLayerBlockRule", "CSSLayerStatementRule",
                             "CSSStartingStyleRule", "CSSScopeRule", "CSSMarginRule", "CSSPageRule",
                             "CSSCounterStyleRule", "CSSFontPaletteValuesRule", "CSSPropertyRule",
                             "CSSViewTransitionRule", "CSSPositionTryRule", "CSSFontFeatureValuesMap",
                             "CSSFontFeatureValuesRule", "CSSNamespaceRule", "CSSFontFaceDescriptors",
                             "CSSPageDescriptors", "CSSPositionTryDescriptors"})
        adoptGlobalProperty(name);
}

void installDomExtrasModule() {
    installDomExtrasHooks();
    bronze::embed::runEntry(bro_dom_extras_main);
    bronze::embed::runEntry(bro_xpath_main);
    bronze::embed::runEntry(bro_traversal_main);
    for (const char* name : {"AbstractRange", "StaticRange", "Highlight", "HighlightRegistry", "CaretPosition",
                             "EyeDropper", "XPathEvaluator", "XPathExpression", "XPathResult", "NodeFilter",
                             "TreeWalker", "NodeIterator"})
        adoptGlobalProperty(name);
}

// js/font_face.js reads `__bro_fonts` at its top level and puts makeSet on it.
void installFontFaceModule() {
    installFontHooks();
    bronze::embed::runEntry(bro_font_face_main);
    adoptGlobalProperty("FontFace");
    adoptGlobalProperty("FontFaceSet");
}

void installAttrModule() {
    bronze::embed::runEntry(bro_attr_main);
    adoptGlobalProperty("Attr");
    adoptGlobalProperty("NamedNodeMap");
}

// Intl.Locale (js/intl_locale.js), over the Intl namespace installIntlGlobals
// registers (host_intl.cpp); it runs after it.
void installIntlLocaleModule() {
    bronze::embed::runEntry(bro_intl_locale_main);
}

void installGeometryModule() {
    // The module reads `__bro_geometry` at its top level and puts its
    // factories on it (host_geometry_hooks.cpp).
    installGeometryHooks();
    installSvgDomHooks();
    bronze::embed::runEntry(bro_geometry_main);
    bronze::embed::runEntry(bro_svg_dom_main);
    bronze::embed::runEntry(bro_svg_dom_elements_main);
    for (const char* name : {"DOMRectReadOnly", "DOMRect", "DOMRectList", "DOMPointReadOnly", "DOMPoint",
                             "DOMMatrixReadOnly", "DOMMatrix", "WebKitCSSMatrix", "DOMQuad", "SVGNumber",
                             "SVGLength", "SVGAngle", "SVGMatrix", "SVGPoint", "SVGRect", "SVGTransform",
                             "SVGPreserveAspectRatio", "SVGNumberList", "SVGLengthList", "SVGPointList",
                             "SVGTransformList", "SVGStringList", "SVGAnimatedLength", "SVGAnimatedAngle",
                             "SVGAnimatedRect", "SVGAnimatedPreserveAspectRatio", "SVGAnimatedLengthList",
                             "SVGAnimatedNumberList", "SVGAnimatedTransformList", "SVGAnimatedNumber",
                             "SVGAnimatedInteger", "SVGAnimatedEnumeration", "SVGAnimatedBoolean",
                             "SVGAnimatedString", "SVGUnitTypes"})
        adoptGlobalProperty(name);
}

void installInterfaceTags() {
    bronze::embed::runEntry(bro_interface_tags_main);
    adoptGlobalProperty("DOMParser");
    adoptGlobalProperty("XMLSerializer");
}

void installEventsModule() {
    bronze::embed::runEntry(bro_events_main);
    for (const char* name : {"UIEvent", "MouseEvent", "KeyboardEvent", "InputEvent", "FocusEvent",
                             "WheelEvent", "PointerEvent", "DragEvent", "CompositionEvent",
                             "TextEvent", "BeforeUnloadEvent", "DeviceMotionEvent", "DeviceOrientationEvent",
                             "AnimationEvent", "AnimationPlaybackEvent", "TransitionEvent", "ClipboardEvent",
                             "SubmitEvent", "ToggleEvent", "CommandEvent", "SnapEvent",
                             "ErrorEvent", "HashChangeEvent", "PopStateEvent", "FormDataEvent",
                             "ProgressEvent", "PromiseRejectionEvent", "StorageEvent",
                             "MediaQueryListEvent", "TrackEvent"}) {
        adoptGlobalProperty(name);
    }
    // events.js also puts the 25 legacy `*_ERR` codes and `code` on the
    // DOMException brokit installed; re-registering the (same) object keeps a
    // compiled bare `DOMException` resolving to it.
    adoptGlobalProperty("DOMException");
}

// js/clipboard.js puts write()/read() on the navigator.clipboard that
// installNavigatorGlobal made and builds on brokit's Blob, so it runs after
// both.
void installClipboardModule() {
    bronze::embed::runEntry(bro_clipboard_main);
    adoptGlobalProperty("ClipboardItem");
}

// js/notification.js reads bro.window.notify at the point of use, so it
// loads anywhere (Event is bronze's builtin, there from the start).
void installNotificationModule() {
    bronze::embed::runEntry(bro_notification_main);
    adoptGlobalProperty("Notification");
    // What host_notification.cpp calls with each click and dismissal, and,
    // where the desktop answers later, with whether it was shown.
    adoptGlobalProperty("__bro_notificationActivated");
    if (ev::GlobalValue gt = ev::globalValue("globalThis"); gt.found && ev::isObject(gt.value))
        ev::setProperty(gt.value, "__bro_notificationAnswers", ev::fromBool(platform::desktop::notificationsAnswerLater()));
}

void installImageGpuModule() {
    bronze::embed::runEntry(bro_image_gpu_main);
    adoptGlobalProperty("__bro_image_gpu");
    mountOnNamespace("image", "gpu", "__bro_image_gpu");
}

void installMathLatexModule() {
    bronze::embed::runEntry(bro_latex_main);
    adoptGlobalProperty("__bro_math_from_latex");
    mountOnNamespace("math", "fromLatex", "__bro_math_from_latex");
}

void installTerrainModule() {
    ensureMeshApi();
    ev::Persistent broRoot(ev::globalValue("bro").value);
    installTerrainApi(broRoot.get());
    adoptGlobalProperty("Terrain");
}

void installTileWorldModule() {
    ev::Persistent broRoot(ev::globalValue("bro").value);
    installTileWorldApi(broRoot.get());
    adoptGlobalProperty("TileWorld");
}

void installAnimationModule() {
    ev::Persistent broRoot(ev::globalValue("bro").value);
    installAnimationApi(broRoot.get());
    adoptGlobalProperty("Tween");
    adoptGlobalProperty("AnimationPlayer");
}

void installSceneModule() {
    ensureMeshApi();
    ev::Persistent broRoot(ev::globalValue("bro").value);
    installSceneApi(broRoot.get());
    adoptGlobalProperty("SceneNode");
    adoptGlobalProperty("SceneGraph");
    // js/scene_impostor.js: SceneGraph.bakeImpostor, over the members above.
    bronze::embed::runEntry(bro_scene_impostor_main);
}

// ---- deferred groups ---------------------------------------------------------
//
// installDeferredModules (host_js_modules.h). A group runs once, from
// whichever trigger a program reaches first: one of its globals (bronze
// forces a lazy global on its first read), one of its `bro.<ns>` accessors,
// or a host path that needs it (ensure3DModules). Its install is the same
// sequence of entries the eager boot ran, in the same order.

namespace {

// A `bro.<ns>` (or `bro.image.gpu`, ...) member standing in as an accessor
// until its group runs, and what the member held before (the empty
// placeholder makeRoot made, or nothing).
struct DeferredMember {
    ev::Persistent parent;
    std::string member;
    bool hadValue = false;
    ev::Persistent previous;
};

struct ModuleGroup {
    const char* label = "";
    bool started = false;
    void (*install)() = nullptr;
    std::vector<DeferredMember> members;
    std::vector<std::string> globals;
    // The group's members and globals, for isDeferredName; emptied when it runs.
    std::vector<std::string> names;
};

// Each compartment's groups: every realm installs its own, and a group runs
// in the realm that installed it. Per thread (a Worker installs none, and
// reads its own empty map), and never freed, like every root this layer
// keeps (its Persistents must not be destroyed by teardown after the heap);
// a compartment's groups go with it (dropModuleGroups).
using Groups = std::vector<std::unique_ptr<ModuleGroup>>;
std::unordered_map<uint64_t, Groups>& groupsByCompartment() {
    thread_local auto* all = new std::unordered_map<uint64_t, Groups>();
    return *all;
}

Groups& groups() { return groupsByCompartment()[currentCompartment()->id]; }

ModuleGroup* findGroup(const char* label) {
    for (const auto& g : groups())
        if (std::string_view(g->label) == label) return g.get();
    return nullptr;
}

void runGroup(ModuleGroup& g) {
    if (g.started) return;
    g.started = true;
    ev::runAsLazyInit([&g] {
        // The members as data properties again, before any module reads them:
        // a module mounts onto `bro.<ns>` (makeRoot's placeholder) the way it
        // did at boot.
        for (DeferredMember& m : g.members) {
            ev::deleteProperty(m.parent.get(), m.member);
            if (m.hadValue) m.parent.set(ev::setProperty(m.parent.get(), m.member, m.previous.get()));
        }
        for (const std::string& gn : g.globals) {
            ev::forceLazyGlobal(gn);
        }
        g.install();
        g.names.clear();
        // `available: true` on what the group mounted.
        markAvailableNamespaces();
    });
}

void deferMember(ModuleGroup& g, Value parentIn, const char* member) {
    if (!ev::isObject(parentIn)) return;
    DeferredMember m;
    m.parent.set(parentIn);
    m.member = member;
    {
        Value cur = ev::getProperty(m.parent.get(), member);
        if (!ev::isUndefined(cur)) {
            m.hadValue = true;
            m.previous.set(cur);
        }
    }
    ModuleGroup* gp = &g;
    const std::string name(member);
    // The parent is read back through its own Persistent in the group, which
    // outlives these functions.
    const size_t index = g.members.size();
    // Each callback copies its captures first: running the group deletes the
    // accessor, after which a collection may free the function object and
    // this closure with it while the callback is still running.
    const ev::Persistent getter(ev::makeFunction(
        [gp, index](Value, std::span<const Value>) -> Value {
            ModuleGroup* group = gp;
            const size_t at = index;
            runGroup(*group);
            const DeferredMember& dm = group->members[at];
            return ev::getProperty(dm.parent.get(), dm.member);
        },
        0));
    const ev::Persistent setter(ev::makeFunction(
        [gp, index](Value, std::span<const Value> a) -> Value {
            ModuleGroup* group = gp;
            const size_t at = index;
            const ev::Persistent v(a.empty() ? ev::undefined() : a[0]);
            runGroup(*group);
            DeferredMember& dm = group->members[at];
            dm.parent.set(ev::setProperty(dm.parent.get(), dm.member, v.get()));
            return ev::undefined();
        },
        1));
    ev::deleteProperty(m.parent.get(), member);
    m.parent.set(ev::defineAccessor(m.parent.get(), member, getter.get(), setter.get(), /*enumerable=*/true));
    // Only top-level `bro.<ns>` names belong in `g.names` (checked by
    // markAvailableNamespaces); sub-properties and `__brokit_modules` entries
    // such as `require('net')` must not shadow `bro.net`.
    const ev::GlobalValue broG = ev::globalValue("bro");
    if (broG.found && m.parent.get() == broG.value) {
        g.names.push_back(name);
    }
    g.members.push_back(std::move(m));
}

void deferGlobal(ModuleGroup& g, const char* name) {
    ModuleGroup* gp = &g;
    g.names.emplace_back(name);
    g.globals.emplace_back(name);
    ev::registerLazyGlobal(name, [gp] { runGroup(*gp); });
}

ModuleGroup& newGroup(const char* label, void (*install)()) {
    auto g = std::make_unique<ModuleGroup>();
    g->label = label;
    g->install = install;
    ModuleGroup& out = *g;
    groups().push_back(std::move(g));
    return out;
}

// bro.<sub>, or undefined.
Value broMember(const char* sub) {
    ev::GlobalValue broG = ev::globalValue("bro");
    if (!broG.found || !ev::isObject(broG.value)) return ev::undefined();
    return ev::getProperty(broG.value, sub);
}

}  // namespace

bool isDeferredName(const char* name) {
    for (const auto& g : groups()) {
        if (g->started) continue;
        for (const std::string& n : g->names) {
            if (n == name) return true;
        }
    }
    return false;
}

void ensure3DModules() {
    if (ModuleGroup* g = findGroup("3d")) runGroup(*g);
}

void ensureTensorApi() {
    if (ModuleGroup* g = findGroup("tensor")) runGroup(*g);
}

void ensureWebGLGlobals() {
    if (ModuleGroup* g = findGroup("webgl")) runGroup(*g);
}

void ensureWebGPUGlobals() {
    if (ModuleGroup* g = findGroup("webgpu")) runGroup(*g);
}

void ensureMeshApi() {
    if (ModuleGroup* g = findGroup("mesh")) runGroup(*g);
}

void ensureAudioApi() {
    if (ModuleGroup* g = findGroup("audio")) runGroup(*g);
}

void ensureNetApi() {
    if (ModuleGroup* g = findGroup("net")) runGroup(*g);
}

void deferVisionWildlifeMember() {
    ModuleGroup* wg = findGroup("vision.wildlife");
    if (wg && !wg->started && wg->members.empty()) {
        deferMember(*wg, broMember("vision"), "wildlife");
    }
}

void deferEarLoadClapMember() {
    ModuleGroup* sg = findGroup("soundml");
    if (sg && !sg->started) {
        deferMember(*sg, broMember("ear"), "loadClap");
    }
}

void dropModuleGroups(uint64_t compartmentId) { groupsByCompartment().erase(compartmentId); }

std::string deferredModuleGroups() {
    std::string out;
    for (const auto& g : groups()) {
        if (g->started) continue;
        if (!out.empty()) out += ' ';
        out += g->label;
    }
    return out;
}

std::string loadedModuleGroups() {
    std::string out;
    for (const auto& g : groups()) {
        if (!g->started) continue;
        if (!out.empty()) out += ' ';
        out += g->label;
    }
    return out;
}

namespace {

// The globals each optional pack's install defines, deferred with its
// namespaces on the page and in a worker.
std::vector<const char*> packGlobals(std::string_view pack) {
    if (pack == "flora") return {"FloraWorld", "__bro_flora_native"};
    if (pack == "lm")
        return {"AsyncHandle", "QwenTokenizer", "MistralTokenizer", "GemmaTokenizer",
                "Llama3Tokenizer", "LMModel", "Qwen35Model", "Qwen3VLModel", "NllbModel",
                "ClipModel", "T5Model", "LayaModel", "ModernBertModel", "Grammar"};
    if (pack == "diffusion") return {"TripoSplatPipeline", "Pipeline", "PipelineState", "VAE", "TerrainWorld"};
    if (pack == "vision")
        return {"DepthEstimator", "Sam", "NormalEstimator", "Hed", "Lineart",
                "Mlsd", "Openpose", "Segformer", "Birefnet", "StyleGAN3",
                "Dinov2", "Dinov3", "VisionModel", "Sam2", "Sam2Tracker", "Owlv2"};
    if (pack == "soundml")
        return {"GestureStreamView", "YuE2Endless", "ListenStream",
                "SupertonicVoice", "SupertonicModel", "SenseStreamView",
                "Sortformer", "SortformerSession", "ClusterDiarizer",
                "WakeStreamView", "Voice", "KokoroSession", "KokoroModel",
                "ClapModel", "Separator", "OmniVoice",
                "QwenTtsSession", "QwenTtsModel", "SpeakerEncoder"};
    if (pack == "net") return {"__bro_net_sync"};
    return {};
}

// A worker group's install: its prerequisites' groups, then the pack. Each
// is a plain function (a group holds no captures), one per pack.
void runWorkerPackGroup(const char* pack) {
    for (const char* prereq : packPrereqs(pack)) {
        if (ModuleGroup* g = findGroup(prereq)) runGroup(*g);
    }
    installWorkerPack(pack);
}
template <size_t N>
struct WorkerPackName {
    char s[N];
    constexpr WorkerPackName(const char (&in)[N]) {
        for (size_t i = 0; i < N; ++i) s[i] = in[i];
    }
};
template <WorkerPackName P>
void installWorkerPackGroup() { runWorkerPackGroup(P.s); }

struct WorkerPackGroup {
    const char* label;
    void (*install)();
};
constexpr WorkerPackGroup kWorkerPackGroups[] = {
    {"flora", &installWorkerPackGroup<"flora">},
    {"lm", &installWorkerPackGroup<"lm">},
    {"soundml", &installWorkerPackGroup<"soundml">},
    {"vision", &installWorkerPackGroup<"vision">},
    {"diffusion", &installWorkerPackGroup<"diffusion">},
    {"net", &installWorkerPackGroup<"net">},
};

// Spreadsheets, documents and presentations (js/office_*.js), over bro.zip.
void deferOfficeModules(Value bro) {
    const ev::Persistent root(bro);
    deferMember(newGroup("sheet", &installSheetModule), root.get(), "sheet");
    deferMember(newGroup("doc", &installDocModule), root.get(), "doc");
    deferMember(newGroup("slides", &installSlidesModule), root.get(), "slides");
}

}  // namespace

void deferWorkerPacks() {
    // (Each worker has a thread of its own, so the groups are its realm's.)
    const ev::Persistent bro(ev::globalValue("bro").value);
    deferMember(newGroup("geo", &installGeoModule), bro.get(), "geo");
    deferMember(newGroup("linalg", &installLinalgModule), bro.get(), "linalg");
    deferMember(newGroup("cad", &installCadModule), bro.get(), "cad");
    deferMember(newGroup("lottie", &installLottieModule), bro.get(), "lottie");
    deferOfficeModules(bro.get());
    for (const std::string& pack : workerPacks()) {
        const WorkerPackGroup* wg = nullptr;
        for (const WorkerPackGroup& c : kWorkerPackGroups) {
            if (pack == c.label) wg = &c;
        }
        if (!wg) {
            installWorkerPack(pack);  // (a pack with no group here installs at once)
            continue;
        }
        ModuleGroup& g = newGroup(wg->label, wg->install);
        for (const char* name : packGlobals(pack)) deferGlobal(g, name);
        if (pack == "vision") deferGlobal(g, "__bro_vision_wildlife");
        if (pack == "net")
            for (const char* name : kRtcWorkerGlobals) deferGlobal(g, name);
        for (const char* ns : workerPackNamespaces(pack)) deferMember(g, bro.get(), ns);
    }
}

void deferWebWorkerModules(bool worker) {
    const ev::Persistent navigator(ev::globalValue("navigator").value);
    {
        ModuleGroup& g = newGroup("caches", &installCacheStorageModule);
        for (const char* name : {"caches", "Cache", "CacheStorage"}) deferGlobal(g, name);
    }
    {
        ModuleGroup& g = newGroup("locks", &installWebLocksModule);
        for (const char* name : {"Lock", "LockManager"}) deferGlobal(g, name);
        deferMember(g, navigator.get(), "locks");
    }
    {
        ModuleGroup& g = newGroup("scheduler", &installSchedulerModule);
        for (const char* name : {"scheduler", "Scheduler", "TaskController", "TaskSignal", "TaskPriorityChangeEvent"})
            deferGlobal(g, name);
        if (!worker) {
            deferGlobal(g, "Scheduling");
            deferMember(g, navigator.get(), "scheduling");
        }
    }
    // bro.math.fromLatex (js/latex.js) on the `bro.math` the roots built.
    {
        ModuleGroup& g = newGroup("math.latex", &installMathLatexModule);
        deferGlobal(g, "__bro_math_from_latex");
        const ev::Persistent math(broMember("math"));
        deferMember(g, math.get(), "fromLatex");
    }
    deferGlobal(newGroup("broadcast_channel", &installBroadcastChannelModule), "BroadcastChannel");
    {
        ModuleGroup& g = newGroup("permission_status", &installPermissionStatusModule);
        for (const char* name : {"Permissions", "PermissionStatus"}) deferGlobal(g, name);
        deferMember(g, navigator.get(), "permissions");
    }
    installAppBadge(navigator.get());
    if (worker) return;
    {
        ModuleGroup& g = newGroup("cookie_store", &installCookieStoreModule);
        for (const char* name : {"cookieStore", "CookieStore", "CookieChangeEvent"}) deferGlobal(g, name);
    }
    {
        ModuleGroup& g = newGroup("presence", &installPresenceModule);
        for (const char* name : {"WakeLock", "WakeLockSentinel"}) deferGlobal(g, name);
        if (canTellUserIdle()) deferGlobal(g, "IdleDetector");
        deferMember(g, navigator.get(), "wakeLock");
    }
    {
        ModuleGroup& g = newGroup("screen_orientation", &installScreenOrientationModule);
        deferGlobal(g, "ScreenOrientation");
        const ev::Persistent screen(ev::globalValue("screen").value);
        deferMember(g, screen.get(), "orientation");
    }
    {
        ModuleGroup& g = newGroup("shared_worker", &installSharedWorkerModule);
        deferGlobal(g, "SharedWorker");
    }
    {
        ModuleGroup& g = newGroup("service_worker", &installServiceWorkerModule);
        for (const char* name : {"ServiceWorker", "ServiceWorkerRegistration", "ServiceWorkerContainer"})
            deferGlobal(g, name);
        deferMember(g, navigator.get(), "serviceWorker");
    }
}

void ensureServiceWorkerModule() {
    if (ModuleGroup* g = findGroup("service_worker")) runGroup(*g);
}

void installDeferredModules() {
    const ev::Persistent bro(ev::globalValue("bro").value);
    engine::Engine* eng = activeExtensionEngine();

    // Core sibling JS APIs (gameai, search, tensor) and optional packs
    // (flora, lm, diffusion, vision, soundml, net, wl, remote).
    {
        ModuleGroup& g = newGroup("gameai", &installGameAiJsApi);
        for (const char* name : {"AI", "AINavGrid", "AINavMesh", "AIAgent", "AIAgentBinding",
                                 "AIUnit", "AIHexNav", "AIWorld", "AIGenericMcts", "AIMcts",
                                 "AIDecoupledMcts", "AITeamMcts", "AIOption", "AIOptionMcts"}) {
            deferGlobal(g, name);
        }
        deferMember(g, bro.get(), "ai");
    }
    if (isPackAvailable(eng, "flora")) {
        ModuleGroup& g = newGroup("flora", [] { installPackRealm("flora"); });
        for (const char* name : packGlobals("flora")) deferGlobal(g, name);
        deferMember(g, bro.get(), "flora");
    }
    {
        ModuleGroup& g = newGroup("search", &installSearchJsApi);
        for (const char* name : {"Regex", "CancellationToken", "FuzzyIndex", "GitignoreMatcher"}) {
            deferGlobal(g, name);
        }
        deferMember(g, bro.get(), "search");
    }
    deferMember(newGroup("geo", &installGeoModule), bro.get(), "geo");
    deferMember(newGroup("linalg", &installLinalgModule), bro.get(), "linalg");
    deferMember(newGroup("cad", &installCadModule), bro.get(), "cad");
    deferMember(newGroup("lottie", &installLottieModule), bro.get(), "lottie");
    deferMember(newGroup("score", &installScoreModule), bro.get(), "score");
    deferOfficeModules(bro.get());
    {
        ModuleGroup& g = newGroup("tensor", &installTensorJsApi);
        deferGlobal(g, "GpuTensor");
        deferMember(g, bro.get(), "tensor");
    }
    if (isPackAvailable(eng, "lm")) {
        ModuleGroup& g = newGroup("lm", [] { installPackRealm("lm"); });
        for (const char* name : packGlobals("lm")) deferGlobal(g, name);
        deferMember(g, bro.get(), "lm");
    }
    if (isPackAvailable(eng, "diffusion")) {
        ModuleGroup& g = newGroup("diffusion", [] {
            if (ModuleGroup* lg = findGroup("lm")) runGroup(*lg);
            if (ModuleGroup* vg = findGroup("vision")) runGroup(*vg);
            installPackRealm("diffusion");
        });
        for (const char* name : packGlobals("diffusion")) deferGlobal(g, name);
        deferMember(g, bro.get(), "diffusion");
        deferMember(g, bro.get(), "triposplat");
        deferMember(g, bro.get(), "motion");
    }
    if (isPackAvailable(eng, "vision")) {
        ModuleGroup& wg = newGroup("vision.wildlife", [] {
            if (ModuleGroup* vg = findGroup("vision")) runGroup(*vg);
            installPackSecondary("vision");
        });
        deferGlobal(wg, "__bro_vision_wildlife");

        ModuleGroup& g = newGroup("vision", [] { installPackRealm("vision"); });
        for (const char* name : packGlobals("vision")) deferGlobal(g, name);
        deferMember(g, bro.get(), "vision");
    }
    if (isPackAvailable(eng, "soundml")) {
        ModuleGroup& g = newGroup("soundml", [] {
            if (ModuleGroup* lg = findGroup("lm")) runGroup(*lg);
            installPackRealm("soundml");
        });
        for (const char* name : packGlobals("soundml")) deferGlobal(g, name);
        for (const char* ns : {"stt", "tts", "diar", "rave", "music",
                               "wake", "kws", "sense", "gesture", "listen"}) {
            deferMember(g, bro.get(), ns);
        }
    }

    {
        ModuleGroup& g = newGroup("element_internals", &installElementInternalsModule);
        for (const char* name : {"ElementInternals", "CustomStateSet"}) deferGlobal(g, name);
        const ev::Persistent proto(htmlElementHostClass().prototype());
        deferMember(g, proto.get(), "attachInternals");
    }
    {
        ModuleGroup& g = newGroup("performance", &installPerformanceEntriesModule);
        for (const char* name :
             {"PerformanceObserver", "PerformanceObserverEntryList", "PerformanceEntry", "PerformanceMark",
              "PerformanceMeasure", "PerformanceResourceTiming", "PerformanceNavigationTiming",
              "PerformancePaintTiming", "LargestContentfulPaint", "PerformanceLongTaskTiming",
              "TaskAttributionTiming", "PerformanceLongAnimationFrameTiming", "PerformanceScriptTiming",
              "PerformanceEventTiming", "LayoutShift", "LayoutShiftAttribution", "EventCounts"})
            deferGlobal(g, name);
        const ev::Persistent performance(ev::globalValue("performance").value);
        for (const char* member :
             {"mark", "measure", "clearMarks", "clearMeasures", "getEntries", "getEntriesByType", "getEntriesByName",
              "clearResourceTimings", "setResourceTimingBufferSize", "eventCounts", "interactionCount", "timing",
              "navigation", "toJSON"})
            deferMember(g, performance.get(), member);
    }
    {
        ModuleGroup& g = newGroup("speech", &installSpeechSynthesisModule);
        for (const char* name : {"speechSynthesis", "SpeechSynthesis", "SpeechSynthesisUtterance", "SpeechSynthesisVoice",
                                 "SpeechSynthesisEvent", "SpeechSynthesisErrorEvent"})
            deferGlobal(g, name);
    }
    {
        ModuleGroup& g = newGroup("trusted_types", &installTrustedTypesModule);
        for (const char* name : {"trustedTypes", "TrustedHTML", "TrustedScript", "TrustedScriptURL", "TrustedTypePolicy",
                                 "TrustedTypePolicyFactory", "SecurityPolicyViolationEvent"})
            deferGlobal(g, name);
    }
    // bro.image.gpu (js/image_gpu.js) on the `bro.image` the roots built.
    {
        ModuleGroup& g = newGroup("image.gpu", &installImageGpuModule);
        deferGlobal(g, "__bro_image_gpu");
        const ev::Persistent image(broMember("image"));
        deferMember(g, image.get(), "gpu");
    }
    // bro.eye.why for an element (js/eye_why.js; host_eye_why.cpp calls it).
    {
        ModuleGroup& g = newGroup("eye.why", [] {
            bronze::embed::runEntry(bro_eye_why_main);
            adoptGlobalProperty("__bro_eye_why");
        });
        deferGlobal(g, "__bro_eye_why");
    }
    // bro.eye.watch (js/eye_watch.js; host_eye_watch.cpp calls it).
    {
        ModuleGroup& g = newGroup("eye.watch", [] {
            bronze::embed::runEntry(bro_eye_watch_main);
            adoptGlobalProperty("__bro_eye_watch");
        });
        deferGlobal(g, "__bro_eye_watch");
    }
    // bro.pdf.view (js/pdf_view.js; host_pdf_read.cpp calls it).
    {
        ModuleGroup& g = newGroup("pdf.view", [] {
            bronze::embed::runEntry(bro_pdf_view_main);
            adoptGlobalProperty("__bro_pdf_view");
        });
        deferGlobal(g, "__bro_pdf_view");
    }
    // Every module of the family, in the boot order: each lists the classes an
    // earlier one lifted in js/module.globals.
    {
        ModuleGroup& g = newGroup("3d", [] {
            installTerrainModule();
            installTileWorldModule();
            installAnimationModule();
            installSceneModule();
            ev::Persistent broRoot(ev::globalValue("bro").value);
            installCreatureApi(broRoot.get());
        });
        for (const char* name : {"Terrain", "TileWorld", "Tween", "AnimationPlayer", "SceneNode", "SceneGraph"}) {
            deferGlobal(g, name);
        }
        for (const char* ns : {"scene", "terrain", "tile_world", "animation", "creature"}) {
            deferMember(g, bro.get(), ns);
        }
    }
    if (isPackAvailable(eng, "net")) {
        ModuleGroup& g = newGroup("net", [] { installPackRealm("net"); });
        for (const char* name : packGlobals("net")) deferGlobal(g, name);
        for (const char* name : kRtcGlobals) deferGlobal(g, name);
        deferMember(g, bro.get(), "net");
    }
    {
        ModuleGroup& g = newGroup("webgl", &installWebGLGlobals);
        for (const char* name : {"WebGL2RenderingContext", "WebGLRenderingContext",
                                 "WebGLBuffer", "WebGLTexture", "WebGLProgram",
                                 "WebGLShader", "WebGLFramebuffer", "WebGLRenderbuffer",
                                 "WebGLVertexArrayObject", "WebGLUniformLocation",
                                 "WebGLSampler", "WebGLSync", "WebGLTransformFeedback",
                                 "WebGLQuery"}) {
            deferGlobal(g, name);
        }
    }
    // navigator.gpu and the GPU* classes, where a canvas may show what they draw.
    if (mayDrawWithGpu()) {
        ModuleGroup& g = newGroup("webgpu", &installWebGPUGlobals);
        for (const char* name : kWebGPUClassGlobals) deferGlobal(g, name);
        for (const char* name : kWebGPUScriptGlobals) deferGlobal(g, name);
        const ev::Persistent navigator(ev::globalValue("navigator").value);
        deferMember(g, navigator.get(), "gpu");
    }
    {
        ModuleGroup& g = newGroup("mesh", &installMeshJsApi);
        for (const char* name : {"Mesh", "PolyMesh", "MeshBVH", "ProgressiveMesh", "SDFGraph",
                                 "CapsuleField", "LSystem", "VoxelChunk", "SkinData",
                                 "Joint", "Skeleton", "SkeletonRig", "RigSpec", "Rig",
                                 "Pose", "AnimationClip", "IK"}) {
            deferGlobal(g, name);
        }
        deferMember(g, bro.get(), "mesh");
        deferMember(g, bro.get(), "rigging");
    }
    // Serial, HID, MIDI and Bluetooth devices (js/devices*.js).
    {
        ModuleGroup& g = newGroup("devices", &installDevicesModule);
        for (const char* name :
             {"Serial", "SerialPort", "HID", "HIDDevice", "HIDConnectionEvent", "HIDInputReportEvent", "MIDIAccess",
              "MIDIPort", "MIDIInput", "MIDIOutput", "MIDIInputMap", "MIDIOutputMap", "MIDIMessageEvent",
              "MIDIConnectionEvent", "Bluetooth", "BluetoothUUID", "BluetoothDevice", "BluetoothRemoteGATTServer",
              "BluetoothRemoteGATTService", "BluetoothRemoteGATTCharacteristic", "BluetoothRemoteGATTDescriptor",
              "BluetoothCharacteristicProperties"}) {
            deferGlobal(g, name);
        }
        const ev::Persistent navigator(ev::globalValue("navigator").value);
        for (const char* name : {"serial", "hid", "requestMIDIAccess", "bluetooth"})
            deferMember(g, navigator.get(), name);
        deferMember(g, bro.get(), "devices");
    }
    {
        ModuleGroup& g = newGroup("themes", &installThemesJsApi);
        deferMember(g, bro.get(), "themes");
    }
    {
        ModuleGroup& g = newGroup("a11y", &installA11yJsApi);
        deferMember(g, bro.get(), "a11y");
    }
    {
        // Already mounted (installCoreApis); what waits for the first touch
        // is the platform backend behind it (startCompositorBackend).
        ModuleGroup& g = newGroup("compositor", &startCompositorBackend);
        deferMember(g, bro.get(), "compositor");
    }
    if (isPackAvailable(eng, "net")) {
        ModuleGroup& g = newGroup("steam", [] { installPackSecondary("net"); });
        deferMember(g, bro.get(), "steam");
    }
    if (isPackAvailable(eng, "wl") && !isGatedNamespace("wl")) {
        ModuleGroup& g = newGroup("wl", [] { installPackRealm("wl"); });
        deferMember(g, bro.get(), "wl");
    }
    if (isPackAvailable(eng, "remote") && !isGatedNamespace("remote")) {
        ModuleGroup& g = newGroup("remote", [] { installPackRealm("remote"); });
        deferMember(g, bro.get(), "remote");
    }
    {
        ModuleGroup& g = newGroup("audio", &installAudioJsApi);
        for (const char* name : {"AudioContext", "AudioNode", "AudioParam",
                                 "AudioDestinationNode", "GainNode", "OscillatorNode", "AudioBuffer",
                                 "AudioBufferSourceNode", "BiquadFilterNode", "AnalyserNode",
                                 "PannerNode", "StereoPannerNode", "DelayNode",
                                 "DynamicsCompressorNode", "WaveShaperNode", "ConvolverNode",
                                 "ChannelSplitterNode", "ChannelMergerNode", "OfflineAudioContext",
                                 "ConstantSourceNode", "IIRFilterNode", "AudioWorklet", "AudioWorkletNode",
                                 "OfflineAudioCompletionEvent", "PeriodicWave", "VoiceAllocator",
                                 "ModMatrix", "MidiInput", "MediaStream",
                                 "MediaStreamAudioSourceNode", "MediaStreamAudioDestinationNode", "Sequence", "SynthGraph",
                                 "VerifiedDspNode", "__nativeGetUserMedia"}) {
            deferGlobal(g, name);
        }
        deferMember(g, bro.get(), "audio");
        deferMember(g, bro.get(), "ear");
    }
    {
        ModuleGroup& g = newGroup("brokit.indexeddb", &installBrokitIndexedDbJsApi);
        for (const char* name : {"indexedDB", "IDBRequest", "IDBOpenDBRequest", "IDBDatabase",
                                 "IDBTransaction", "IDBObjectStore", "IDBIndex", "IDBCursor",
                                 "IDBCursorWithValue", "IDBFactory", "IDBKeyRange", "IDBRecord",
                                 "IDBVersionChangeEvent", "DOMStringList"}) {
            deferGlobal(g, name);
        }
    }
    {
        ModuleGroup& g = newGroup("brokit.compression", &installBrokitCompressionJsApi);
        deferGlobal(g, "CompressionStream");
        deferGlobal(g, "DecompressionStream");
    }
    {
        const ev::Persistent brokitModules(ev::globalValue("__brokit_modules").value);
        {
            ModuleGroup& g = newGroup("brokit.sqlite", &installBrokitSqliteJsApi);
            deferMember(g, brokitModules.get(), "sqlite");
        }
        {
            ModuleGroup& g = newGroup("brokit.zlib", &installBrokitZlibJsApi);
            deferMember(g, brokitModules.get(), "zlib");
        }
        {
            ModuleGroup& g = newGroup("brokit.net", &installBrokitNetJsApi);
            deferGlobal(g, "WebSocketServer");
            for (const char* name : {"net", "dgram", "http", "websocket-server"}) {
                deferMember(g, brokitModules.get(), name);
            }
        }
        {
            ModuleGroup& g = newGroup("brokit.crypto", &installBrokitCryptoJsApi);
            deferMember(g, brokitModules.get(), "crypto");
        }
        {
            ModuleGroup& g = newGroup("brokit.download", &installBrokitDownloadJsApi);
            deferMember(g, brokitModules.get(), "download");
        }
    }
}

}  // namespace bro::bronze_host
