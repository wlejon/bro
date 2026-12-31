// The minimal DOM a bronze-compiled three.js app touches: document (create a
// canvas, append it), the canvas element itself (size, style, getContext),
// window (sizes, DPR, resize listeners), and requestAnimationFrame driven by
// Engine::onFrame. Everything else the web platform offers is deliberately
// absent — an unknown createElement tag is a named refusal, not a stub that
// fails later.
//
// What is HERE: the frame seam (hostFrame), document, the canvas object, and
// installWebHostGlobals. What moved out, and where to look for it: the
// `window` object to dom_window.cpp, localStorage to dom_storage.cpp, the gamepad surface and the navigator
// base object to dom_gamepad.cpp, navigator's clipboard and getBattery to
// host_navigator.cpp, the element surface to host_element*.cpp.
//
// bronze already provides `console` from its own runtime (rt_print.cpp), so
// no console is registered here — duplicating it would shadow the builtin
// ladder for nothing (host globals lose to builtins anyway; see
// runtime/host_globals.h).
//
// LIFETIME MODEL: one process-lived HostState (never freed — the
// Engine::onFrame convention: callbacks register once and are never
// unregistered, so their captures must outlive the loop). Bronze Values held
// across frames (canvas objects, rAF callbacks, listeners) live in
// embed::Persistent slots; dom::Element pointers are owned by the Document
// and outlive the compiled program's run.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_context.h"
#include "bronze_host/webgl_internal.h"
#include "bronze_host/host_canvas2d.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_inserted_scripts.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_eye_creative.h"
#include "bronze_host/host_file_system.h"
#include "bronze_host/host_fullscreen.h"
#include "bronze_host/host_repeatable.h"
#include "bronze_host/host_offscreen_canvas.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_media_session.h"
#include "bronze_host/host_video_picture.h"
#include "bronze_host/host_notification.h"
#include "bronze_host/host_web_globals.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_touch.h"
#include "bronze_host/eval.h"

#include <broaudio/api.h>
#include "bronze_host/host_headless.h"
#include "bronze_host/host_control.h"
#include "util/main_loop_wake.h"
#include "bronze_host/host_script_log.h"
#include "bronze_host/host_gc.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_range.h"
#include "bronze_host/host_selected_content.h"
#include "bronze_host/host_selection.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_global_sync.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_membrane.h"
#include "bronze_host/host_appview.h"
#include "bronze_host/host_rejection_events.h"
#include "bronze_host/host_template.h"
#include "bronze_host/host_window_open.h"
#include "bronze_host/host_intl.h"
#include "bronze_host/host_dom_events_types.h"
#include "bronze_host/host_storage.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_performance_entries.h"
#include "bronze_host/host_scheduler.h"
#include "bronze_host/host_speech_synthesis.h"
#include "bronze_host/host_service_worker.h"
#include "bronze_host/host_web_animations.h"
#include "bronze_host/host_worker_role.h"
#include "cdp/cdp.h"

#include "engine/engine.h"
#include "layout/form_validation.h"
#include "layout/image_loading.h"
#include "render/animated_image.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_target.h"
#include "css/parser.h"
#include "util/log.h"
#include "support/debug_script.h"  // bronze's
#include <unordered_set>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

struct RafEntry {
    int32_t id;
    dom::Document* doc = nullptr;
    ev::Persistent fn;
};

struct HostFrameState {
    std::vector<RafEntry> rafPending;
    std::unordered_set<int32_t> rafActiveBatchCancelled;
    int32_t nextRafId = 1;
    // The rAF/performance clock: accumulated scaled-frame deltas, so
    // timestamps here advance exactly as the engine's own rAF timestamps do
    // (paused while bro.time is paused, virtual under headless advanceTime).
    double clockMs = 0.0;
    // hostNowMs: when the page's clock began, whether a frame has moved it
    // yet, and the last time read, which no later reading is before.
    double beganWallMs = util::currentTimeMs();
    bool framed = false;
    double lastReadMs = 0.0;
};

HostFrameState& frameState() {
    return hostContext().slot<HostFrameState>(HostSlot::Frame);
}

HostFrameState* frameStateIfPresent() {
    return hostContext().slotIfPresent<HostFrameState>(HostSlot::Frame);
}

// ---------------------------------------------------------------------------
// requestAnimationFrame
// ---------------------------------------------------------------------------

// REENTRANCY: the pending list is MOVED OUT before any callback runs,
// so a callback that registers another rAF appends to the fresh list (fires next frame),
// and a cancelAnimationFrame from inside a callback cancels matching entries in both
// not-yet-moved future entries and the currently executing batch.
void fireAnimationFrames() {
    HostFrameState& fs = frameState();
    if (fs.rafPending.empty()) return;

    std::vector<RafEntry> current = std::move(fs.rafPending);
    fs.rafPending.clear();
    fs.rafActiveBatchCancelled.clear();

    // A hidden system panel's callbacks wait, in order, ahead of anything
    // registered this frame (SystemPanels::isHidden).
    std::vector<RafEntry> waiting;
    engine::Engine* eng = hostContext().engine;
    for (RafEntry& entry : current) {
        if (fs.rafActiveBatchCancelled.count(entry.id)) {
            continue;
        }
        if (eng && eng->systemPanels().isHidden(entry.doc)) {
            waiting.push_back(std::move(entry));
            continue;
        }
        // An entry of the compartment of the document that asked for it; one
        // torn down since gets nothing.
        runEntry(entry.doc, EntryKind::Async, [fn = entry.fn, clockMs = fs.clockMs] {
            Value ts = ev::fromDouble(clockMs);
            ev::CallResult r = ev::call(fn.get(), ev::undefined(), std::span<const Value>(&ts, 1));
            if (r.thrown) {
                ev::Persistent thrown(r.value);
                reportBronzeError("requestAnimationFrame", thrown.get());
            }
        });
        ev::drainMicrotasks();  // its promise jobs come before the next callback
    }
    if (!waiting.empty()) {
        std::vector<RafEntry> carried;
        for (RafEntry& entry : waiting) {
            if (!fs.rafActiveBatchCancelled.count(entry.id)) carried.push_back(std::move(entry));
        }
        for (RafEntry& entry : fs.rafPending) carried.push_back(std::move(entry));
        fs.rafPending = std::move(carried);
    }
    fs.rafActiveBatchCancelled.clear();
}

// ---------------------------------------------------------------------------
// The frame seam
// ---------------------------------------------------------------------------

// Everything this layer does per frame, in one place, fired from
// Engine::onFrame — which the engine calls at the point its own rAF fires
// (engine_frame.cpp step 3a, headless_api.cpp's advanceTime step, and the
// server tick), under rAF's pause gate, with the delta the scaled clock
// actually advanced by.
//
// THE ORDER, and what each position is answering to:
//
//  0. The realms of compartments torn down while their own code was on the
//     stack (a window closing itself) go, now that none of it is.
//
//  0b. Each appview suspended at its slice runs one more, then what queued
//     for it meanwhile (host_compartment.h, runEntry); and a page whose app
//     the runtime stopped hears `terminated`. Before this frame's timers and
//     rAF queue new entries behind them.
//
//  1. A leftover drain. Any task that enqueued a bronze job after we returned
//     last frame — e.g. a listener dispatched during input processing — is
//     drained here before advancing time and firing frame callbacks.
//     Draining here costs a queue check when there is nothing to do and ensures
//     jobs are processed without waiting an extra frame.
//     It matters because an unhandled rejection is only REPORTED at quiescence:
//     nobody ever hears about.
//
//  2. The clock. Advanced before anything reads it, so a timer deadline, an
//     rAF timestamp and performance.now() inside one frame all agree.
//
//  3. Host tasks — image loads. Before rAF, because that is where the web
//     runs a load event relative to the rendering steps, and because it lets
//     a texture that finished decoding be uploaded by the very frame that
//     learns about it rather than the next one. brokit's polled completions
//     (fetch, WebSocket, sockets, fs.watch; host_brokit.cpp) are host tasks
//     of the same kind and are pumped in the same position.
//
//  4. Timers, then 5. rAF. The order bro's own loop uses (timers_->tick at
//     step 2, fireAnimationFrames at step 3a). Between them, 4d: animations
//     brought to this frame's time and their events sent, as the web's
//     "update animations and send events" step is (host_web_animations.h).
//
//     Every task, timer and rAF callback has its microtask checkpoint right
//     after it, before the next one runs.
//
//  6. The microtask checkpoint of the frame, whatever queued the jobs, AFTER
//     rAF: a job left here would run in the next frame, against that frame's
//     state, and a rejection of the last frame before shutdown would never be
//     reported at all.
//
//  6b. The observer pass — ResizeObserver, then IntersectionObserver
//     (js/observers.js, over host_observer_hooks.cpp). After the checkpoint,
//     which is where the web's "update the rendering" puts them: a mutation
//     made in an rAF callback has been reported (MutationObserver delivers
//     from a microtask) before the box it changed is measured, so a resize
//     entry describes the box as it ended up rather than mid-edit. The pass
//     reads geometry, and a geometry read lays the document out first, so
//     "after layout" is what it measures. Its own callbacks' promise jobs
//     drain at 6c.
//
//  7a. The detached-tree sweep (host_node_sweep.cpp). Last, after every
//     callback and checkpoint of the frame: its pass takes wrappers off the
//     roots for the length of one collection, which is only safe with no
//     program code left to run, and the WeakRefs it reads groups back through
//     rely on the checkpoint above having released what they kept.
//
// NOT here: broaudio's per-frame tick (audioFramePump below). Audio plays in
// real time whether or not bro.time is paused, so its automation, `onended`
// and mic chunks ride the engine's ungated frame pump rather than this
// pause-gated seam.
thread_local std::vector<ev::Persistent*> tl_deferredPersistents;

void enqueueDeferredPersistent(ev::Persistent* p) {
    if (p) tl_deferredPersistents.push_back(p);
}

void hostFrame(double dtMs) {
    drainDeferredPersistents();                          // 0a
    reapDeadCompartments();                              // 0
    serviceCompartmentFibers();                          // 0b
    HostFrameState& fs = frameState();
    // A page that is still starting has its files before its first frame. One
    // that runs waits for them once a frame, and briefly: a small file is there
    // in time, and a slow disk holds no frame up.
    const bool running = fs.framed;
    drainMicrotasksAndLocalFetches(false, running ? 0.0 : 8.0);   // 1
    fs.clockMs += dtMs;                                  // 2
    if (!fs.framed) {
        // The page's scripts have run since its clock began, and may have read
        // it (hostNowMs): the first frame is not before what they read.
        fs.clockMs = std::max(fs.clockMs, hostNowMs());
        fs.framed = true;
    }
    noteRunClock(fs.clockMs);
    beginFrameTiming();                                  //     (host_performance_entries.h)
    drainHostTasks();                                    // 3
    pumpBrokitTicks();                                   // 3b
    drainWorkerMessages();                               // 3c
    drainThreadMailbox();                                //     (host_realm_link.h)
    serviceWorkerFrame();
    reapRoleWorkers();
    pollNet();                                           // 3d
    drainSteamEvents();                                  // 3e
    drainHostWindowMessages();                           // 3f
    runScheduledTasks(TaskPriority::UserBlocking);       // 3g, scheduler.postTask
    markFrameTiming(FrameSpan::Tasks);
    fireHostTimers(fs.clockMs);                          // 4
    markFrameTiming(FrameSpan::Timers);
    runScheduledTasks(TaskPriority::UserVisible);        // 4b
    markFrameTiming(FrameSpan::Tasks);
    fireVideoFrameCallbacks(fs.clockMs);                 // 4c
    updateAnimationsAndSendEvents();                     // 4d
    fireAnimationFrames();                               // 5
    drainMicrotasksAndLocalFetches(/*always=*/true, running ? 0.0 : 8.0);   // 6
    markFrameTiming(FrameSpan::Animation);
    fireHostObserverFrame();                             // 6b
    deliverWebAnimationFinishEvents();
    drainMicrotasksAndLocalFetches(/*always=*/true, running ? 1.0 : 8.0);   // 6c
    markFrameTiming(FrameSpan::Observers);
    showOffscreenCanvases();
    fireEyeWatchFrame();                                 // 6d, what bro.eye.watch looks at
    runScheduledTasks(TaskPriority::Background);         // 6e
    markFrameTiming(FrameSpan::Tasks);
    endFrameTiming();
    hostDomSweepFrame(dtMs);                             // 7a
    hostNotifyIdleFrame(dtMs);                           // 7
    flushHostStorage();
}

// ---------------------------------------------------------------------------
// Free-function globals
// ---------------------------------------------------------------------------

Value makeRequestAnimationFrame() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            Value fn = argAt(a, 0);
            if (!ev::isFunction(fn)) {
                return ev::throwTypeError(
                    "requestAnimationFrame: first argument must be a function");
            }
            HostFrameState& fs = frameState();
            int32_t id = fs.nextRafId++;
            engine::Engine* eng = hostContext().engine;
            dom::Document* curDoc = currentHostDocument() ? currentHostDocument() : (eng ? eng->document() : nullptr);
            fs.rafPending.push_back({id, curDoc, ev::Persistent(fn)});
            return ev::fromDouble(id);
        },
        1);
}

Value makeCancelAnimationFrame() {
    return ev::makeFunction(
        [](Value, std::span<const Value> a) {
            int32_t id = i32At(a, 0);
            HostFrameState& fs = frameState();
            auto& pending = fs.rafPending;
            for (auto it = pending.begin(); it != pending.end(); ++it) {
                if (it->id == id) {
                    pending.erase(it);
                    break;
                }
            }
            fs.rafActiveBatchCancelled.insert(id);
            return ev::undefined();
        },
        1);
}

}  // namespace

std::shared_ptr<ev::Persistent> makeDeferredPersistent(Value v) {
    return std::shared_ptr<ev::Persistent>(new ev::Persistent(v), &enqueueDeferredPersistent);
}

void drainDeferredPersistents() {
    if (tl_deferredPersistents.empty()) return;
    std::vector<ev::Persistent*> batch;
    batch.swap(tl_deferredPersistents);
    for (ev::Persistent* p : batch) delete p;
}

double hostFrameDueInMs() {
    HostFrameState* fs = frameStateIfPresent();
    if (!fs) return std::numeric_limits<double>::infinity();
    if (!fs->rafPending.empty() || ev::microtasksPending()) return 0.0;
    // A picture finished decoding off the page thread: the frame pump has its
    // load to settle and its paint to redo.
    if (layout::imageSettlesPending() || scheduledTasksPending() || performanceFrameDue()) return 0.0;
    double due = std::min(nextHostTimerDueMs() - fs->clockMs, speechDueInMs());
    due = std::min(due, ev::nextAsyncAtomicsTimeoutMs());
    // A painted animated image's next frame (render/animated_image.h), on
    // the engine's clock.
    if (engine::Engine* eng = hostContext().engine) {
        const double animDue = render::nextImageAnimationDueMs();
        if (animDue != std::numeric_limits<double>::infinity())
            due = std::min(due, animDue - eng->clock().now());
    }
    return std::max(0.0, due);
}

double hostTimerDueInMs() {
    HostFrameState* fs = frameStateIfPresent();
    if (!fs) return std::numeric_limits<double>::infinity();
    if (ev::microtasksPending() || scheduledTasksPending()) return 0.0;
    double due = nextHostTimerDueMs() - fs->clockMs;
    due = std::min(due, ev::nextAsyncAtomicsTimeoutMs());
    return std::max(0.0, due);
}

void clearHostAnimationFramesForDocument(dom::Document* doc) {
    if (doc) clearVideoFrameCallbacks(doc);
    HostFrameState* fs = frameStateIfPresent();
    if (!fs || !doc) return;
    auto it = std::remove_if(fs->rafPending.begin(), fs->rafPending.end(),
                             [doc](const RafEntry& e) { return e.doc == doc; });
    fs->rafPending.erase(it, fs->rafPending.end());
}

// The same surface the `document` global has — createElement, the queries, the
// element accessors, the event-target delegation — bound to `doc` instead of to
// whatever the engine is showing. host_parser.cpp hands DOMParser results
// through here, which is why it exists at all: the builder itself is private to


Value makeBrandConstructor(const char* name) {
    std::string msg = std::string("bronze host ") + name +
                      ": an instanceof brand only, not constructible";
    return ev::makeFunction(
        [msg](Value, std::span<const Value>) { return ev::throwTypeError(msg); }, 0);
}

// The text a thrown value is reported with.
//
// The exception policy for an app inline in another's page (a compartment):
// its uncaught exception goes to ITS window's `error` event, and is logged
// with the app named, and the app (and its host page) carry on. bronze attaches NO `stack` and no
// source position to an Error it raises (runtime/exception.h: "bronze has no
// stack to print, which is a deliberate divergence from node"; the JIT's
// `retainSource` keeps source text for Function.prototype.toString only), so
// the best a report can carry is what the value itself says:
//   - `stack`, when a program or a host set one (a non-empty string);
//   - else `Name: message` for an Error-shaped object (an object with a
//     string `message`), the shape console.log prints;
//   - else, for any other object, its JSON — a `{code, reason}` thrown by a
//     native or a rejected event descriptor reads as itself rather than as
//     "[object]", which named nothing;
//   - else ToString of the primitive.
// The Error's own fields are read through embed property reads — the throw
// was already caught, so running a getter here is safe — and the value is
// rooted first, because every one of those reads may allocate.
std::string thrownValueText(Value thrown) {
    if (!ev::isObject(thrown)) return ev::toUtf8(thrown);
    ev::Persistent root(thrown);
    Value stackV = ev::getProperty(root.get(), "stack");
    if (ev::isString(stackV)) {
        std::string stack = ev::toUtf8(stackV);
        if (!stack.empty()) return stack;
    }
    Value msgV = ev::getProperty(root.get(), "message");
    if (ev::isString(msgV)) {
        // Copied out before the `name` read, whose getter may allocate.
        std::string msg = ev::toUtf8(msgV);
        Value nameV = ev::getProperty(root.get(), "name");
        std::string name = ev::isString(nameV) ? ev::toUtf8(nameV) : std::string("Error");
        if (name.empty()) return msg;
        return msg.empty() ? name : name + ": " + msg;
    }
    ev::GlobalValue json = ev::globalValue("JSON");
    if (json.found) {
        ev::Persistent jsonRoot(json.value);
        Value stringify = ev::getProperty(jsonRoot.get(), "stringify");
        if (ev::isFunction(stringify)) {
            Value arg = root.get();
            auto r = ev::call(stringify, jsonRoot.get(), std::span<const Value>(&arg, 1));
            if (!r.thrown && ev::isString(r.value)) return ev::toUtf8(r.value);
        }
    }
    // An object JSON cannot print (a cycle, a BigInt field): toUtf8 of an
    // object is a hard error in the embed API, not a ToString, so the text
    // is the one Object.prototype.toString would give.
    return "[object Object]";
}

// Where an exception out of compiled code ends up: the window's `error`
// event first (host_error_events.cpp), then the log stream unless a handler
// cancelled it.
void reportBronzeError(const char* origin, Value thrown) {
    ev::Persistent root(thrown);
    if (hostDispatchUncaughtError(root.get())) return;
    cdp::exceptionThrown(root.get(), false);
    const std::string text = thrownValueText(root.get());
    if (verifierInterceptsRuntimeFaults()) {
        Compartment* c = currentCompartment();
        recordVerifierRuntimeFault("uncaught-error", origin ? origin : "", c ? c->name : "", text);
        return;
    }
    LOG_ERROR("%s[bronze:%s] uncaught %s", compartmentLogPrefix().c_str(), origin, text.c_str());
    if (hasScriptLogPath()) {
        writeScriptLogLine("error", compartmentLogPrefix() + "[bronze:" + origin + "] uncaught " + text);
    }
    // An appview's: its page hears it (apperror) and the app runs on.
    if (Compartment* c = currentCompartment()) noteAppViewError(*c, text);
}

// Zero before the first frame, which is what a program's top level sees. It is
// an ELAPSED clock, not a wall clock: three.js's Clock only ever subtracts two
// readings, and an origin of zero keeps a headless run's output free of the one
// number that would differ every time it ran.
double hostClockMs() {
    HostFrameState* fs = frameStateIfPresent();
    return fs ? fs->clockMs : 0.0;
}

bool hostClockFramed() {
    HostFrameState* fs = frameStateIfPresent();
    return fs && fs->framed;
}

double hostNowMs() {
    HostFrameState& fs = frameState();
    engine::Engine* eng = hostContext().engine;
    if (!eng || !eng->clock().live()) return fs.clockMs;
    const engine::EngineClock& clock = eng->clock();
    const double gone = fs.framed ? clock.sinceStep()
                                  : std::max(0.0, util::currentTimeMs() - fs.beganWallMs) * clock.effectiveScale();
    // A frame's time is the refresh it is shown at, and frames start a little
    // sooner or later than that: a reading late in one may be past the next's.
    fs.lastReadMs = std::max(fs.lastReadMs, fs.clockMs + gone);
    return fs.lastReadMs;
}

engine::Engine* hostEngine() { return hostContext().engine; }

// Identity — the value the program already holds for `el`, so
// `event.target === canvas` is true inside a compiled listener. It asks the
// element registry (host_element.cpp), which is every element this layer ever
// wrapped, not just the canvases: a UI tests target identity on every element
// it built, not only on the one it draws into.
Value hostValueForElement(dom::Element* el) {
    if (!hostContext().installed || !el) return ev::undefined();
    return hostElementValue(el);
}

// ---------------------------------------------------------------------------
// install
// ---------------------------------------------------------------------------
static void snapshotBaselineGlobalProps();

namespace {
const engine::Engine* g_engine = nullptr;  // the one there is
ev::Realm* g_engineRealm = nullptr;        // its realm, entered for its life; the thread's first Engine has bronze's own
bool g_firstRealmUsed = false;
}  // namespace

void beginEngine(const engine::Engine& engine) {
    if (g_engine)
        throw std::logic_error("another Engine of this process still lives: destroy it before the next is made, or "
                               "show several apps in one with <appview> (docs/embedding.md)");
    g_engine = &engine;
}

void endEngine(const engine::Engine& engine, bool endsWithProcess) {
    if (g_engine != &engine) return;
    if (endsWithProcess) return;
    if (hostContext().installed) {
        clearAppUpdateHandler();
        resetBrokitForReload();
        endAppCompartment();
        uninstallRejectionTracking();
        closeThreadMailbox();
        renewHostContext();
        if (g_engineRealm) {
            ev::exitRealm();
            ev::destroyRealm(g_engineRealm);
            g_engineRealm = nullptr;
        }
        cleanupBrokitForEngineEnd();
    }
    g_engine = nullptr;
}

void installWebHostGlobals(engine::Engine& engine) {
    HostContext& ctx = hostContext();
    if (ctx.installed) {
        LOG_WARN("bronze_host: installWebHostGlobals called twice; ignoring");
        return;
    }
    initHostProfile();
    if (g_firstRealmUsed) {
        g_engineRealm = ev::createRealm();
        ev::enterRealm(g_engineRealm);
    }
    g_firstRealmUsed = true;

    // Every registerGlobal below, and in the install* calls at the foot, is
    // the whole contract: registeredHostGlobals() reads the names back off
    // bronze's registry after this returns, and that is the list every
    // compile is given (eval_jit.cpp, host_worker_thread.cpp, app_aot.cpp).
    // There is no manifest to keep in step. registerGlobal roots each value for the
    // life of the process.
    ctx.installed = true;
    ctx.engine = &engine;
    (void)frameState();
    engine.addShutdownHook([&ctx, &engine] {
        ctx.runTeardownHooks();
        clearVideoFrameCallbacks(nullptr);
        if (HostFrameState* fs = ctx.slotIfPresent<HostFrameState>(HostSlot::Frame)) {
            fs->rafPending.clear();
            fs->rafActiveBatchCancelled.clear();
        }
        ctx.hdrOutputHolds = 0;
        ctx.errorDispatchDepth = 0;
        ctx.resetSlot(HostSlot::HeadlessHooks);
        if (ctx.engine == &engine) ctx.engine = nullptr;
        if (ctx.tilesReportingEngine == &engine) ctx.tilesReportingEngine = nullptr;
    });
    if (engine.document()) {
        engine.document()->setElementClonedCallback(&fireElementCloned);
    }
    // The app's compartment (host_compartment.h): this realm, the engine's
    // document, the process's grants. Sub-documents get compartments of
    // their own (createCompartment), each installed by installRealmHostGlobals.
    initAppCompartment(engine);

    // Install dynamic evaluation and function hooks (eval, new Function)
    // into bronze before anything the compiled program can run.
    installDynamicHooks(engine);

    // The frame hook, registered exactly once (Engine::onFrame callbacks are
    // never unregistered). It fires at the point the engine's own rAF fires,
    // with rAF's pause semantics, in every display mode. hostFrame above owns
    // the ordering, drain included, and says why each step sits where it does.
    engine.onFrame([](double dtMs) { hostFrame(dtMs); });

    // broaudio's once-per-frame host call (broaudio/api.h): drainMicChunks
    // delivers bro.mic chunks and runs tickAsyncJobs, which evaluates
    // AudioParam automation into the playing sources, fires a finished
    // source's `onended`, and settles createClipFromFileAsync. Without it
    // automation freezes and `onended` never fires. An engine frame pump,
    // not the pause-gated frame seam: audio keeps playing while bro.time is
    // paused, so its automation and end events keep coming too. The
    // callbacks' promise jobs drain here, in the frame that produced them.
    engine.addFramePump([] {
        broaudio::api::drainMicChunks();
        if (ev::microtasksPending()) ev::drainMicrotasks();
    });

    // Pictures decoded off the page thread (host_image.cpp): their loads
    // settle, and their decode() promises resolve, from a frame pump.
    installHostImagePump(engine);
    // show*DialogAsync: answered dialogs settle their promises from a pump,
    // while the frames (and audio fed from script) run on behind the dialog.
    installDialogPump(engine);

    // HTML's `pattern` attribute is an ECMAScript regular expression by
    // definition, so the constraint layer (src/layout/form_validation.cpp)
    // asks the host to test one rather than carrying a second, differing
    // regex engine of its own. This is where it is handed the tester; until
    // it is, every `pattern` constraint silently matches everything.
    installHostPatternTester();
    layout::installValidityForSelectors();
    installSelectedContent(engine);
    // Notification clicks and dismissals, taken from the desktop once a frame.
    installNotificationPump(engine);
    installMediaSessionPump(engine);
    // unhandledrejection / rejectionhandled at the window: bronze's
    // end-of-drain report goes to the page from here on, not to stderr.
    installMainThreadRejectionTracking();
    // Escape → close request → the topmost modal dialog's cancel/close.
    installDialogHooks(engine);
    installFullscreenPump(engine);
    installOffscreenCanvasHooks(engine);
    installOffscreenCanvasGlobals();
    // A promise job runs in the compartment that subscribed it.
    installJobCompartmentHooks();
    // Wake the main event loop immediately when Atomics.notify resolves a main-thread waitAsync.
    ev::setAtomicsWaitWakeCallback([](void*) { util::wakeMainLoop(); }, nullptr);

    // Everything the app's own code sees, in its realm.
    installRealmHostGlobals(engine, appCompartment());
    installNamedAccess();

    // The app's alone: the headless driver's globals, the agent-control
    // commands that need its realm (eval, dom, inspect), and the embedder's
    // bindings.
    installHeadlessGlobals(engine);
    installControlCommands(engine);
    if (engine.installHostBindings()) {
        engine.installHostBindings()(engine);
    }
    // Among what a reload keeps.
    cdp::realmReady(engine, appCompartment());

    snapshotBaselineGlobalProps();
}

void installRealmHostGlobals(engine::Engine& engine, Compartment& c) {
    const bool app = c.kind == CompartmentKind::App;
    // Install HTML interfaces BEFORE document is created:
    installHtmlInterfaces();

    {
        // The app's follows the engine's current document rather than naming
        // one (documentFor has the reason); a sub-document's is its own.
        // [LegacyUnforgeable] readonly (host_global_kinds.h).
        if (app) {
            registerHostGlobal("document", makeDocumentValue(nullptr), ev::GlobalKind::Readonly);
            setAppDocumentValue(ev::globalValue("document").value);
        } else {
            registerHostGlobal("document", hostDocumentValue(c.document), ev::GlobalKind::Readonly);
        }
        installClassicScriptEvents();
        installAttributeHandlerHook();
        installSheetLoader();
    }
    // window, self, top, parent and the window-shaped surface (dom_window.cpp).
    installWindowGlobal(hostContext().engine);
    // A frame's or an appview's `parent` and `top` stand for its host page's
    // window: postMessage only, as a cross-origin window is (host_membrane.h).
    if (c.parent && (c.kind == CompartmentKind::Frame || c.kind == CompartmentKind::AppView))
        installParentWindowProxy(c);
    registerHostGlobal("requestAnimationFrame", makeRequestAnimationFrame());
    registerHostGlobal("cancelAnimationFrame", makeCancelAnimationFrame());
    registerHostGlobal("performance", makePerformanceValue());  // [Replaceable]

    // The families that own their own files, each registering the names
    // the manifest lists for it, in the manifest's order.
    installTimerGlobals();
    installPlatformGlobals();
    // AFTER installPlatformGlobals, which is where installElementGlobals runs:
    // `Image` is an element class and chains its prototype onto Element's, so
    // Element's has to exist first (host_element_image.cpp).
    installImageGlobal();
    installParserGlobal();
    installCssNamespace();

    installNavigatorGlobal();
    // HTMLCanvasElement and HTMLImageElement are installed as real classes
    // via installHtmlInterfaces() / installImageGlobal().
    installTouchGlobals();
    installBrokitGlobals(engine);
    installScriptLogSink();
    chainNodeOntoEventTarget();
    // The UI event classes (js/events.js) extend the `Event` brokit just
    // installed.
    installEventsModule();
    // ClipboardItem + navigator.clipboard.write/read (js/clipboard.js): over
    // the navigator above and brokit's Blob.
    installClipboardModule();
    installKeyboardModule();
    // The File System web APIs and navigator.storage (js/file_system.js): over
    // the navigator above and brokit's File, WritableStream and structuredClone.
    installFileSystemModule(/*worker=*/false);
    // Notification (js/notification.js): over bro.window.notify, read when
    // a notification is made.
    installNotificationModule();
    installMediaSession();
    // window -> Window.prototype -> EventTarget.prototype -> Object.prototype
    // (bronze's builtin EventTarget), so String(window) and
    // window instanceof Window work.
    installGlobalPrototype("Window");
    installDomEventTypes();
    // The math classes BEFORE the roots: bro.math aliases the SpatialHash3D /
    // Rng / Smoother constructors, so they have to exist when the root is
    // assembled (host_math_funcs.cpp reads them off their HostClass).
    installMathGlobals();
    // The `bro` / `__bro` roots, every sibling library's
    // API over them (bro.mesh, bro.lm, bro.stt, bro.tensor, AudioContext,
    // AI, ... — installCoreApis, ONCE each), and bro's own namespaces
    // (host_bro_root.cpp). Nothing before this point
    // registers `bro`; a later `bro.*` namespace mounts onto the object this
    // creates, and nothing after this point may call a sibling's install*().
    installBroRoots(engine);
    // bro's own compiled JavaScript that most apps never touch
    // (host_js_modules.cpp): bro.image.gpu and bro.vision.wildlife on the
    // namespaces the roots just built, the 3D family, net and motion. Each
    // group enters its modules, in the order they were written against, when
    // a program first reads one of its globals or `bro.<ns>` members: a
    // calculator does not pay for a scene wrapper. Every name a module
    // lists in js/module.globals is registered by then (the roots, and the
    // classes an earlier module of its group lifted), and a sibling class
    // such as `Mesh` is read off globalThis at the point of use, never at
    // load.
    installDeferredModules();
    // caches, navigator.locks, SharedWorker, navigator.serviceWorker, deferred
    // the same way.
    deferWebWorkerModules(/*worker=*/false);
    // Every feature namespace is mounted now: stamp `available: true` on the
    // compiled-in ones (the stubs already say false).
    markAvailableNamespaces();
    // observers.js reads queueMicrotask, performance and getComputedStyle
    // off globalThis at the point of use.
    installObserversModule();
    // document.styleSheets, CSSStyleSheet and the CSSRule family
    // (js/cssom_*.js), over the DOM interfaces installed above.
    installCssomModule();
    // FontFace and document.fonts (js/font_face.js).
    installFontFaceModule();
    // Attr, NamedNodeMap, element.attributes and the *AttributeNode methods
    // (js/attr.js), over Element's attribute methods.
    installAttrModule();
    // DOMRect, DOMPoint, DOMMatrix, DOMQuad and the SVG geometry types
    // (js/geometry.js), over the SVG element interfaces.
    installGeometryModule();
    installPlatformExtensions(engine);
    registerImageClones();
    installRangeGlobals();
    installSelectionGlobals();
    // Highlights, XPath, the caret from a point: over Range, CSS and Attr above.
    installDomExtrasModule();
    installIntlGlobals();
    installIntlLocaleModule();
    installWebAnimationGlobals();
    installViewTransitionModule();
    installVideoGlobals();
    // WebCodecs over the VideoEncoder just installed; captureStream and
    // MediaRecorder over it and the element interfaces.
    installWebCodecsModule();
    installMediaCaptureModule();
    // An appview's `bro.app.host`, where its host page's grants appear, and
    // its prompts routed to that page (host_appview.cpp).
    if (c.kind == CompartmentKind::AppView) attachAppViewCompartment(c);
    // Last: Symbol.toStringTag on every interface installed above
    // (js/interface_tags.js).
    installInterfaceTags();
    // A sub-document is a service worker's client from here; the app's page is
    // as it is read (prepareServiceWorkerPage).
    if (!app) attachServiceWorkerDocument();
    // A DevTools client's agent, over all of the above. The app's comes after
    // what installWebHostGlobals still adds.
    if (!app) cdp::realmReady(engine, c);
}

// Object.getOwnPropertyNames(globalThis), as strings. Every heap value is
// rooted across the calls and element reads, each of which may allocate.
static bool globalOwnPropertyNames(std::vector<std::string>& out) {
    ev::GlobalValue gt = ev::globalValue("globalThis");
    if (!gt.found || !ev::isObject(gt.value)) return false;
    ev::Persistent global(gt.value);
    ev::Persistent objCtor(ev::globalValue("Object").value);
    ev::Persistent gopn(ev::getProperty(objCtor.get(), "getOwnPropertyNames"));
    if (!ev::isFunction(gopn.get())) return false;
    Value arg = global.get();
    ev::CallResult res = ev::call(gopn.get(), objCtor.get(), std::span<const Value>(&arg, 1));
    if (res.thrown) return false;
    ev::Persistent names(res.value);
    int len = satCast<int>(ev::toDouble(ev::getProperty(names.get(), "length")));
    out.clear();
    out.reserve(len > 0 ? static_cast<size_t>(len) : 0);
    for (int i = 0; i < len; ++i) {
        out.push_back(ev::toUtf8(ev::getElement(names.get(), i)));
    }
    return true;
}

// Reflect.deleteProperty(globalThis, key), then the undefined assignment the
// reload path has always made after it.
static void clearGlobalProp(const std::string& key) {
    ev::GlobalValue gt = ev::globalValue("globalThis");
    if (!gt.found || !ev::isObject(gt.value)) return;
    ev::Persistent global(gt.value);
    ev::Persistent reflect(ev::globalValue("Reflect").value);
    if (ev::isObject(reflect.get())) {
        ev::Persistent del(ev::getProperty(reflect.get(), "deleteProperty"));
        if (ev::isFunction(del.get())) {
            ev::Persistent k(ev::fromUtf8(key));
            Value args[2] = {global.get(), k.get()};
            ev::call(del.get(), reflect.get(), args);
        }
    }
    ev::setProperty(global.get(), key, ev::undefined());
}

static void snapshotBaselineGlobalProps() {
    snapshotBaselineHostGlobals();
    std::vector<std::string> names;
    if (globalOwnPropertyNames(names)) hostContext().baselineGlobalProps = std::move(names);
}

void resetGlobalExpandos() {
    // A reload: every sub-document's compartment goes (the engine tears the
    // documents down too), and the app's realm is put back as installed.
    destroyChildCompartments("the app reloaded");
    CompartmentScope app(&appCompartment());
    restoreBaselineHostGlobals();
    clearWindowName(0);
    clearParsedDocuments();
    clearWindowProxies(0);
    clearVideoFrameCallbacks(nullptr);
    if (HostFrameState* fs = frameStateIfPresent()) {
        fs->rafPending.clear();
    }
    clearWindowListeners();
    resetWindowHostOpenState();
    cleanupSteamBindings();
    std::vector<std::string> names;
    if (globalOwnPropertyNames(names)) {
        const auto& baseList = hostContext().baselineGlobalProps;
        std::unordered_set<std::string> baseline(baseList.begin(), baseList.end());
        for (const auto& key : names) {
            if (key.starts_with('%')) continue;  // the engine's own (the debugger's), which no script can name
            if (baseline.find(key) == baseline.end()) clearGlobalProp(key);
        }
    }
    clearGlobalProp("__reloadCanary");
    clearGlobalProp("__afterReloadCall");
}

bool isWebHostGlobalsInstalled() {
    return hostContext().installed;
}

std::vector<std::string> registeredHostGlobals() {
    std::vector<std::string> names = ev::hostGlobalNames();
    names.push_back("name");
    return names;
}

// A hidden system panel's waiting callbacks are not pending work: they run only
// once the panel shows, so they must not keep the host from counting as idle.
bool hasPendingAnimationFrames() {
    HostFrameState* fs = frameStateIfPresent();
    if (!fs) return false;
    engine::Engine* eng = hostContext().engine;
    for (const RafEntry& entry : fs->rafPending) {
        if (!eng || !eng->systemPanels().isHidden(entry.doc)) return true;
    }
    return false;
}

}  // namespace bro::bronze_host
