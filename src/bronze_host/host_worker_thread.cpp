#include "bronze_host/host_worker_internal.h"
#include "bronze_host/host_repeatable.h"
#include "bronze_host/host_offscreen_canvas.h"
#include "bronze_host/host_offscreen_webgl.h"
#include "bronze_host/app_aot.h"
#include "bronze_host/code_cache_build.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_extensions.h"
#include "bronze_host/eval.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_confine.h"
#include "bronze_host/host_file_system.h"
#include "bronze_host/host_headless.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_intl.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_performance_entries.h"
#include "bronze_host/host_rejection_events.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_script_log.h"
#include "bronze_host/host_service_worker.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_globals.h"
#include "bronze_host/host_worker_scope.h"
#include "engine/app_permissions.h"
#include "engine/engine.h"
#include "eval/eval.h"
#include "util/log.h"
#include "util/main_loop_wake.h"
#include "util/object_url.h"
#include <api/api.h>
#include "embed/embed_access.h"
#include "embed/embed_error.h"
#include "embed/embed_gc.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

// The calling worker's loop, for threads that may outlive it: `wake` is
// cleared as the thread ends.
struct LoopWake {
    std::mutex mu;
    std::function<void()> wake;
};
thread_local std::shared_ptr<LoopWake> t_loopWake;

// The calling worker's `error` event, for what throws where only the runtime
// is there to catch it (an EventTarget's listener, a microtask).
thread_local std::function<void(Value)> t_uncaught;

void setUncaughtSink(std::function<void(Value)> sink) {
    t_uncaught = std::move(sink);
    ev::EventHostHooks hooks;
    if (t_uncaught) {
        hooks.report = [](Value thrown) {
            if (!t_uncaught) return false;
            t_uncaught(thrown);
            return true;
        };
    }
    ev::setEventHostHooks(hooks);
}

// brokit's web and Node APIs, on a worker's thread.
void installWorkerWebApis() {
    namespace bk = brokit::api;
    bk::installModuleRegistry();
    bk::installConsole();
    installScriptLogSink();
    bk::installTimers();
    bk::installURL();
    bk::installCrypto();
    bk::installSubtleCrypto();
    bk::installEncoding();
    bk::installTreeWalker();
    bk::installAbortController();
    bk::installStructuredClone();
    bk::installBlob();
    bk::installURLObject();
    bk::installProcess();
    markProcessBrowser();
    bk::installOS();
    bk::installPath();
    wakeNextIndexedDB();
    bk::installIndexedDB();
    bk::installIndexedDBJS();
    bk::installReadableStream();
    bk::installFetch();
    bk::installWritableStream();
    bk::installFS();
    bk::installFSWatch();
    bk::installChildProcess();
    bk::installWebSocket();
    bk::installWebSocketJS();
    bk::installEventSource();
    bk::installFormData();
    bk::installFetchClasses();
    {
        ev::GlobalValue gt = ev::globalValue("globalThis");
        if (gt.found && ev::isObject(gt.value)) {
            Value f = ev::getProperty(gt.value, "fetch");
            if (!ev::isUndefined(f)) ev::registerGlobal("fetch", f);
        }
    }
    bk::installXMLHttpRequest();
    bk::installCompression();
    bk::installBase64();
    bk::installEventTarget();
    bk::installMessageChannel();
    bk::installEvents();
    bk::installUtil();
    bk::installBuffer();
    {
        ev::GlobalValue gtv = ev::globalValue("globalThis");
        if (gtv.found && ev::isObject(gtv.value)) {
            ev::Persistent gt(gtv.value);
            Value buf = ev::getProperty(gt.get(), "Buffer");
            if (!ev::isUndefined(buf)) ev::registerGlobal("Buffer", buf);
            Value sc = ev::getProperty(gt.get(), "structuredClone");
            if (!ev::isUndefined(sc)) ev::registerGlobal("structuredClone", sc);
        }
    }
    bk::installZlib();
    bk::installNet();
    bk::installNetJS();
    bk::installWebSocketServerJS();
    bk::installHttp();
    bk::installHttpJS();
    bk::installSqlite();
    bk::installSqliteJS();
    bk::installCryptoHash();
    bk::installDownload();
    bk::installRequire();
    bk::setRequireEvaluator(evalRequireModule);  // in process, through the code cache
}

}  // namespace

std::function<void()> threadLoopWake() {
    if (!t_loopWake) return [] { util::wakeMainLoop(); };
    return [w = t_loopWake] {
        std::lock_guard<std::mutex> lock(w->mu);
        if (w->wake) w->wake();
    };
}

bool reportToWorkerScope(Value thrown) {
    if (!t_uncaught) return false;
    t_uncaught(thrown);
    return true;
}

void WorkerInstance::wakeFromAtomics(void* arg) {
    auto* self = static_cast<WorkerInstance*>(arg);
    if (!self) return;
    {
        std::lock_guard<std::mutex> lock(self->toWorkerMutex_);
        self->atomicsWake_ = true;
    }
    self->toWorkerCv_.notify_all();
}

void WorkerInstance::threadFunc() {
    // Where a worker's boot goes, for the one line logged once its script
    // has run: the env, brokit, bro's own globals, then compile + top level.
    using BootClock = std::chrono::steady_clock;
    const BootClock::time_point bootStart = BootClock::now();
    BootClock::time_point bootMarks[4] = {bootStart, bootStart, bootStart, bootStart};
    setThreadGrants(&grants_);
    setThreadCutOff(&cutOff_);
    engine::setThreadMayAsk([this] { return terminated_.load(std::memory_order_acquire); }, grants_);
    seedWorker(workerId_);
    const ProfilerThreadScope profiled(scriptPath_);  // bro.profiler {threads: 'workers'}
    installImageBitmapGlobals();
    // The bro.math classes BEFORE the roots, as in the main realm: the root
    // aliases their constructors (host_math_funcs.cpp). Per thread, like
    // ImageBitmap's.
    installMathGlobals();
    // VideoEncoder / GifEncoder over typed arrays: a worker renders frames and
    // encodes them without handing every frame to the page (host_video.cpp).
    if (!confined_) installVideoGlobals();
    t_loopWake = std::make_shared<LoopWake>();
    t_loopWake->wake = [this] { wakeFromAtomics(this); };
    if (role_) {
        adoptThreadMailbox(role_->mailbox());
        origin_ = role_->origin();
    }
    if (!origin_.folder.empty()) setThreadWebOrigin(origin_);

    // bro.server on this thread names THIS loop (native_server.cpp): stop()
    // ends it the way close() does, and the tick rate is the cadence the
    // idle wait below runs at. Set before the roots so the natives are wired
    // when the script reads them.
    const auto startedAt = std::chrono::steady_clock::now();
    std::atomic<double> tickRateHz{0.0};  // 0 = the default idle cadence
    WorkerServerControl serverControl;
    serverControl.tickRate = [&tickRateHz] {
        const double hz = tickRateHz.load(std::memory_order_relaxed);
        return hz > 0.0 ? hz : 60.0;
    };
    serverControl.setTickRate = [&tickRateHz](double hz) { tickRateHz.store(hz, std::memory_order_relaxed); };
    serverControl.uptimeSec = [startedAt] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt).count();
    };
    serverControl.stop = [this] { terminated_.store(true, std::memory_order_release); };
    setWorkerServerControl(&serverControl);

    // What the script gave addEventListener. The on* attributes are read off the
    // global object at each dispatch.
    WorkerListeners listeners;
    const auto scopeHandler = [this](const std::string& type) -> Value {
        if (type != "error" && type != "message" && type != "messageerror" && type != "rtctransform" &&
            !(role_ && type == "connect"))
            return ev::undefined();
        const Value global = ev::globalValue("globalThis").value;
        return ev::isObject(global) ? ev::getProperty(global, "on" + type) : ev::undefined();
    };

    // To the page's Worker object, or whoever keeps this shared or service one.
    auto tellOwner = [this](const std::string& msg, const std::string& fn, int line) {
        if (role_) {
            role_->reportError(msg, fn, line);
        } else {
            auto errMsg = std::make_unique<Message>();
            errMsg->isError = true;
            errMsg->errorMessage = msg;
            errMsg->errorFilename = fn;
            errMsg->errorLineno = line;
            postToMain(std::move(errMsg));
        }
    };

    // An error nothing caught: `error` at this global, then to the owner,
    // unless a handler here cancelled it.
    auto dispatchWorkerError = [&](const std::string& msg, const std::string& fn, int line,
                                   Value error = ev::null()) {
        const bool handled = listeners.dispatch(
            ev::globalValue("globalThis").value, makeWorkerErrorEvent(msg, fn, line, error), "error",
            scopeHandler("error"), /*scopeError=*/true, [](Value thrown) {
                LOG_ERROR("[bronze:worker error handler] uncaught %s", thrownValueText(thrown).c_str());
            });
        if (!handled) tellOwner(msg, fn, line);
    };
    // Out of a handler or a listener.
    auto reportThrown = [&](Value value) {
        ev::Persistent thrown(value);
        const ev::ErrorPlace place = ev::placeOfError(thrown.get());
        const std::string text = thrownValueText(thrown.get());
        dispatchWorkerError(text, place.file.empty() ? scriptPath_ : place.file, static_cast<int>(place.line),
                            thrown.get());
    };
    setUncaughtSink(reportThrown);

    // WorkerGlobalScope's self is a readonly attribute (the window's is
    // [Replaceable]; host_global_kinds.h).
    registerHostGlobal("self", ev::globalValue("globalThis").value, ev::GlobalKind::Readonly);

    ev::setGlobalValue("isSecureContext", ev::fromBool(true));
    ev::setGlobalValue("crossOriginIsolated", ev::fromBool(false));

    auto jsPostMessage = [this](Value, std::span<const Value> args) -> Value {
        if (args.empty()) return ev::undefined();
        // The transfer list works in this direction too: ArrayBuffers,
        // ImageBitmaps and Meshes listed here move to the main realm.
        const Rooted payloadRoot(args[0]);
        std::vector<ev::Persistent> transfers = collectTransferList(args);
        auto msg = std::make_unique<Message>();
        const std::vector<Value> transferVals = currentValues(transfers);
        if (serializeMessage(payloadRoot.get(), transferVals, *msg)) {
            postToMain(std::move(msg));
        }
        return ev::undefined();
    };

    // The handler attributes, null until the script sets them (a bare
    // `onmessage = f` is the global object's [[Set]]); the loop below reads
    // them off the global object.
    // (A shared or service worker is spoken to by ports and events instead.)
    ev::setGlobalValue("onerror", ev::null());
    if (!role_) {
        ev::setGlobalValue("onmessage", ev::null());
        ev::setGlobalValue("onmessageerror", ev::null());
        ev::setGlobalValue("onrtctransform", ev::null());
        ev::setGlobalFunction("postMessage", 2, jsPostMessage);
    }
    ev::setGlobalFunction("close", 0, [this](Value, std::span<const Value>) -> Value {
        if (role_) role_->closing();
        terminated_.store(true, std::memory_order_release);
        return ev::undefined();
    });

    ev::setGlobalFunction("addEventListener", 2, [&listeners](Value, std::span<const Value> args) -> Value {
        listeners.add(args);
        return ev::undefined();
    });
    ev::setGlobalFunction("removeEventListener", 2, [&listeners](Value, std::span<const Value> args) -> Value {
        listeners.remove(args);
        return ev::undefined();
    });
    ev::setGlobalFunction("reportError", 1, [&](Value, std::span<const Value> args) -> Value {
        if (args.empty()) return ev::throwTypeError("reportError: 1 argument required");
        reportThrown(args[0]);
        return ev::undefined();
    });
    ev::setGlobalFunction("dispatchEvent", 1, [&](Value, std::span<const Value> args) -> Value {
        return listeners.dispatchEvent(ev::globalValue("globalThis").value, args, /*scope=*/true, scopeHandler,
                                       reportThrown);
    });

    bootMarks[0] = BootClock::now();
    installWorkerClock();
    if (!confined_) {
        installWorkerWebApis();
        // process.exit() ends this worker, as a Node worker's does, not the app.
        brokit::api::setProcessExitHook([this](int) {
            if (role_) role_->closing();
            requestStop();
        });
    }
    auto* eng = hostEngine();
    if (mounts_) {
        for (const auto& [prefix, target] : mounts_->mounts()) {
            brokit::api::addFsPrefixMount(prefix, target);
            brokit::api::addFetchPrefixMount(prefix, target);
        }
    } else if (eng) {
        for (const auto& [prefix, target] : eng->assetMounts().mounts()) {
            brokit::api::addFsPrefixMount(prefix, target);
            brokit::api::addFetchPrefixMount(prefix, target);
        }
    }
    const std::string& workerBase = !basePath_.empty() ? basePath_ : (eng ? eng->appFolder() : basePath_);
    if (!workerBase.empty()) {
        brokit::api::addFsBasePath(workerBase);
        brokit::api::addFetchBasePath(workerBase);
        brokit::api::setRequireBasePath(std::filesystem::path(std::u8string(workerBase.begin(), workerBase.end())));
        // Isolated compartments (appview or window with custom storageFolder)
        // keep their own IndexedDB folder even on Worker threads.
        brokit::api::setIndexedDBPath(!origin_.folder.empty() ? origin_.folder
                                                              : hostStorageFolder(workerBase));
    }
    // The page's `bro://app/` URLs resolve against this worker's own app
    // folder (an <appview>'s appDir, never the host page's).
    const std::string fetchAppDir = !appDir_.empty() ? appDir_ : (eng ? eng->appDir() : std::string());
    if (!fetchAppDir.empty()) brokit::api::addFetchUrlMount("bro://app", fetchAppDir);
    // `bro`: bro.net / bro.net.sync over this thread's own subscriber, the
    // sibling compute APIs over this thread's own classes, bro.server over
    // the control above (host_bro_root.cpp); the loop below polls them.
    bootMarks[1] = BootClock::now();
    if (confined_) {
        installConfinedRealm();  // host_confine.h
    } else {
        installWorkerBroRoot();
        if (auto* host = hostEngine(); host && host->installWorkerHostBindings()) {
            host->installWorkerHostBindings()();
        }
    }
    // The worker global's prototype chain, as the window's (host_global_proto.cpp):
    // String(self) is "[object DedicatedWorkerGlobalScope]".
    installGlobalPrototype(role_ ? role_->globalClass() : "DedicatedWorkerGlobalScope");
    // DOMRect, DOMPoint, DOMMatrix, DOMQuad (js/geometry.js), as on the page.
    installGeometryModule();
    // The page's Intl (and with it the builtins' locale methods), in place of
    // the smaller one bronze has of its own.
    installIntlGlobals();
    installIntlLocaleModule();
    if (!confined_) registerImageClones();
    // File system handles and navigator.storage, with createSyncAccessHandle.
    if (!confined_) installFileSystemModule(/*worker=*/true);
    // `location`, `name`, `origin`, ErrorEvent and the others every worker has.
    // (An --aot-build's worker was given no URL.)
    {
        std::string url = role_ ? role_->url() : url_;
        if (url.empty()) {
            const std::filesystem::path script(std::u8string(scriptPath_.begin(), scriptPath_.end()));
            const std::filesystem::path base(std::u8string(workerBase.begin(), workerBase.end()));
            const std::u8string file = (script.is_absolute() ? script : base / script).u8string();
            url = workerScriptUrl(std::string(file.begin(), file.end()), appDir_, std::string());
        }
        installWorkerScope(url, role_ ? role_->name() : std::optional<std::string>(name_), confined_);
    }
    // WebCodecs, over this thread's VideoEncoder.
    if (!confined_) installWebCodecsModule();
    // caches and navigator.locks, on the page's own.
    if (!confined_) deferWebWorkerModules(/*worker=*/true);

    // unhandledrejection / rejectionhandled at `self`: bronze reports on this
    // thread's own drains, and the loop below flushes after each of them.
    {
        RejectionSink sink;
        sink.what = "worker unhandledrejection";
        sink.queueFlush = [] {};  // the loop polls rejectionEventsPending()
        sink.global = [] {
            ev::GlobalValue gt = ev::globalValue("globalThis");
            return (gt.found && ev::isObject(gt.value)) ? gt.value : ev::undefined();
        };
        // (Its on* attribute has run: host_rejection_events.cpp.)
        sink.dispatch = [&listeners, &reportThrown](Value evt) {
            listeners.dispatch(ev::globalValue("globalThis").value, evt, ev::toUtf8(ev::getProperty(evt, "type")),
                               ev::undefined(), /*scopeError=*/false, reportThrown);
        };
        sink.onReported = [] { setTestFailure(true); };
        installRejectionTracking(std::move(sink));
    }
    auto flushRejections = [] {
        for (int i = 0; i < 8 && rejectionEventsPending(); ++i) {
            flushRejectionEvents();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        }
    };

    std::filesystem::path resolvedPath = scriptPath_;
    if (!resolvedPath.is_absolute() && !basePath_.empty()) {
        resolvedPath = std::filesystem::path(basePath_) / scriptPath_;
    }
    std::error_code ec;
    resolvedPath = std::filesystem::weakly_canonical(resolvedPath, ec);

    // importScripts(...urls): each script fetched and run in this global
    // scope, in order, before the call returns (HTML "import scripts into
    // worker global scope"); a file that cannot be read is a NetworkError and
    // a script's own throw propagates. URLs as `new Worker` takes them (file:,
    // bro://app/, a path), a relative one against the worker script's folder,
    // and blob: / data: URLs.
    const std::filesystem::path importBase = resolvedPath.parent_path();
    ev::setGlobalFunction("importScripts", 1, [this, importBase](Value, std::span<const Value> args) -> Value {
        std::vector<std::pair<std::string, std::string>> scripts;  // name, code
        for (const Value& a : args) {
            const std::string url = ev::toUtf8(a);
            std::string code;
            std::string name = url;
            std::vector<uint8_t> bytes;
            if (url.rfind("blob:", 0) == 0 || url.rfind("data:", 0) == 0) {
                if (!util::inlineURLBytes(url, bytes))
                    return ev::throwValue(hostMakeDomError("NetworkError", "importScripts: cannot load " + url));
                code.assign(bytes.begin(), bytes.end());
            } else {
                std::string path, err;
                if (!workerScriptPath(url, path, err))
                    return ev::throwValue(hostMakeDomError("NetworkError", "importScripts: " + url + ": " + err));
                const std::u8string folder = importBase.u8string();
                name = workerScriptFile(url, path, std::string(folder.begin(), folder.end()), appDir_, mounts_);
                if (name.find('\0') != std::string::npos)
                    return ev::throwValue(hostMakeDomError("NetworkError", "importScripts: path contains NUL byte"));
                const ev::ResolvedAccessPath resolved = ev::resolveAccessPath(name);
                if (resolved.loop)
                    return ev::throwValue(hostMakeDomError("NetworkError", "importScripts: too many levels of symbolic links"));
                requirePathAccess(resolved.path, false);
                name = resolved.path;
                if (std::optional<std::string> kept = role_ ? role_->importedText(name) : std::nullopt) {
                    code = std::move(*kept);
                } else {
                    const std::filesystem::path openPath(std::u8string(resolved.path.begin(), resolved.path.end()));
                    std::ifstream ifs(openPath, std::ios::binary);
                    if (!ifs.is_open())
                        return ev::throwValue(hostMakeDomError("NetworkError", "importScripts: cannot load " + url));
                    code.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                    if (role_) role_->imported(name, code);
                }
            }
            scripts.emplace_back(std::move(name), std::move(code));
        }
        for (const auto& [name, code] : scripts) {
            bronze::eval::EvalOptions o;
            o.filename = name;
            o.hostGlobals = registeredHostGlobals();
            if (mounts_) {
                for (const auto& [prefix, target] : mounts_->mounts())
                    o.moduleRoots.push_back({prefix, std::filesystem::path(target)});
            }
            o.retainSource = true;
            o.moduleAccessCheck = moduleReadCheck();
            o.shareAcrossThreads = true;
            o.classicScript = true;  // importScripts' scripts are classic scripts
            applyCodeCacheOptions(o);
            auto res = bronze::eval::evalScript(code, o);
            if (res.thrown) return ev::throwValue(res.value);
        }
        return ev::undefined();
    });

    installOffscreenCanvasGlobals();   // over brokit's timers
    allowOffscreenWebGL(gpu_);
    // Workers of its own, which end with it. (A service worker has none.)
    if (!confined_ && !(role_ && std::string_view(role_->globalClass()) == "ServiceWorkerGlobalScope")) {
        installWorkerClass([this, importBase, workerBase] {
            const std::u8string folder = importBase.u8string();
            WorkerMaker m;
            m.folder.assign(folder.begin(), folder.end());
            m.base = workerBase;
            m.appDir = appDir_;
            m.aotDir = aotDir_;
            m.mounts = mounts_;
            m.gpu = gpu_;
            return m;
        });
    }

    // Its own events and globals; or, for a page's worker, its fetches going
    // the way the page's do.
    if (role_) {
        role_->install();
    } else if (!confined_ && !aotBuild_ && !codeCacheBuild_ && inlineSource_.empty()) {
        const std::u8string file = resolvedPath.u8string();
        attachServiceWorkerToWorker(std::string(file.begin(), file.end()));
        recordCodeCacheWorker(appDir_, std::string(file.begin(), file.end()), workerBase, moduleScript_);
    }

    std::string scriptCode = inlineSource_;
    if (scriptCode.empty()) {
        std::ifstream ifs(resolvedPath, std::ios::binary);
        if (ifs.is_open()) {
            scriptCode.assign((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        }
    }

    // Before any of its script is resolved, and so before any of it runs.
    if (confined_) {
        std::vector<std::string> roots{appDir_.empty() ? workerBase : appDir_};
        if (mounts_) {
            for (const auto& [prefix, target] : mounts_->mounts()) roots.push_back(target);
        }
        confineThread(roots);
    }

    bronze::eval::EvalOptions opts;
    opts.filename = resolvedPath.string();
    opts.entryResolvesAs = resolvedPath;
    opts.moduleAccessCheck = moduleReadCheck();
    opts.hostGlobals = registeredHostGlobals();
    if (mounts_) {
        for (const auto& [prefix, target] : mounts_->mounts()) {
            opts.moduleRoots.push_back({prefix, std::filesystem::path(target)});
        }
    }
    opts.retainSource = true;
    opts.shareAcrossThreads = true;
    opts.classicScript = !moduleScript_;
    // (A blob's script may be one made up for this Worker alone.)
    opts.freedWithThreads = !inlineSource_.empty();
    // One module map for the script and what it import()s later, as the page has.
    opts.moduleRegistry = true;
    applyCodeCacheOptions(opts);

    // What a text that comes up as the worker runs is compiled with.
    const auto textOptions = [this](const std::string& name) {
        bronze::eval::EvalOptions o;
        o.filename = name;
        o.hostGlobals = registeredHostGlobals();
        o.moduleAccessCheck = moduleReadCheck();
        if (mounts_) {
            for (const auto& [prefix, target] : mounts_->mounts())
                o.moduleRoots.push_back({prefix, std::filesystem::path(target)});
        }
        o.retainSource = true;
        o.shareAcrossThreads = true;
        o.moduleRegistry = true;
        applyCodeCacheOptions(o);
        return o;
    };

    // eval and new Function in a worker of the app's own; a confined one
    // compiles nothing from a string.
    if (!confined_) {
        ev::setDynamicFunctionHook([](ev::DynamicFunctionKind kind, std::span<const Value> args) {
            return bronze::eval::evalFunction(kind, args);
        });
        ev::setDynamicEvalHook([textOptions](Value source, const std::string& scope) {
            bronze::eval::EvalOptions o = textOptions("<eval>");
            o.evalCode = scope;
            const ev::CallResult res = bronze::eval::evalScript(ev::toUtf8(source), o);
            return res.thrown ? ev::throwValue(res.value) : res.value;
        });
    }

    // import() of a path made up as it runs, answered as the page's is (eval.cpp)
    // with this worker's own mounts and globals. (The hook is this thread's.)
    ev::setDynamicImportHook([this, textOptions](Value specifier, const std::string& referrer, const std::string& type) {
        return answerDynamicImport(specifier, referrer, type, mounts_, [textOptions](const std::string& code, const std::string& standIn) {
            bronze::eval::EvalOptions o = textOptions(standIn);
            o.entryResolvesAs = std::filesystem::path(std::u8string(standIn.begin(), standIn.end()));
            return bronze::eval::evalScript(code, o);
        });
    });

    ev::Compartment* comp = nullptr;
    auto runInWorkerComp = [&](const std::function<void()>& fn) -> bool {
        if (terminated_.load(std::memory_order_acquire)) return false;
        if (!comp) {
            fn();
            return !terminated_.load(std::memory_order_acquire);
        }
        ev::CompartmentStatus s = ev::runInCompartment(comp, fn);
        if (s.state == ev::CompartmentState::Terminated) {
            if (!terminated_.load(std::memory_order_acquire)) {
                LOG_ERROR("worker '%s' aborted: %s%s%s", scriptPath_.c_str(), s.terminationReason.c_str(),
                          s.terminationSite.empty() ? "" : "\n    at ", s.terminationSite.c_str());
                tellOwner(s.terminationReason, scriptPath_, 0);  // nothing of the script's runs any more
            }
            terminated_.store(true, std::memory_order_release);
            return false;
        }
        return true;
    };

    if (aotBuild_) {
        // `--aot-build`: this realm is the one the unit is compiled against,
        // and the script does not run (app_aot.cpp, buildAppAot).
        if (!scriptCode.empty()) {
            aotBuild_->scriptRead = true;
            opts.feedbackInPath = aotBuild_->profilePath;
            opts.buildThreads = aotBuildThreads();
            if (aotBuild_->keepCurrent) {
                bronze::eval::LoadedModule existing = bronze::eval::loadModule(scriptCode, opts, aotBuild_->recordPath);
                if (existing.ok) {
                    aotBuild_->current = true;
                    aotBuild_->currentModule = existing.modulePath;
                }
            }
            if (!aotBuild_->current) {
                aotBuild_->result =
                    bronze::eval::buildModule(scriptCode, opts, aotBuild_->modulePath, aotBuild_->recordPath);
            }
        }
        terminated_.store(true, std::memory_order_release);
    } else if (codeCacheBuild_) {
        // `--build-code-cache`: compile `<key>.bzc` + `.mod` into `outDir`
        // with this worker realm's exact runtime options, without running it.
        if (!scriptCode.empty()) {
            codeCacheBuild_->scriptRead = true;
            opts.codeCacheDir = codeCacheBuild_->outDir;
            opts.codeCacheBrought.clear();
            opts.codeCacheMaxBytes = std::numeric_limits<uint64_t>::max();
            opts.buildThreads = codeCacheBuild_->buildThreads;
            codeCacheBuild_->result = bronze::eval::buildCodeCacheEntry(scriptCode, opts);
        }
        terminated_.store(true, std::memory_order_release);
    } else if (scriptCode.empty()) {
        LOG_ERROR("worker: empty or missing script: %s", resolvedPath.string().c_str());
        dispatchWorkerError("worker: empty or missing script: " + resolvedPath.string(), resolvedPath.string(), 0);
        if (role_) role_->scriptRan(false, "the script is empty or missing: " + resolvedPath.string());
    } else {
        ev::setAtomicsWaitWakeCallback(&WorkerInstance::wakeFromAtomics, this);
        ev::CompartmentOptions copts;
        copts.sliceMs = 0.0;  // unlimited slice; still preemptible & isolated on fatal()
        copts.stackBytes = size_t{8} << 20;
        copts.name = scriptPath_;
        comp = ev::createCompartment(ev::currentRealm(), copts);
        if (comp) {
            std::lock_guard<std::mutex> lock(compMutex_);
            if (terminated_.load(std::memory_order_acquire)) {
                ev::destroyCompartment(comp);
                comp = nullptr;
            } else {
                compartment_ = comp;
            }
        }

        // An installed app's worker script runs its ahead-of-time module, or
        // compiles to be harvested for one (app_aot.h, loadWorkerAotUnit). A
        // blob: or data: worker's text has no file to be the unit of.
        bootMarks[2] = BootClock::now();
        std::optional<bronze::eval::LoadedModule> aot;
        if (auto* eng = hostEngine(); eng && inlineSource_.empty()) {
            aot = loadWorkerAotUnit(*eng, scriptCode, opts, moduleScript_, basePath_, workerAot_, aotDir_, appDir_);
        }
        std::unique_ptr<bronze::eval::CompiledScript> compiled;
        if (!aot && !terminated_.load(std::memory_order_acquire)) {
            compiled = bronze::eval::compileScript(scriptCode, opts);
        }
        runInWorkerComp([&] {
            bronze::embed::CallResult res =
                aot ? bronze::eval::runModule(*aot, opts)
                    : bronze::eval::runCompiledScript(std::move(compiled), opts);
            bootMarks[3] = BootClock::now();
            auto ms = [](BootClock::time_point a, BootClock::time_point b) {
                return std::chrono::duration<double, std::milli>(b - a).count();
            };
            LOG_INFO("worker %s ready in %.1f ms (setup %.1f, brokit %.1f, bro %.1f, compile + top level %.1f)",
                     resolvedPath.filename().string().c_str(), ms(bootStart, bootMarks[3]),
                     ms(bootStart, bootMarks[0]), ms(bootMarks[0], bootMarks[1]), ms(bootMarks[1], bootMarks[2]),
                     ms(bootMarks[2], bootMarks[3]));

            if (res.thrown) {
                std::string errStr;
                ev::Persistent thrown(res.value);
                const ev::ErrorPlace place = ev::placeOfError(thrown.get());
                if (thrown.get().isObject()) {
                    Value st = ev::getProperty(thrown.get(), "stack");
                    if (ev::isString(st)) {
                        errStr = ev::toUtf8(st);
                    } else {
                        Value msg = ev::getProperty(thrown.get(), "message");
                        if (ev::isString(msg)) {
                            errStr = ev::toUtf8(msg);
                        }
                    }
                }
                if (errStr.empty()) {
                    errStr = thrownValueText(thrown.get());
                }
                LOG_ERROR("worker script execution failed for %s: %s", resolvedPath.string().c_str(), errStr.c_str());
                dispatchWorkerError(errStr, place.file.empty() ? resolvedPath.string() : place.file,
                                    static_cast<int>(place.line), thrown.get());
                if (role_) role_->scriptRan(false, errStr);
            } else if (role_) {
                role_->scriptRan(true, std::string());
            }
        });
    }

    ev::Persistent fetchTick(ev::globalValue("__brokit_fetch_tick").value);
    ev::Persistent wsTick(ev::globalValue("__brokit_ws_tick").value);
    ev::Persistent netTick(ev::globalValue("__brokit_net_tick").value);
    ev::Persistent fsWatchTick(ev::globalValue("__brokit_fs_watch_tick").value);
    ev::Persistent timersTick(ev::globalValue("__brokit_tick_timers").value);
    ev::Persistent timersNext(ev::globalValue("__brokit_next_timer").value);
    ev::Persistent fetchHasPending(ev::globalValue("__brokit_fetch_has_pending").value);
    ev::Persistent wsHasPending(ev::globalValue("__brokit_ws_has_pending").value);
    ev::Persistent netHasPending(ev::globalValue("__brokit_net_has_pending").value);
    ev::Persistent fsWatchHasPending(ev::globalValue("__brokit_fs_watch_has_pending").value);
    ev::Persistent fsAsyncTick(ev::globalValue("__brokit_fs_async_tick").value);
    ev::Persistent fsAsyncHasPending(ev::globalValue("__brokit_fs_async_has_pending").value);

    bool workSinceTrim = true;
    BootClock::time_point idleSince = BootClock::now();
    BootClock::time_point lastTrim = BootClock::now();

    while (!terminated_.load(std::memory_order_acquire)) {
        std::deque<std::unique_ptr<Message>> batch;
        {
            std::lock_guard<std::mutex> lock(toWorkerMutex_);
            batch.swap(toWorkerQueue_);
            atomicsWake_ = false;
        }

        const bool hadBatch = !batch.empty();
        bool didWork = hadBatch;
        bool hasPendingWork = false;
        double nextTimerMs = -1.0;

        if (!runInWorkerComp([&] {
                if (drainThreadMailbox()) didWork = true;
                for (auto& msg : batch) {
                    std::vector<ev::Persistent> ports;
                    ev::CallResult data = ev::catchThrow([&] { return deserializeMessage(*msg, 0, &ports); });
                    if (data.thrown) {
                        LOG_ERROR("[bronze:worker] dropping a message that does not deserialize: %s",
                                  thrownValueText(data.value).c_str());
                    }
                    const bool transform = msg->rtcTransform && !data.thrown;
                    const char* type = data.thrown ? "messageerror" : transform ? "rtctransform" : "message";
                    ev::Persistent event(data.thrown ? makeWorkerMessageErrorEvent()
                                         : transform ? beginRtcTransform(std::move(msg->rtcTransform), data.value)
                                                     : makeWorkerMessageEvent(ev::Persistent(data.value), ports));
                    if (transform && !ev::isObject(event.get())) continue;
                    // The handler as it is now: an earlier message's handler may
                    // have replaced it (Monaco's worker swaps onmessage on its first).
                    listeners.dispatch(ev::globalValue("globalThis").value, event.get(), type, scopeHandler(type),
                                       /*scopeError=*/false, reportThrown);
                    if (ev::microtasksPending()) ev::drainMicrotasks();
                }
                drainWorkerMessages();  // from the workers it made

                const double nowMs = workerClockMs();
                if (ev::isFunction(timersTick.get())) {
                    Value args[2] = {ev::fromDouble(nowMs), ev::fromDouble(1.0)};
                    for (int fired = 0; fired < 256; ++fired) {
                        ev::CallResult res =
                            ev::call(timersTick.get(), ev::undefined(), std::span<const Value>(args, 2));
                        if (ev::microtasksPending()) ev::drainMicrotasks();
                        if (res.thrown || !ev::isNumber(res.value) || ev::toDouble(res.value) != 0.0) break;
                        didWork = true;
                    }
                }
                if (ev::isFunction(fetchTick.get())) ev::call(fetchTick.get(), ev::undefined(), {});
                if (ev::isFunction(wsTick.get())) ev::call(wsTick.get(), ev::undefined(), {});
                if (ev::isFunction(netTick.get())) ev::call(netTick.get(), ev::undefined(), {});
                if (ev::isFunction(fsWatchTick.get())) ev::call(fsWatchTick.get(), ev::undefined(), {});
                if (ev::isFunction(fsAsyncTick.get())) ev::call(fsAsyncTick.get(), ev::undefined(), {});
                pollNet();
                commitOffscreenCanvases();
                tickWorkerCoreAndPackApis();
                tellWorkerPerformance();
                // A grant taken back while the app runs: what this Worker holds open
                // under it closes here (embed/embed_access.h).
                bronze::embed::revalidateHeldAccess();
                if (ev::microtasksPending()) didWork = true;
                // Every turn, pending microtasks or not: the checkpoint also runs the
                // deferred finalizers, among them the ones that free an ArrayBuffer's
                // external block, and a Worker whose handlers never await would
                // otherwise keep every buffer it was ever handed (a decode worker's
                // pixels, 24 MB a photo).
                ev::drainMicrotasks();
                flushRejections();

                auto checkPending = [&](const ev::Persistent& fn) {
                    if (!hasPendingWork && ev::isFunction(fn.get())) {
                        Value has = ev::call(fn.get(), ev::undefined(), {}).value;
                        if (ev::toBool(has)) hasPendingWork = true;
                    }
                };
                checkPending(fetchHasPending);
                checkPending(wsHasPending);
                checkPending(netHasPending);
                checkPending(fsWatchHasPending);
                checkPending(fsAsyncHasPending);

                if (ev::isFunction(timersNext.get())) {
                    Value nowVal = ev::fromDouble(workerClockMs());
                    ev::CallResult res =
                        ev::call(timersNext.get(), ev::undefined(), std::span<const Value>(&nowVal, 1));
                    if (!res.thrown && ev::isNumber(res.value)) nextTimerMs = ev::toDouble(res.value);
                }
            })) {
            break;
        }

        if (terminated_.load(std::memory_order_acquire)) break;
        if (role_ && role_->idle()) break;
        if (nextTimerMs == 0.0) {
            workSinceTrim = true;
            idleSince = BootClock::now();
            continue;
        }

        if (didWork || hasPendingWork) {
            workSinceTrim = true;
            idleSince = BootClock::now();
        } else if (workSinceTrim) {
            const auto now = BootClock::now();
            const double idleMs = std::chrono::duration<double, std::milli>(now - idleSince).count();
            const double sinceTrimMs = std::chrono::duration<double, std::milli>(now - lastTrim).count();
            if (idleMs >= 2000.0 && sinceTrimMs >= 10000.0) {
                const auto p = ev::heapPressure();
                if (p.oldGrowth > p.fullThreshold / 2) ev::collectGarbage();
                ev::releaseIdleHeapMemory();
                ev::releaseIdleCompiledBodies();
                workSinceTrim = false;
                lastTrim = BootClock::now();
            }
        }

        const double asyncAtomicsMs = ev::nextAsyncAtomicsTimeoutMs();
        if (asyncAtomicsMs == 0.0 || ev::microtasksPending()) continue;

        {
            std::unique_lock<std::mutex> lock(toWorkerMutex_);
            if (!toWorkerQueue_.empty() || atomicsWake_ || terminated_.load(std::memory_order_acquire)) continue;
            const double hz = tickRateHz.load(std::memory_order_relaxed);
            std::chrono::milliseconds wait;
            if (hz > 0.0) {
                double capMs = std::max(1.0, 1000.0 / hz);
                if (std::isfinite(asyncAtomicsMs)) capMs = std::min(capMs, std::max(1.0, asyncAtomicsMs));
                wait = std::chrono::milliseconds(static_cast<long long>(capMs));
            } else if (hasPendingWork) {
                double capMs = 5.0;
                if (std::isfinite(asyncAtomicsMs)) capMs = std::min(capMs, std::max(1.0, asyncAtomicsMs));
                wait = std::chrono::milliseconds(static_cast<long long>(capMs));
            } else {
                double capMs = 500.0;
                if (nextTimerMs > 0.0) capMs = std::min(capMs, nextTimerMs);
                if (std::isfinite(asyncAtomicsMs)) capMs = std::min(capMs, asyncAtomicsMs);
                long long t = static_cast<long long>(std::clamp(capMs, 1.0, 500.0));
                wait = std::chrono::milliseconds(t);
            }
            toWorkerCv_.wait_for(lock, wait);
        }
    }

    terminated_.store(true, std::memory_order_release);
    endWorkersMadeHere();
    // What it shares with other realms ends while its own still stands. (Its
    // locks and ports are given up whoever ended it: that is told.)
    setThreadCutOff(nullptr);
    if (role_) role_->ended();
    endRealmSharing();
    dropRealmHooks(0);
    threadMailbox()->close();

    ev::setAtomicsWaitWakeCallback(nullptr, nullptr);
    if (comp) {
        {
            std::lock_guard<std::mutex> lock(compMutex_);
            compartment_ = nullptr;
        }
        ev::destroyCompartment(comp);
        comp = nullptr;
    }

    // A worker compiled to be harvested leaves its harvest while its realm
    // still runs (bronze's harvest is per thread; app_aot.h settleWorkerAot).
    if (workerAot_.harvesting || workerAot_.coldEntries) {
        if (workerAot_.harvesting) bronze::embed::writeInlineCacheHarvests();
        settleWorkerAot(workerAot_);
    }

    releaseOffscreenCanvases();
    shutdownWorkerCoreAndPackApis();
    brokit::api::uninstallFetch();
    brokit::api::dropThreadObjectURLs();
    brokit::api::uninstallWebSocket();
    brokit::api::uninstallNet();
    brokit::api::uninstallFSWatch();
    // Here, not in the thread's exit: brokit's download table is thread_local,
    // and on Windows its destructor would join each download's thread under
    // the loader lock, which that thread needs to end.
    brokit::api::resetDownloads();
    brokit::api::cleanupSqlite();
    brokit::api::cleanupIndexedDB();
    uninstallRejectionTracking();
    releaseDynamicsWorlds();
    releaseNetState();
    brokit::api::setProcessExitHook(nullptr);
    {
        std::lock_guard<std::mutex> lock(t_loopWake->mu);
        t_loopWake->wake = nullptr;
    }
    setWorkerServerControl(nullptr);
    setUncaughtSink(nullptr);
    bronze::eval::endThreadPrograms();
    alive_.store(false, std::memory_order_release);
}

}  // namespace bro::bronze_host
