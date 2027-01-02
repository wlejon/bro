#include "bronze_host/eval_jit.h"
#include "bronze_host/eval_js_scan.h"
#include "bronze_host/app_aot.h"
#include "bronze_host/eval.h"
#include "bronze_host/host_kernel_es_loader.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_gc.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_headless.h"
#include "bronze_host/host_script_log.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/native_builds.h"
#include "bronze_host/host_rejection_events.h"
#include "dom/document.h"
#include "engine/engine.h"
#include "engine/app_runtime.h"
#include "engine/splash_status.h"
#include "util/asset_mounts.h"
#include "util/boot_trace.h"
#include "util/interrupt.h"
#include "util/log.h"
#include "util/page_pump.h"
#include "util/user_dirs.h"

#include "api/api.h"  // brokit::api::RequireDirGuard

#include "eval/eval.h"
#include "embed/embed.h"
#include "modules/modules.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <future>
#include <limits>
#include <thread>
#include <vector>

namespace bro::bronze_host {

void serveNativeBuilds(int argc, char** argv) {
    bronze::eval::serveNativeBuilds(argc, argv, "--bro-build-native-module");
}

void stopBackgroundCompiles() {
    bronze::eval::stopBackgroundCompiles();
}

namespace {

// A throw out of a script's top level, reported with the script it came out
// of. The value's own text is `thrownValueText`'s: a `stack` when one was set,
// else `Name: message`. bronze records no source position on an Error — no
// line, no stack (runtime/exception.h) — so the script name is the location
// the report can give; `throw new Error(...)` sites in a test are what carry
// the rest.
bool reportCallResult(engine::Engine& engine, const bronze::embed::CallResult& res,
                      const char* context, const std::string& filename) {
    if (res.thrown) {
        // The page's `error` handlers see a script's uncaught throw, as they
        // do on the web. The run still counts as failed and is still logged:
        // a script that died at its top level did not finish, whatever a
        // handler made of it.
        bronze::embed::Persistent thrownRoot(res.value);
        hostDispatchUncaughtError(thrownRoot.get());
        std::string errMsg = thrownValueText(thrownRoot.get());
        LOG_ERROR("%s: uncaught %s (in %s)", context, errMsg.c_str(),
                  filename.empty() ? "<eval>" : filename.c_str());
        if (hasScriptLogPath()) {
            writeScriptLogLine("error", std::string(context) + ": uncaught " + errMsg + " (in " +
                                            (filename.empty() ? "<eval>" : filename) + ")");
        }
        setTestFailure(true);
        engine.setTestFailure(true);
        return false;
    }
    return true;
}

// Appended to a driver script so its END is observable (evalScriptFileJit).
// A property write on globalThis, not a declaration: the name is nothing a
// test could collide with, and it needs no host-globals entry.
constexpr const char* kScriptDoneMarker = "\n;globalThis.__broScriptDone = true;\n";

void resetScriptDone() {
    ev::GlobalValue gt = ev::globalValue("globalThis");
    if (gt.found && ev::isObject(gt.value)) {
        ev::setProperty(gt.value, "__broScriptDone", ev::fromBool(false));
    }
}

bool scriptDone() {
    ev::GlobalValue gt = ev::globalValue("globalThis");
    if (!gt.found || !ev::isObject(gt.value)) return true;
    Value v = ev::getProperty(gt.value, "__broScriptDone");
    return ev::isBool(v) && ev::toBool(v);
}

// Fire the rejection events the last drains queued NOW rather than at the
// next frame's task drain, which a run that is about to end never reaches:
// an unhandled rejection left by a script's final turn is still reported
// (and, uncancelled, fails the run). Bounded, since a handler may reject
// again.
void settleRejections() {
    for (int i = 0; i < 8 && rejectionEventsPending(); ++i) {
        flushRejectionEvents();
        if (ev::microtasksPending()) ev::drainMicrotasks();
    }
}

double scriptSettleLimitMs() {
    double limitMs = 30000.0;
    if (const char* env = std::getenv("BRO_SCRIPT_SETTLE_MS")) {
        char* end = nullptr;
        const double v = std::strtod(env, &end);
        if (end && end != env) {
            if (v == 0.0) return std::numeric_limits<double>::infinity();
            if (v > 0.0) limitMs = v;
        }
    }
    return limitMs;
}

// Headless frames pumped until `done()` or the run has failed: timers, rAF,
// host tasks, worker messages, the microtask checkpoint, each advancing the
// virtual clock one frame and kept no faster than the wall clock, so a
// worker or a decode on another thread gets the time its reply takes.
// Returns the virtual milliseconds pumped.
template <typename Done>
double pumpFramesUntil(engine::Engine& engine, double limitMs, Done done) {
    constexpr double kFrameMs = 1000.0 / 60.0;
    const auto start = std::chrono::steady_clock::now();
    double virtualMs = 0.0;
    while (!done() && !hasTestFailure() && !engine.hasTestFailure() && !bro::util::interrupted()) {
        const double wallMs = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - start).count();
        if (wallMs >= limitMs) break;
        if (virtualMs > wallMs) {
            std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(virtualMs - wallMs));
        }
        engine.advanceTime(kFrameMs);
        virtualMs += kFrameMs;
        pumpBrokitTicks();
        if (ev::microtasksPending()) ev::drainMicrotasks();
        settleRejections();
    }
    return virtualMs;
}

// A headless driver script suspended at a top-level `await` is still
// running: frames are pumped until the script reaches its end or the run has
// already failed. One that never gets there fails the run: a test whose
// remainder never executed has not passed.
void awaitScriptCompletion(engine::Engine& engine, const std::string& filename) {
    if (engine.displayMode() != engine::DisplayMode::Headless) return;
    if (scriptDone() || hasTestFailure() || engine.hasTestFailure()) return;
    const double limitMs = scriptSettleLimitMs();
    const double virtualMs = pumpFramesUntil(engine, limitMs, [] { return scriptDone(); });
    if (!scriptDone() && !hasTestFailure() && !engine.hasTestFailure()) {
        if (bro::util::interrupted())
            LOG_ERROR("evalScriptFileJit: interrupted at a top-level await — the rest of %s did not run",
                      filename.c_str());
        else
            LOG_ERROR("evalScriptFileJit: the script's top-level await never settled "
                      "(%.0f ms, %.0f ms of frames) — the rest of %s did not run",
                      limitMs, virtualMs, filename.c_str());
        setTestFailure(true);
        engine.setTestFailure(true);
    }
}

// The page's module scripts whose top level is still running: suspended at
// a top-level `await`, so not yet published to the realm's module registry
// (a unit publishes a module once its statements have run; bronze
// modules/link.cpp). Keyed as the registry keys them, with the realm whose
// registry they publish to.
struct PendingModule {
    bronze::embed::Realm* realm;
    std::string key;
};

struct AheadCompile {
    std::string code;  // exactly what is compiled (the async-IIFE form when wrapped)
    std::string filename;
    bool moduleFile = false;
    bronze::eval::EvalOptions opts;  // the options it compiles with, inputs captured
    std::shared_ptr<std::atomic<double>> progress;
    std::shared_ptr<std::atomic<double>> endMs;
    double startMs = -1.0;
    std::future<std::unique_ptr<bronze::eval::CompiledScript>> future;
};

struct ReloadedModuleHandle {
    bronze::embed::Realm* realm = nullptr;
    std::string key;
    bronze::embed::ModuleHandle handle = 0;
};

struct HostEvalJitState {
    std::vector<PendingModule> pagePendingModules;
    std::unique_ptr<AheadCompile> ahead;
    std::vector<ReloadedModuleHandle> reloadedModules;
};

HostEvalJitState& evalJitState() {
    return hostContext().slot<HostEvalJitState>(HostSlot::EvalJit);
}

HostEvalJitState* evalJitStateIfPresent() {
    return hostContext().slotIfPresent<HostEvalJitState>(HostSlot::EvalJit);
}

// This realm's page modules all published (others' are not this realm's
// imports, and a destroyed realm's are dropped with it).
bool pageModulesSettled() {
    auto* st = evalJitStateIfPresent();
    if (!st || st->pagePendingModules.empty()) return true;
    bronze::embed::Realm* realm = bronze::embed::currentRealm();
    std::erase_if(st->pagePendingModules, [realm](const PendingModule& m) {
        Value ns;
        return m.realm == realm && bronze::embed::lookupModuleRegistryEntry(m.key, ns);
    });
    return std::none_of(st->pagePendingModules.begin(), st->pagePendingModules.end(),
                        [realm](const PendingModule& m) { return m.realm == realm; });
}

void dropRealmPendingModules(bronze::embed::Realm* realm) {
    if (!onPageRealmThread()) return;  // the page's modules only
    if (auto* st = evalJitStateIfPresent()) {
        std::erase_if(st->pagePendingModules, [realm](const PendingModule& m) { return m.realm == realm; });
    }
}

// A driver binds the page's module instances through the registry; one
// compiled while a page module is still at a top-level `await` finds it
// unpublished and compiles a second instance of it, which boots the app a
// second time beside the first. So the driver waits for the page's modules
// to finish, as an importer of a module still evaluating asynchronously
// waits for it. Returns false when a module never finished, which fails the
// run: the driver does not run then. A page that already failed the run (a
// script of it threw) still has its driver run, as it always did.
bool awaitPageModules(engine::Engine& engine, const std::string& filename) {
    if (engine.displayMode() != engine::DisplayMode::Headless || pageModulesSettled()) return true;
    const double limitMs = scriptSettleLimitMs();
    const double virtualMs = pumpFramesUntil(engine, limitMs, [] { return pageModulesSettled(); });
    if (!pageModulesSettled() && !hasTestFailure() && !engine.hasTestFailure()) {
        auto& pending = evalJitState().pagePendingModules;
        LOG_ERROR("evalScriptFileJit: the page's module %s never finished its top-level await "
                  "(%.0f ms, %.0f ms of frames); %s did not run",
                  pending.front().key.c_str(), limitMs, virtualMs, filename.c_str());
        setTestFailure(true);
        engine.setTestFailure(true);
        return false;
    }
    return true;
}

// The on-disk code cache (bronze src/eval/code_cache.h, docs/code-cache.md):
// in the per-user cache directory unless BRO_CODE_CACHE=0 turns it off;
// BRO_CODE_CACHE_DIR moves it. It is held to 2 GB.
void configureCodeCache(bronze::eval::EvalOptions& opts) {
    [[maybe_unused]] static const bool heard = [] {
        bronze::eval::onNativeModuleRefused([](const char* path, const char* why) {
            LOG_WARN("the system would not load compiled code (%s): %s. It, and any more refused, is compiled as the "
                     "app runs: a slower start and slower frames. Windows does this to unsigned files where code "
                     "must be signed",
                     why, path);
        });
        return true;
    }();
    static const std::string dir = [] {
        const char* off = std::getenv("BRO_CODE_CACHE");
        if (off && (std::strcmp(off, "0") == 0 || std::strcmp(off, "false") == 0)) return std::string();
        if (const char* d = std::getenv("BRO_CODE_CACHE_DIR"); d && *d) return std::string(d);
        return util::userCacheDir() + "/code-cache";
    }();
    opts.codeCacheDir = dir;
    // What was compiled before the app was given away comes with it (docs/code-cache.md).
    static const std::string brought = [] {
        const std::string& app = engine::currentApp().dir;
        std::error_code ec;
        const std::filesystem::path at = std::filesystem::path(std::u8string(app.begin(), app.end())) / ".code";
        if (app.empty() || dir.empty() || !std::filesystem::is_directory(at, ec)) return std::string();
        const std::u8string s = at.u8string();
        return std::string(s.begin(), s.end());
    }();
    opts.codeCacheBrought = brought;
    opts.codeCacheMaxBytes = uint64_t{2} << 30;  // (one large app has 500 MB: a smaller store would drop its first module for its last)
    // A large app's native module takes minutes to build, and the next edit
    // of any of its files throws it away: only what came back unchanged gets
    // one.
    opts.nativeOnceReused = true;
    configureKernelEsLoader(opts);
}

const char* cacheStatusName(bronze::eval::CodeCacheStatus s) {
    switch (s) {
        case bronze::eval::CodeCacheStatus::Hit: return "hit";
        case bronze::eval::CodeCacheStatus::Miss: return "miss";
        default: return "off";
    }
}

// Compiles `code`. On the page thread the compile goes to another thread
// (bronze compiles against inputs captured here, on the thread that will run
// the program) and this thread keeps the window alive: events pumped, the
// page's static markup drawn with the compile's progress published on <html>
// (Engine::pumpCompileFrame, docs/compile-progress.md). Headless takes the
// same path; its pump runs nothing (util/page_pump.h), so a test run stays
// deterministic. Elsewhere (a worker's thread) it compiles inline.
// The page's first script, compiling ahead on its own thread
// (startAppScriptCompile) while the engine brings the GPU up. Only the page
// thread touches it.
// Waits for `future`, keeping a window alive while it does (see below).
std::unique_ptr<bronze::eval::CompiledScript> awaitCompile(
    engine::Engine& engine, std::future<std::unique_ptr<bronze::eval::CompiledScript>>& future,
    const std::shared_ptr<std::atomic<double>>& progress) {
    if (engine.displayMode() == engine::DisplayMode::Windowed && engine.window()) {
        engine.splash().setAppCompiling(true);
        // Woken the moment the compile is done, and a frame drawn only when one
        // is due since the last pump: a program compiled in thousands of short
        // steps waits for its steps, not for a display refresh at each.
        const auto untilDue = [] {
            return std::chrono::duration<double, std::milli>(
                std::max(0.0, util::kPumpIntervalMs - util::msSinceLastPagePump()));
        };
        while (future.wait_for(untilDue()) != std::future_status::ready) {
            engine.pumpCompileFrame(progress->load(std::memory_order_relaxed));
        }
        engine.splash().setAppCompiling(false);
        engine.setCompileProgress(false, 1.0);
        return future.get();
    }
    // Headless: the same wait, pumped as every wait on the page thread is.
    return util::waitPumping(future);
}

// The ahead-of-time compile of exactly this script, if one is running: taken
// (and its captured inputs copied into `opts`, which the run then binds
// against) or null.
std::unique_ptr<AheadCompile> takeAheadCompile(const bronze::eval::EvalOptions& opts, const std::string& code) {
    auto* st = evalJitStateIfPresent();
    if (!st || !st->ahead) return nullptr;
    auto& ahead = st->ahead;
    if (ahead->filename != opts.filename || ahead->moduleFile != opts.publishEntry ||
        ahead->opts.classicScript != opts.classicScript ||
        ahead->opts.classicScriptMarker != opts.classicScriptMarker ||
        ahead->opts.publishTopLevel != opts.publishTopLevel || ahead->code != code) {
        return nullptr;
    }
    return std::move(ahead);
}

std::unique_ptr<bronze::eval::CompiledScript> compileWithPumping(engine::Engine& engine,
                                                                 bronze::eval::EvalOptions& opts,
                                                                 const std::string& code) {
    const auto start = std::chrono::steady_clock::now();
    std::unique_ptr<bronze::eval::CompiledScript> compiled;
    if (auto ahead = takeAheadCompile(opts, code)) {
        // Compiled while the GPU came up (Engine::beginPageCompile): run it
        // against the inputs it was compiled with, and wait out the rest.
        opts.externalModules = ahead->opts.externalModules;
        opts.runningModules = ahead->opts.runningModules;
        opts.externalModulesCaptured = ahead->opts.externalModulesCaptured;
        opts.nativeManifestJson = ahead->opts.nativeManifestJson;
        const double waitStart = engine::sinceStartMs();
        compiled = awaitCompile(engine, ahead->future, ahead->progress);
        const double waited = engine::sinceStartMs() - waitStart;
        const double endMs = ahead->endMs->load(std::memory_order_relaxed);
        const char* cache = compiled ? cacheStatusName(compiled->cacheStatus) : "off";
        engine::notePageCompile(ahead->startMs, endMs, waited, cache);
        if (compiled && compiled->cacheStatus != bronze::eval::CodeCacheStatus::Off) {
            LOG_INFO("compiled %s in %.0f ms (code cache %s%s%s), while the GPU came up; waited %.0f ms for it",
                     opts.filename.c_str(), endMs - ahead->startMs, cache,
                     compiled->cacheNote.empty() ? "" : ": ", compiled->cacheNote.c_str(), waited);
        }
        return compiled;
    }
    if (util::pumpsWhileWaiting()) {
        // Window and headless alike: on another thread, the page thread
        // pumping meanwhile. Captured fresh for every compile: a retry after
        // a failed run sees the modules that run published.
        opts.externalModules.clear();
        opts.runningModules.clear();
        opts.externalModulesCaptured = false;
        opts.nativeManifestJson.reset();
        bronze::eval::captureThreadInputs(opts);
        auto progress = std::make_shared<std::atomic<double>>(0.0);
        opts.onProgress = [progress](const bronze::eval::CompileProgress& p) {
            progress->store(p.fraction, std::memory_order_relaxed);
        };
        auto future = std::async(std::launch::async, [&opts, &code] {
            return bronze::eval::compileScript(code, opts);
        });
        compiled = awaitCompile(engine, future, progress);
        opts.onProgress = nullptr;
    } else {
        compiled = bronze::eval::compileScript(code, opts);
    }
    if (compiled && compiled->cacheStatus != bronze::eval::CodeCacheStatus::Off) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        LOG_INFO("compiled %s in %.0f ms (code cache %s%s%s)", opts.filename.c_str(), ms,
                 cacheStatusName(compiled->cacheStatus), compiled->cacheNote.empty() ? "" : ": ",
                 compiled->cacheNote.c_str());
    }
    return compiled;
}

}  // namespace

std::string registryKey(const std::string& filename) {
    std::error_code ec;
    std::filesystem::path p = std::filesystem::weakly_canonical(filename, ec);
    return (ec ? std::filesystem::path(filename) : p).generic_string();
}

bronze::eval::EvalOptions scriptEvalOptions(engine::Engine& engine, const std::string& filename,
                                            bool moduleFile, ScriptGoal goal) {
    bronze::eval::EvalOptions opts;
    opts.filename = filename.empty() ? "<eval>" : filename;
    // Read off the registry the install filled, not from a list kept beside
    // it: what is registered is exactly what the compile admits.
    opts.hostGlobals = registeredHostGlobals();
    opts.moduleRoots = moduleRootsFor(engine);
    opts.moduleAccessCheck = moduleReadCheck();
    opts.entryResolvesAs = entryResolvesAsFor(engine, filename);
    opts.retainSource = true;
    // One module map per realm. The page is one compilation unit and a headless
    // driver script is another, so without this a test's `import "/app/lib/x.js"`
    // compiles the app's module into its OWN unit and evaluates it a second
    // time — a second instance of state the page already holds. Publishing here
    // is what makes the page's instances the ones a later unit binds
    // (bronze: runtime/module_registry.h).
    opts.moduleRegistry = true;
    opts.compilesSteps = [&engine](const std::function<std::unique_ptr<bronze::eval::CompiledScript>()>& compile) {
        if (!util::pumpsWhileWaiting()) return compile();
        HostEvalScope evalScope;
        auto future = std::async(std::launch::async, compile);
        return awaitCompile(engine, future, std::make_shared<std::atomic<double>>(0.0));
    };
    // A `<script type="module" src>` is itself a module instance: published
    // too, so a driver's `import "/app/main.js"` binds it rather than booting
    // the app a second time. Inline script text and driver scripts are not.
    opts.publishEntry = moduleFile && !filename.empty();
    opts.classicScript = goal == ScriptGoal::ClassicScript || goal == ScriptGoal::ClassicScripts;
    if (goal == ScriptGoal::ClassicScripts) opts.classicScriptMarker = classicScriptMarkerName();
    opts.publishTopLevel = goal == ScriptGoal::Unit;
    configureCodeCache(opts);
    return opts;
}

std::string scriptExecCode(const std::string& code, const std::string& filename) {
    if (hasImportStmt(code)) return code;
    if (hasAwaitStmt(code)) return wrapAsyncIife(code, filename);
    return code;
}

bool startAppScriptCompile(engine::Engine& engine, const std::string& code, const std::string& filename,
                           bool moduleFile, ScriptGoal goal) {
    auto& st = evalJitState();
    if (st.ahead || code.empty()) return false;
    {
        HostEvalScope evalScope;
        if (!isWebHostGlobalsInstalled()) {
            const double at = engine::sinceStartMs();
            installWebHostGlobals(engine);
            engine::notePageGlobals(at, engine::sinceStartMs() - at);
        }
    }
    auto ahead = std::make_unique<AheadCompile>();
    ahead->code = scriptExecCode(code, filename);
    ahead->filename = filename.empty() ? "<eval>" : filename;
    ahead->moduleFile = moduleFile && !filename.empty();
    ahead->opts = scriptEvalOptions(engine, filename, moduleFile, goal);
    // The run (evalAppScript) hands bronze a module handle, which keeps the
    // program for the life of the process; a compile with no handle in view
    // cannot know that, so it is said here. Without it the program's
    // functions lack BRONZE_ABI_FN_FLAG_DIRECT_CALL and every call through a
    // function value goes through bronze_dynamic_call and rtEnterJs (5-7x
    // slower for a small callee).
    ahead->opts.livesForProcess = true;
    // A current ahead-of-time module is the compile, already done.
    if (loadAheadAotUnit(engine, ahead->code, ahead->opts)) return false;
    // Everything the compile reads from this thread's runtime, captured here:
    // the compile itself then runs on its own thread (bronze compileScript).
    bronze::eval::captureThreadInputs(ahead->opts);
    ahead->progress = std::make_shared<std::atomic<double>>(0.0);
    ahead->endMs = std::make_shared<std::atomic<double>>(-1.0);
    ahead->opts.onProgress = [progress = ahead->progress](const bronze::eval::CompileProgress& p) {
        progress->store(p.fraction, std::memory_order_relaxed);
    };
    ahead->startMs = engine::sinceStartMs();
    // The task owns copies of what it reads: the entry may be dropped (the
    // page changed its scripts) while it runs, and is then joined.
    ahead->future = std::async(std::launch::async,
                               [code = ahead->code, opts = ahead->opts, endMs = ahead->endMs] {
        auto compiled = bronze::eval::compileScript(code, opts);
        endMs->store(engine::sinceStartMs(), std::memory_order_relaxed);
        return compiled;
    });
    st.ahead = std::move(ahead);
    return true;
}

void discardAppScriptCompile() {
    discardAheadAotUnit();
    auto* st = evalJitStateIfPresent();
    if (!st || !st->ahead) return;
    if (st->ahead->future.valid()) st->ahead->future.wait();
    st->ahead.reset();
}

void applyCodeCacheOptions(bronze::eval::EvalOptions& opts) {
    configureCodeCache(opts);
}

bronze::embed::CallResult evalRequireModule(const std::string& code, const std::string& file) {
    bronze::eval::EvalOptions opts;
    opts.filename = file;
    opts.hostGlobals = registeredHostGlobals();
    opts.moduleAccessCheck = moduleReadCheck();
    // The realm's one instance of a module, as for the page's own.
    opts.moduleRegistry = true;
    opts.retainSource = true;
    // One compile for every thread that requires the file: a page and its
    // workers often share modules.
    opts.shareAcrossThreads = true;
    configureCodeCache(opts);
    return bronze::eval::evalScript(code, opts);
}

std::string wrapAsyncIife(const std::string& code, const std::string& filename) {
    // The filename as a JS string literal: backslashes (Windows paths),
    // quotes and newlines escaped.
    std::string where;
    for (char c : filename) {
        if (c == '\n') { where += "\\n"; continue; }
        if (c == '\r') { where += "\\r"; continue; }
        if (c == '\\' || c == '\'') where += '\\';
        where += c;
    }
    return "(async () => {\n" + code +
           "\n})().catch(err => {"
           " const text = err && typeof err.stack === 'string' && err.stack ? err.stack"
           " : err && typeof err.message === 'string' ? ((err.name || 'Error') + ': ' + err.message)"
           " : String(err);"
           " const where = '" + where + "';"
           " const report = 'Unhandled error: ' + text + (where ? ' (in ' + where + ')' : '');"
           " if (typeof assert === 'function') assert(false, report);"
           " else console.error(report); });\n";
}

bronze::embed::CallResult evalScriptJitResult(engine::Engine& engine, const std::string& code,
                                              const std::string& filename,
                                              bronze::embed::ModuleHandle* moduleHandleOut,
                                              bool moduleFile, ScriptGoal goal, bool allowAot,
                                              bool keepFunctions) {
    HostEvalScope evalScope;
    if (!isWebHostGlobalsInstalled()) {
        installWebHostGlobals(engine);
    }
    installScriptLogSink();

    bronze::eval::EvalOptions opts = scriptEvalOptions(engine, filename, moduleFile, goal);
    opts.moduleHandleOut = moduleHandleOut;
    opts.livesWithFunctions = keepFunctions;
    const std::string execCode = scriptExecCode(code, filename);

    // An installed app's executable runs the unit's ahead-of-time module
    // while it is current (app_aot.h); anything else compiles here, a page
    // unit with no module to be harvested (opts.harvestOutPath).
    bronze::embed::CallResult res;
    std::optional<bronze::eval::LoadedModule> aot;
    if (allowAot && moduleHandleOut != nullptr) {
        if (Compartment* comp = currentCompartment(); comp && comp->id != 0) {
            aot = takeCompartmentAotUnit(engine, *comp, execCode, opts);
        } else {
            aot = takeAotUnit(engine, execCode, opts, /*pageUnit=*/true);
        }
    }
    // A unit of the page (one with a module handle; not a panel's script or an
    // eval): the splash says which it is compiling or running.
    using Script = engine::SplashStatus::Script;
    auto note = [&](Script what, const char* mark, const char* how) {
        util::bootMark(mark, opts.filename + how);
        if (moduleHandleOut) engine.splash().noteScript(what, opts.filename);
    };
    if (aot) {
        note(Script::Running, "run", " (ahead-of-time)");
        res = bronze::eval::runModule(*aot, opts);
    } else {
        note(Script::Compiling, "compile", "");
        auto compiled = compileWithPumping(engine, opts, execCode);
        note(Script::Running, "run", "");
        res = bronze::eval::runCompiledScript(std::move(compiled), opts);
    }
    note(Script::Ran, "ran", "");
    // A module script that returned at a top-level `await` publishes when
    // it finishes; a driver compiled before then waits for it.
    if (opts.publishEntry && !res.thrown) {
        PendingModule m{bronze::embed::currentRealm(), registryKey(opts.filename)};
        Value ns;
        if (!bronze::embed::lookupModuleRegistryEntry(m.key, ns)) {
            static const bool hooked = [] {
                bronze::embed::addRealmDestroyHook(dropRealmPendingModules);
                return true;
            }();
            (void)hooked;
            evalJitState().pagePendingModules.push_back(std::move(m));
        }
    }

    if (res.thrown && !hasImportStmt(code)) {
        bronze::embed::Persistent thrownRoot(res.value);
        std::string errStr = bronze::embed::toUtf8(thrownRoot.get());
        res.value = thrownRoot.get();
        const bool isAwaitSyntax =
            errStr.find("SyntaxError") != std::string::npos && errStr.find("await") != std::string::npos;
        if (isAwaitSyntax && !hasAwaitStmt(code)) {
            // The failed attempt is off the stack and superseded: its handle
            // is retired here so the one written below is the run's only one.
            if (moduleHandleOut && *moduleHandleOut) bronze::embed::unloadModule(*moduleHandleOut);
            auto retryCompiled = compileWithPumping(engine, opts, wrapAsyncIife(code, filename));
            res = bronze::eval::runCompiledScript(std::move(retryCompiled), opts);
        }
    }
    return res;
}

bool evalScriptJit(engine::Engine& engine, const std::string& code, const std::string& filename,
                   bronze::embed::ModuleHandle* moduleHandleOut, bool moduleFile, ScriptGoal goal) {
    HostEvalScope evalScope;
    auto res = evalScriptJitResult(engine, code, filename, moduleHandleOut, moduleFile, goal);
    if (!reportCallResult(engine, res, "evalScriptJit", filename)) {
        return false;
    }

    drainMicrotasksAndLocalFetches();
    // While the page loads, its rejections are told of in their turn among
    // the queued tasks, before `load` (Engine::dispatchDocumentReadyEvents).
    const dom::Document* page = engine.document();
    if (!page || page->readyState() == "complete") settleRejections();
    std::fflush(stdout);

    if (hasTestFailure() || engine.hasTestFailure()) {
        return false;
    }
    return true;
}

bool evalScriptFileJit(engine::Engine& engine, const std::string& filePath) {
    HostEvalScope evalScope;
    std::error_code ec;
    std::filesystem::path p(filePath);
    if (!std::filesystem::exists(p, ec)) {
        LOG_ERROR("evalScriptFileJit: file does not exist: %s", filePath.c_str());
        setTestFailure(true);
        engine.setTestFailure(true);
        return false;
    }

    if (!isWebHostGlobalsInstalled()) {
        installWebHostGlobals(engine);
    }
    installScriptLogSink();

    auto absPath = std::filesystem::absolute(p, ec);
    // require('./x') in the script resolves against the script's directory,
    // as brokit's own runner and Node have it (docs/brokit-api.js), not the
    // cwd: for the script's run and what it awaits to its end.
    brokit::api::RequireDirGuard requireDir(absPath.parent_path());

    std::string content;
    {
        std::ifstream ifs(absPath, std::ios::binary);
        if (ifs.is_open()) {
            content.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        }
    }

    bronze::eval::EvalOptions opts;
    opts.filename = absPath.string();
    opts.hostGlobals = registeredHostGlobals();
    opts.moduleRoots = moduleRootsFor(engine);
    // No moduleAccessCheck: this is the headless driver's own script (its one
    // caller, evalScriptFile from headless_driver), the harness rather than
    // the app, whose reads are not the app's to be refused, as
    // requireHarnessPathAccess has it for the harness's natives. A module the
    // app's page or a dynamic import reaches is still checked.
    opts.entryResolvesAs = absPath;
    opts.retainSource = true;
    // The consuming half of the same seam: a specifier that resolves to a file
    // the page already evaluated binds that instance instead of compiling a
    // second copy of it into this unit. The driver's OWN file is the entry and
    // is never published, so running the same driver twice runs it twice.
    opts.moduleRegistry = true;
    opts.publishTopLevel = true;
    opts.livesForProcess = true;
    configureCodeCache(opts);

    // The script's last statement records that it RAN to its end. A script
    // suspended at a top-level `await` (the async-IIFE form, or a module's
    // native TLA) returns from its top level long before that, and without
    // the marker a run would stop there: the rest of the test never executed
    // and the run still read as a pass.
    if (!awaitPageModules(engine, absPath.string())) return false;

    const std::string source = content + kScriptDoneMarker;
    resetScriptDone();

    bronze::embed::CallResult res;
    if (hasAwaitStmt(content) && !hasImportStmt(content)) {
        auto compiled = compileWithPumping(engine, opts, wrapAsyncIife(source, absPath.string()));
        res = bronze::eval::runCompiledScript(std::move(compiled), opts);
    } else {
        auto compiled = compileWithPumping(engine, opts, source);
        res = bronze::eval::runCompiledScript(std::move(compiled), opts);
        if (res.thrown) {
            // Rooted across the allocating toUtf8, as in evalScriptJitResult.
            bronze::embed::Persistent thrownRoot(res.value);
            std::string errStr = bronze::embed::toUtf8(thrownRoot.get());
            res.value = thrownRoot.get();
            const bool isAwaitSyntax =
                errStr.find("SyntaxError") != std::string::npos && errStr.find("await") != std::string::npos;
            if (isAwaitSyntax && !hasImportStmt(content)) {
                auto retryCompiled = compileWithPumping(engine, opts, wrapAsyncIife(source, absPath.string()));
                res = bronze::eval::runCompiledScript(std::move(retryCompiled), opts);
            }
        }
    }

    if (!reportCallResult(engine, res, "evalScriptFileJit", absPath.string())) {
        return false;
    }

    drainMicrotasksAndLocalFetches();
    awaitScriptCompletion(engine, absPath.string());
    settleRejections();
    std::fflush(stdout);

    if (hasTestFailure() || engine.hasTestFailure()) {
        return false;
    }
    return true;
}

namespace {

std::filesystem::path resolveReloadModulePath(engine::Engine& engine, const std::string& rawPath) {
    namespace fs = std::filesystem;
    Compartment* comp = currentCompartment();
    const bool appViewOverride = comp && comp->kind == CompartmentKind::AppView && !comp->appDir.empty();
    const auto& mounts = engine.assetMounts().mounts();
    std::string bestPrefix;
    std::string bestTarget;
    for (const auto& [prefix, target] : mounts) {
        if (prefix.empty() || rawPath.rfind(prefix, 0) != 0) continue;
        const bool boundary = rawPath.size() == prefix.size() || rawPath[prefix.size()] == '/' || prefix.back() == '/';
        if (!boundary || prefix.size() <= bestPrefix.size()) continue;
        bestPrefix = prefix;
        bestTarget = (appViewOverride && prefix == "/app") ? comp->appDir : target;
    }
    fs::path candidate;
    if (!bestPrefix.empty()) {
        std::string rel = rawPath.substr(bestPrefix.size());
        while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
        candidate = rel.empty() ? fs::path(std::u8string(bestTarget.begin(), bestTarget.end()))
                                : fs::path(std::u8string(bestTarget.begin(), bestTarget.end())) /
                                      fs::path(std::u8string(rel.begin(), rel.end()));
    } else {
        fs::path p(std::u8string(rawPath.begin(), rawPath.end()));
        if (p.is_absolute()) {
            candidate = std::move(p);
        } else {
            const std::string& base =
                (comp && !comp->basePath.empty()) ? comp->basePath : engine.appFolder();
            candidate = base.empty() ? p : fs::path(std::u8string(base.begin(), base.end())) / p;
        }
    }
    std::error_code ec;
    fs::path resolved = fs::weakly_canonical(candidate, ec);
    return ec ? candidate : resolved;
}

}  // namespace

void clearReloadedModulesForRealm(bronze::embed::Realm* realm) {
    auto* st = evalJitStateIfPresent();
    if (!st || !realm) return;
    for (auto it = st->reloadedModules.begin(); it != st->reloadedModules.end();) {
        if (it->realm == realm) {
            if (it->handle != 0) bronze::embed::unloadModule(it->handle);
            it = st->reloadedModules.erase(it);
        } else {
            ++it;
        }
    }
}

void clearAllReloadedModules() {
    auto* st = evalJitStateIfPresent();
    if (!st) return;
    for (const auto& entry : st->reloadedModules) {
        if (entry.handle != 0) bronze::embed::unloadModule(entry.handle);
    }
    st->reloadedModules.clear();
}

bronze::Value reloadModuleInPlace(engine::Engine& engine, const std::string& rawPath) {
    namespace fs = std::filesystem;
    if (rawPath.empty()) return ev::throwError("bro.app.reloadModule: path must not be empty");
    const fs::path resolved = resolveReloadModulePath(engine, rawPath);
    const std::u8string u8 = resolved.generic_u8string();
    const std::string key(u8.begin(), u8.end());
    requirePathAccess(key, false);

    std::error_code ec;
    if (!fs::is_regular_file(resolved, ec)) {
        return ev::throwError("bro.app.reloadModule: module not found '" + rawPath + "' (" + key + ")");
    }
    std::ifstream ifs(resolved, std::ios::binary);
    if (!ifs.is_open()) {
        return ev::throwError("bro.app.reloadModule: cannot read '" + rawPath + "'");
    }
    std::string code((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());

    ev::Realm* realm = ev::currentRealm();
    ev::invalidateModuleRegistryEntry(key);
    bronze::embed::ModuleHandle newHandle = 0;
    bronze::embed::CallResult res =
        evalScriptJitResult(engine, code, key, &newHandle, /*moduleFile=*/true, ScriptGoal::Module,
                            /*allowAot=*/false);
    if (res.thrown) {
        const ev::Persistent errVal(res.value);
        if (newHandle != 0) bronze::embed::unloadModule(newHandle);
        return ev::throwValue(errVal.get());
    }

    if (newHandle != 0) {
        auto& reloaded = evalJitState().reloadedModules;
        bool replaced = false;
        for (auto& entry : reloaded) {
            if (entry.realm == realm && entry.key == key) {
                if (entry.handle != 0) bronze::embed::unloadModule(entry.handle);
                entry.handle = newHandle;
                replaced = true;
                break;
            }
        }
        if (!replaced) reloaded.push_back({realm, key, newHandle});
    }

    Value ns = ev::undefined();
    ev::lookupModuleRegistryEntry(key, ns);
    return ns;
}

} // namespace bro::bronze_host
