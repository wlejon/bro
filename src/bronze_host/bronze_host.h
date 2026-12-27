#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Public surface of the bronze host layer (src/bronze_host/README.md): the
// one call a host executable makes between constructing the Engine and
// running the compiled program.

namespace bro::engine {
class Engine;
struct ScriptEntry;
}
namespace bro::dom {
class Document;
class Element;
}

namespace bro::bronze_host {

/// Register the browser-shaped host globals a bronze-compiled app
/// reads — document, window, self, requestAnimationFrame,
/// cancelAnimationFrame, performance, WebGL2RenderingContext, the four timer
/// functions, Image — and hook the frame seam into
/// `engine`'s frame loop (Engine::onFrame). That seam is what advances the
/// clock, delivers host completions, fires timers and rAF, and performs the
/// microtask checkpoint the compiled program's promises need; without it a
/// promise queued after the top level would never run.
///
/// There is no hand-kept list of what this registers: registeredHostGlobals()
/// below reads the names back off bronze's registry, and that enumeration is
/// what every compile (`EvalOptions::hostGlobals`, at run time or for an
/// installed app's ahead-of-time build) is given. A name a compiled program reads must be in
/// that list AND registered, and with one source for both it cannot be one
/// without the other.
///
/// Call AFTER the Engine exists and BEFORE bronze::embed::runMain(): the
/// program's top level runs inside runMain, and a global it reads must
/// already be registered. Once per Engine, in a realm of that Engine's own.
void installWebHostGlobals(engine::Engine& engine);

/// Whether installWebHostGlobals has been called for the Engine there is.
bool isWebHostGlobalsInstalled();

/// ScriptHostBridge's (engine/host_runtime_bridge.h): one Engine at a time.
void beginEngine(const engine::Engine& engine);
void endEngine(const engine::Engine& engine, bool endsWithProcess);

/// Every host global registered on the CALLING thread, in registration
/// order — bronze's registry is per-thread, so on the main thread this is
/// what installWebHostGlobals (and anything registered after it) put in, and
/// on a worker thread it is that worker's own realm. This is the compile-time
/// half of the host-globals contract, taken from the run-time half rather
/// than typed beside it.
std::vector<std::string> registeredHostGlobals();

/// How long (ms of the host clock, which runs at bro.time's scale) until the
/// next frame has script work: 0 while a requestAnimationFrame callback,
/// promise job or host task waits, else until the earliest timer; +infinity
/// with none. The windowed loop's idle wait ends there.
double hostFrameDueInMs();

/// The same without requestAnimationFrame: 0 while a promise job waits, else
/// until the earliest timer (setTimeout, setInterval, requestIdleCallback);
/// +infinity with none. An action's settle (wait-idle --settle) waits out the
/// timers due soon after it, which a rAF loop that runs every frame does not
/// say anything about.
double hostTimerDueInMs();

/// Whether brokit has an outbound fetch or async fs call in flight.
bool brokitHasWorkInFlight();

/// Block the calling thread up to `timeoutMs` milliseconds until any brokit
/// socket is ready for I/O or wakeHostServerWait() is called.
bool waitHostServerEvents(double timeoutMs);

/// Wake a thread blocked in waitHostServerEvents() (safe from any thread or signal handler).
void wakeHostServerWait();

/// Clear active setTimeout and setInterval timers and tasks on reload.
void clearHostTimers();

/// Reset expandos added to globalThis across an app reload.
void resetGlobalExpandos();

/// The running code's document: its compartment's (host_compartment.h). Each
/// sub-document (an iframe, a secondary window, a system panel, an appview)
/// runs in a compartment of its own.
dom::Document* currentHostDocument();
void clearHostDocument(dom::Document* doc);
void clearHostElementsForDocument(dom::Document* doc);
void clearHostTimersForDocument(dom::Document* doc);
void clearHostAnimationFramesForDocument(dom::Document* doc);
/// What the process is building now, one line a kind with its count
/// ("compiling shaders 2", "building CPU kernels 1", ...): scene shader
/// stages, pipelines, kernel modules, kernels' CPU builds, the code cache's
/// native modules (host_building.cpp). Nothing when nothing is.
void buildingWork(std::vector<std::string>& out);
/// bro.building(): buildingWork's lines, for a page's loading screen.
void installBuilding();
/// The compartment of a sub-document is torn down with it: what its code
/// holds open is revoked and its realm goes (host_compartment.h).
void destroyCompartmentForDocument(const dom::Document* doc);
void clearParsedDocuments();
void clearParsedDocumentsForCompartment(uint64_t compartmentId);

/// Canvas cleanup across element destruction and app reload.
void clearHostCanvases();
void cleanupCanvasForElement(dom::Element* el);

/// DOM event listener cleanup.
void clearAllElementListeners();
void clearElementListenersForDocument(dom::Document* doc);

/// Custom elements registry reset.
void resetCustomElementsRegistry();

/// Dynamic module compilation cache and temporary module cleanup.
void clearDynamicModules();

/// Deliver media query changes to matchMedia listeners.
void deliverHostMediaQueryChanges();
void clearHostMediaQueries();

/// Clear persistent menu callbacks on app reload.
void clearMenuHandlers();

/// Forget the page's bro.app `instance` listeners (and `oninstance`) on app
/// reload: they are the old realm's functions, and a launch handed over after
/// the reload called into it. A launch arriving before the new page listens is
/// held for it, as at startup.
void clearAppInstanceListeners();
void clearAppUpdateHandler();  // bro.app.update.onchange

/// Cancel and drain in-flight async sibling jobs and per-realm listeners of
/// the core and loaded packs on app reload (host_extensions.cpp).
void shutdownPackApisForReload();

/// Destroy every bro.dynamics World owned by the calling thread before thread or
/// engine teardown so Box3D worker threads join outside the OS loader lock.
void releaseDynamicsWorlds();

/// Terminate and join all active worker threads on shutdown.
void terminateAllWorkers();
/// Has every worker's thread end, and waits so long for them in all. False
/// when one still runs: it is in a native call, and may use anything.
bool stopWorkers(double waitMs);
// A reload: every Worker the page made stops, its queued replies dropped and
// its handlers released (a browser ends a page's dedicated workers with it).
void detachAllWorkersForReload();
// A reload: brokit's async state that belongs to the page ends with it, its
// fetches, sockets, fs watchers, pending fs promises and spawned children,
// none of them settled or called back (host_brokit.cpp).
void resetBrokitForReload();

/// The JS heap as bronze accounts for it, for `bro-ctl mem`.
struct JsMemoryStats {
    size_t heapUsed = 0;
    size_t heapCommitted = 0;
    size_t heapReserved = 0;
    uint64_t collections = 0;
};
JsMemoryStats jsMemoryStats();
/// Gone idle (main thread, no script running): a minor collection, then the
/// JS heap's unused young pages handed back. Returns the bytes released.
size_t releaseIdleJsHeap();
/// Gone idle: the MIR bodies of every compiled script function whose code
/// exists are dropped; bronze builds one again when a tier-up or a deopt
/// needs it. Returns the bytes released (0 while a compile is reading).
size_t releaseIdleCompiledBodies();
/// Script function bodies built (first builds and builds again), released,
/// and the bytes the ones held now keep. Walks every function: for `mem`.
struct CompiledBodyStats {
    uint64_t built = 0;
    uint64_t released = 0;
    size_t liveBytes = 0;
};
CompiledBodyStats compiledBodyStats();
/// The main realm's deferred wrapper-module groups (host_js_modules.h,
/// installDeferredModules) not yet entered, and those a program has touched,
/// as space-separated labels ("3d net motion ...").
std::string deferredModuleGroups();
std::string loadedModuleGroups();

/// Run sub-document scripts within its document scope and realm gating.
void runHostSubDocScripts(engine::Engine& engine, dom::Document* subDoc,
                          const std::vector<engine::ScriptEntry>& scripts,
                          const std::string& appDir, const std::string& basePath,
                          bool isChild);

/// Notify document that all system panels are ready.
void triggerPanelsReady(dom::Document* doc);

/// Call a system panel's `window.<hook>()` (__onResize, __onMenuChanged,
/// __onInspectorChanged), if it has one.
void triggerPanelHook(dom::Document* doc, const char* hook);

/// Notify splash document to begin dismiss animation.
void triggerSplashDismiss(dom::Document* doc);

}  // namespace bro::bronze_host
