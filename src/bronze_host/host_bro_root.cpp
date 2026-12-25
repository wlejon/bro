// The `bro` and `__bro` roots, and everything mounted on them.
//
// TWO PLAIN OBJECTS are registered as host globals here, each holding one
// plain object per namespace. `bro` carries the public namespaces; `__bro`
// the system panels' namespaces (native_dunder_bro.cpp). Every namespace is
// bound straight onto its object with bronze::embed::bindNamespace /
// bindClass (embed/embed_bind.h), in the native_<ns>.cpp that owns it.
//
// ORDER: roots first (a module's bare reads of `bro` / `__bro` must find
// them registered when its entry runs), then the
// sibling libraries' APIs, once each (installCoreApis), then bro's own
// hand-built values (math, text, gpu, ...), the platform stubs and
// the permission-gated namespaces, then the embed_bind namespaces and the
// wrapper modules over them.

#include "bronze_host/host_proxy.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_extensions.h"
#include "bronze_host/host_eye.h"
#include "bronze_host/host_media.h"
#include "bronze_host/native_creature.h"
#include "bronze_host/native_locale.h"
#include "bronze_host/native_office.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_permissions.h"
#include "bronze_host/host_solve.h"
#include "bronze_host/host_window_open.h"
#include "bronze_host/host_screen_capture.h"
#include "engine/engine.h"
#include "util/log.h"
#include "scene/sdf_gpu_tracer.h"

#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

// A root object with one empty plain object per name. Every allocation is
// rooted before the next one: setProperty may move the root and answers its
// current address.
ev::Persistent makeRoot(const std::vector<const char*>& namespaces) {
    ev::Persistent root(ev::createObject());
    for (const char* name : namespaces) {
        ev::Persistent ns(ev::createObject());
        root.set(ev::setProperty(root.get(), name, ns.get()));
    }
    return root;
}

void publish(const char* name, const ev::Persistent& root) {
    ev::registerGlobal(name, root.get());
}

}  // namespace

// For a namespace not available on this platform or host, the stub reports
// `available: false` and `reason`, and every other property is a function
// that throws that reason.
Value makeUnavailableNamespace(const std::string& name, const std::string& reason) {
    ObjectBuilder base;
    base.set("available", ev::fromBool(false));
    base.set("reason", ev::fromUtf8(reason));

    HostProxyTraps traps;
    traps.methods = base.get();
    traps.get = [name, reason](const std::string& key, Value& out) -> bool {
        std::string err = "bro." + name + " is unavailable: " + reason;
        out = ev::makeFunction([err](Value, std::span<const Value>) -> Value {
            return ev::throwError(err.c_str());
        }, 0);
        return true;
    };
    traps.has = [](const std::string& key) -> bool {
        return key == "available" || key == "reason";
    };
    traps.ownKeys = []() -> std::vector<std::string> {
        return { "available", "reason" };
    };
    return makeHostProxy(std::move(traps));
}

void installBroRoots(engine::Engine& engine) {
    // Stack-rooted during setup; publish() registers both on the realm's global
    // table so each compartment's realm owns its own roots without leaking.
    ev::Persistent broRoot(makeRoot({"time", "server", "window", "settings", "mesh", "net", "rigging", "gizmo",
                                     "scene", "terrain", "tile_world", "animation", "lm",
                                     "rave", "music", "motion", "mic", "loopback", "sense", "gesture", "wake", "kws", "listen",
                                     "triposplat", "diffusion", "vision", "diar", "stt", "tts",
                                     "flora", "tensor", "ai", "search", "profiler", "models", "dynamics",
                                     "wl", "remote", "cas", "camera", "broadcast", "video"}));
    ev::Persistent dunderRoot(
        makeRoot({"splash", "viewport", "perf", "bronze", "menu", "settingsUI", "inspector", "captions", "privacy", "power"}));
    ev::Persistent* bro = &broRoot;
    ev::Persistent* dunder = &dunderRoot;
    publish("bro", broRoot);
    publish("__bro", dunderRoot);

    // Core sibling JS APIs (packs/core_*.cpp), onto the roots just published.
    installCoreApis(engine);
    {
        ev::Persistent math(makeBroMathValue());
        ev::setProperty(bro->get(), "math", math.get());
    }
    {
        ev::Persistent text(makeBroTextValue());
        ev::setProperty(bro->get(), "text", text.get());
    }
    {
        ev::Persistent gpu(makeBroGpuValue());
        ev::setProperty(bro->get(), "gpu", gpu.get());
    }
    {
        ev::Persistent ad(makeBroAdValue());
        ev::setProperty(bro->get(), "ad", ad.get());
    }
    {
        ev::Persistent prob(makeBroProbValue());
        ev::setProperty(bro->get(), "prob", prob.get());
    }
    {
        ev::Persistent timeline(makeBroTimelineValue());
        ev::setProperty(bro->get(), "timeline", timeline.get());
    }
    {
        // The SDF tracer's cached pipelines go before the engine's device.
        // Once per engine.
        static engine::Engine* s_engine = nullptr;
        if (s_engine != &engine) {
            s_engine = &engine;
            engine.addShutdownHook([] { scene::SdfGpuTracer::releasePipelines(); });
        }
    }
    {
        ev::Persistent menu(makeBroMenuValue());
        ev::setProperty(bro->get(), "menu", menu.get());
    }
    {
        ev::Persistent media(makeBroMediaValue());
        ev::setProperty(bro->get(), "media", media.get());
    }
    {
        ev::Persistent locale(makeBroLocaleValue());
        ev::setProperty(bro->get(), "locale", locale.get());
    }
    {
        ev::Persistent eye(makeBroEyeValue(true));
        ev::setProperty(bro->get(), "eye", eye.get());
    }
    {
        ev::Persistent verify(makeBroVerifyValue());
        ev::setProperty(bro->get(), "verify", verify.get());
    }
    {
        ev::Persistent app(makeBroAppValue());
        ev::setProperty(bro->get(), "app", app.get());
    }
    attachBroSolveApis(bro->get());

    // bro.terminal: the <terminal> element's namespace (host_element_terminal.cpp).
    {
        ev::Persistent terminal(makeBroTerminalValue());
        ev::setProperty(bro->get(), "terminal", terminal.get());
    }

    // Platform-gated unavailable namespace stubs (Proxy throwing on any call)
    auto setUnavailable = [&](const char* name, const char* reason) {
        ev::Persistent stub(makeUnavailableNamespace(name, reason));
        ev::setProperty(bro->get(), name, stub.get());
    };

#ifndef __linux__
    setUnavailable("seat", "only available on Linux");
#endif
    mountUnavailablePackNamespaces(engine, bro->get());
    // Host-extension root APIs (helm desktop runtime): mounted before permission
    // gating and before unavailable-stub fallback for unmounted extensions.
    if (engine.installHostRootApis()) {
        engine.installHostRootApis()(engine);
    }
    static constexpr const char* kDesktopExt[] = {
        "apps", "vfs", "thumb", "cred", "sys", "portal", "clip",
        "mpris", "pulse", "conf", "decor", "keys", "ime",
    };
    for (const char* name : kDesktopExt) {
        if (ev::isUndefined(ev::getProperty(bro->get(), name))) {
            setUnavailable(name, "helm host extension (not built into standalone bro)");
        }
    }
    // The privileged namespaces, by what the app is granted
    // (host_permissions.cpp, engine/capabilities.h).
    installAccessPolicy();
    installGatedNamespaces(bro->get());
    installPermissionsPump(engine);
    {
        // installBroWindowOpen roots it and installs `parent` as well.
        Value broWin = ev::getProperty(bro->get(), "window");
        if (ev::isObject(broWin)) {
            ev::Persistent w(broWin);
            installBroWindowOpen(w.get());
            installBroWindowScreenCapture(w.get());
        }
    }

    installTimeApi(bro->get());
    installGizmoApi(bro->get());
    installPathsApi(bro->get());
    installSpellingApi(bro->get());
    installServerApi(bro->get());
    installProfilerApi(bro->get());
    installModelsApi(bro->get());
    installCasApi(bro->get());
    installZipApi(bro->get());
    installPdfReadApi(bro->get());
    installPdfPrintApi(bro->get());
    installPdfCheckApi(bro->get());
    installPdfPagesApi(bro->get());
    installOcrApi(bro->get());
    installCameraApi(bro->get());
    installBroadcastApi(bro->get());
    installSettingsObserver(engine);
    installWindowApi(bro->get());
    installSettingsApi(bro->get());
    installVideoOutputApi(bro->get());
    installDunderBroApi(dunder->get());
    installDynamicsApi(bro->get());
    registerProfilerMainThread();
}

// `bro.<ns>.available` on every feature-gated namespace: the compiled-out
// stub (makeUnavailableNamespace) answers false, so a compiled-in namespace
// must answer TRUE rather than undefined — `if (bro.tts.available)` is the
// documented probe (docs/*-api.js) and a missing flag reads as "no". Runs
// after every wrapper module has mounted, so it decorates the final objects;
// a namespace that already carries `available` (a sibling that reports its
// own runtime probe, e.g. bro.net's transport) is left alone.
void markAvailableNamespaces() {
    static const char* const kGated[] = {
        "tts", "lm", "stt", "diar", "net", "ai", "gesture", "gizmo", "kws",
        "listen", "motion", "rave", "music", "sense", "triposplat", "vision", "wake", "diffusion",
        "tensor", "flora", "media", "mesh", "rigging", "scene", "terrain",
        "tile_world", "animation", "mic", "loopback", "conf", "themes", "keys", "search",
        "apps", "vfs", "thumb", "a11y",
        "displays", "cred", "seat", "portal", "sys", "compositor", "wl",
        "decor", "clip", "mpris", "pulse", "ime", "permissions", "dynamics", "audio", "cas", "verify",
        "timeline", "camera", "broadcast",
    };
    auto decorate = [](Value nsIn) {
        if (!ev::isObject(nsIn)) return;
        // Rooted across the read, which may run a getter and allocate.
        ev::Persistent ns(nsIn);
        Value cur = ev::getProperty(ns.get(), "available");
        if (!ev::isUndefined(cur)) return;
        ev::setProperty(ns.get(), "available", ev::fromBool(true));
    };
    // A namespace whose module has not run yet (installDeferredModules) is
    // skipped: reading it would run the module. Its group calls this again
    // once it has.
    ev::GlobalValue broG = ev::globalValue("bro");
    if (broG.found && ev::isObject(broG.value)) {
        ev::Persistent root(broG.value);
        for (const char* name : kGated) {
            if (isDeferredName(name)) continue;
            // A gated namespace: reading anything off its proxy is a use,
            // which may ask now; it answers `available` itself
            // (host_permissions.cpp).
            if (isGatedNamespace(name)) continue;
            decorate(ev::getProperty(root.get(), name));
        }
    }
}

// The worker realm's roots, the same shape as the main realm's cut down to
// what a worker owns: `bro` with the namespaces below, the sibling
// libraries' compute APIs (installWorkerCoreAndPackApis), then the namespaces and
// wrapper modules a worker carries, bound on THIS thread (HostClass
// constructors and prototypes are per realm). The engine-bound namespaces
// (time, window, settings, the scene, audio) are not here at all.
void installWorkerBroRoot() {
    ev::Persistent broRoot(makeRoot({"net", "server", "motion", "dynamics", "flora", "lm",
                                     "stt", "tts", "diar", "rave", "music",
                                     "vision", "diffusion", "triposplat", "cas"}));
    ev::Persistent* bro = &broRoot;
    publish("bro", broRoot);

    installWorkerCoreAndPackApis();
    {
        ev::Persistent math(makeBroMathValue());
        ev::setProperty(bro->get(), "math", math.get());
    }
    {
        ev::Persistent gpu(makeBroGpuValue());
        ev::setProperty(bro->get(), "gpu", gpu.get());
    }
    {
        ev::Persistent ad(makeBroAdValue());
        ev::setProperty(bro->get(), "ad", ad.get());
    }
    {
        ev::Persistent prob(makeBroProbValue());
        ev::setProperty(bro->get(), "prob", prob.get());
    }
    {
        ev::Persistent timeline(makeBroTimelineValue());
        ev::setProperty(bro->get(), "timeline", timeline.get());
    }
    {
        ev::Persistent media(makeBroMediaValue());
        ev::setProperty(bro->get(), "media", media.get());
    }
    {
        ev::Persistent eye(makeBroEyeValue(false));
        ev::setProperty(bro->get(), "eye", eye.get());
    }
    attachBroSolveApis(bro->get());

    auto setUnavailable = [&](const char* name, const char* reason) {
        ev::Persistent stub(makeUnavailableNamespace(name, reason));
        ev::setProperty(bro->get(), name, stub.get());
    };
    installServerApi(bro->get());
    installCasApi(bro->get());
    installZipApi(bro->get());
    installPdfReadApi(bro->get());
    installPdfCheckApi(bro->get());
    installOcrApi(bro->get());
    installDynamicsApi(bro->get());
    installCreatureFlesh(bro->get());
    setUnavailable("verify", "requires main-realm DOM and Engine access");
    mountUnavailableWorkerPackNamespaces(bro->get());
    static constexpr const char* kDesktopExtWorker[] = {
        "apps", "vfs", "thumb", "cred", "sys", "portal", "clip",
        "mpris", "pulse", "conf", "decor", "keys", "ime",
    };
    for (const char* name : kDesktopExtWorker) {
        setUnavailable(name, "helm host extension (not built into standalone bro)");
    }
    markAvailableNamespaces();
}

// What a confined Worker computes with: maths, meshes and rigs, a creature's
// flesh, the game AI, and physics worlds of its own.
void installConfinedBroRoot() {
    ev::Persistent bro(makeRoot({"dynamics"}));
    publish("bro", bro);
    installWorkerCoreWorldApis();  // mesh, rigging, ai
    {
        ev::Persistent math(makeBroMathValue());
        ev::setProperty(bro.get(), "math", math.get());
    }
    installDynamicsApi(bro.get());
    installCreatureFlesh(bro.get());
    markAvailableNamespaces();
}

}  // namespace bro::bronze_host
