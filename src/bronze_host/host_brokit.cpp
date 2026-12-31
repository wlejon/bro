// brokit in the bronze realm bro owns: everything the web platform provides
// that is not bound to the engine's clock, window or document.
//
// Two halves, one install point. The Node half — `require()` and the modules
// it hands back (`fs`, `path`, `os`, `child_process`, `net`, `dgram`), plus
// `process` — which bro apps have always had: the launcher and the project
// manager read the workshop with `fs` and spawn tools with `child_process`.
// And the web half — `fetch` with `Headers`/`Request`/`Response`, `URL`,
// `Blob`/`File`/`FileReader`, `TextEncoder`/`TextDecoder`, `btoa`/`atob`,
// `AbortController`, `WebSocket`, `EventSource`, `FormData`, `structuredClone`,
// the streams, `crypto`, `indexedDB`, `EventTarget`,
// `MessageChannel` — which brokit already ships as bronze-compiled JS and C++
// (../brokit/src/api).
//
// What is NOT installed from brokit, and why: `console` aside, every brokit
// installer that would REPLACE a value this layer binds to the engine is
// skipped — timers (`setTimeout` runs on the engine clock, virtual under
// headless advanceTime; host_timers.cpp), `navigator` (gamepads and the
// clipboard live on it; dom_gamepad.cpp), and `localStorage`/`sessionStorage`
// (per-document, persisted beside the app; dom_storage.cpp). A second
// registration of those names would swap the bound value for one that is not.
//
// Order follows brokit's own installAll() (api.cpp): the module registry
// first, because every module below registers into it; `EventTarget` before
// `MessageChannel`, whose `MessagePort` chains its prototype onto it at
// install time; `Buffer` after encoding and base64, which buffer.js reads at
// install time; `require` last.
//
// Three names are lifted from `globalThis` into bronze's host registry after
// the install that put them there. `bronze_global_get` asks the registry
// BEFORE the global object (bronze runtime/rt_global.cpp), and brokit's fetch
// is registered twice: fetch.cpp puts the native in the registry, then
// fetch_classes.js assigns the wrapper that understands `Request`, `Headers`
// and `FormData` bodies onto `globalThis.fetch`. Without the lift, compiled
// app code would read the native and lose that wrapper. `Buffer` and
// `structuredClone` are assigned by JS only and would resolve either way; they
// are lifted so all three read through the same path.
//
// Pumps: brokit's fetch, WebSocket, raw-socket and fs.watch completions are
// polled, not pushed — each family exposes a `__brokit_*_tick` the host calls
// once per turn. hostFrame (dom_globals.cpp) calls pumpBrokitTicks() as a
// host-task step, and headless advanceTime/flush call it so a `fetch().then`
// resolves across one advanceTime in a test.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_context.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_solve.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_web_globals.h"
#include "bronze_host/host_html_interfaces.h"

#include "engine/engine.h"
#include "util/asset_mounts.h"
#include "util/object_url.h"

#include "api/api.h"

#include <chrono>
#include <memory>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

// The `__brokit_*_tick` functions are thread-local C++ queue drainers owned by
// the app compartment (id 0). Child compartments (iframe/window/appview/panel)
// share the same brokit C++ queues and must NOT overwrite these roots with
// child-realm wrappers that die when the child closes.
struct BrokitPumps {
    ev::Persistent fetchTick;
    ev::Persistent wsTick;
    ev::Persistent netTick;
    ev::Persistent fsWatchTick;
    ev::Persistent fsAsyncTick;
    ev::Persistent fetchHasPending;
    ev::Persistent fsAsyncHasPending;
};

BrokitPumps* brokitPumpsIfPresent() {
    return hostContext().slotIfPresent<BrokitPumps>(HostSlot::Brokit);
}

Value globalProperty(const char* name) {
    ev::GlobalValue gt = ev::globalValue("globalThis");
    if (!gt.found || !ev::isObject(gt.value)) return ev::undefined();
    return ev::getProperty(gt.value, name);
}

void callTick(const ev::Persistent& slot, const char* name) {
    Value fn = slot.get();
    if (!ev::isFunction(fn)) return;
    ev::CallResult r = ev::call(fn, ev::undefined(), {});
    if (r.thrown) reportBronzeError(name, r.value);
}

bool askPending(const ev::Persistent& slot) {
    Value fn = slot.get();
    if (!ev::isFunction(fn)) return false;
    ev::CallResult r = ev::call(fn, ev::undefined(), {});
    return !r.thrown && ev::toBool(r.value);
}

}  // namespace

void installBrokitIndexedDbJsApi() {
    wakeNextIndexedDB();
    brokit::api::installIndexedDB();
    brokit::api::installIndexedDBJS();
    adoptGlobalProperty("indexedDB", ev::GlobalKind::Readonly);
    for (const char* name : {"IDBRequest", "IDBOpenDBRequest", "IDBDatabase", "IDBTransaction",
                             "IDBObjectStore", "IDBIndex", "IDBCursor", "IDBCursorWithValue",
                             "IDBFactory", "IDBKeyRange", "IDBRecord", "IDBVersionChangeEvent", "DOMStringList"}) {
        adoptGlobalProperty(name);
    }
}

void installBrokitCompressionJsApi() {
    brokit::api::installCompression();
    adoptGlobalProperty("CompressionStream");
    adoptGlobalProperty("DecompressionStream");
}

void installBrokitZlibJsApi() {
    brokit::api::installZlib();
}

void installBrokitSqliteJsApi() {
    brokit::api::installSqlite();
    brokit::api::installSqliteJS();
}

// require('crypto') as Node's module (createHash, createHmac, ...); the web
// `crypto` global is installed eagerly and is what the module carries as
// `webcrypto`.
void installBrokitCryptoJsApi() {
    brokit::api::installCryptoHash();
}

// require('download'): a URL to a file on a native thread.
void installBrokitDownloadJsApi() {
    brokit::api::installDownload();
}

void installBrokitNetJsApi() {
    brokit::api::installNet();
    brokit::api::installNetJS();
    brokit::api::installWebSocketServerJS();
    brokit::api::installHttp();
    brokit::api::installHttpJS();
    adoptGlobalProperty("WebSocketServer");
    if (BrokitPumps* pumps = brokitPumpsIfPresent(); pumps && currentCompartmentId() == 0) {
        pumps->netTick.set(globalProperty("__brokit_net_tick"));
    }
}

void installBrokitGlobals(engine::Engine& engine) {
    namespace bk = brokit::api;

    bk::setHostTaskPoster(postHostTask);

    util::setObjectURLResolver([](const std::string& url) -> std::shared_ptr<const util::ObjectURLData> {
        // One made in a worker too; and any thread may ask.
        const std::shared_ptr<const bk::BlobSnapshot> blob = bk::objectURLSnapshot(url);
        if (!blob) return nullptr;
        auto out = std::make_shared<util::ObjectURLData>();
        bk::readBlobSnapshot(*blob, out->bytes, out->type);
        return out;
    });

    bk::installModuleRegistry();
    bk::installConsole();
    bk::installURL();
    bk::installCrypto();
    bk::installSubtleCrypto();
    bk::installEncoding();
    bk::installAbortController();
    bk::installStructuredClone();
    bk::installBlob();
    bk::installURLObject();
    bk::installProcess();
    markProcessBrowser();
    bk::installOS();
    bk::installPath();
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
    adoptGlobalProperty("fetch");
    bk::installXMLHttpRequest();
    bk::installBase64();
    adoptGlobalProperty("btoa");
    adoptGlobalProperty("atob");
    bk::installEventTarget();
    adoptGlobalProperty("CustomEvent");
    bk::installMessageChannel();
    bk::installEvents();
    {
        ev::GlobalValue evt = ev::globalValue("Event");
        if (evt.found && ev::isFunction(evt.value)) {
            Value evtProto = ev::getProperty(evt.value, "prototype");
            if (ev::isObject(evtProto)) {
                ev::setPrototype(gamepadEventHostClass().prototype(), evtProto);
            }
        }
    }
    bk::installUtil();
    bk::installBuffer();
    adoptGlobalProperty("Buffer");
    adoptGlobalProperty("structuredClone");
    bk::installRequire();
    bk::setRequireEvaluator(evalRequireModule);  // in process, through the code cache
    // Not bk::installImage(): broimage_api installs the same typed-array
    // kernels (and the codecs beside them) onto `bro.image`, from
    // installCoreApis, so brokit's copy would only be overwritten.

    // Where bro's virtual paths (`/app`, `/lib`, `/system`, ...) point, so
    // `fs.readFileSync('/app/data.json')` and `fetch('/app/data.json')` read
    // the file the engine's own loaders read (one mount table serves both),
    // and the app directory as the base a relative `fs` path or `fetch` URL
    // resolves against. IndexedDB files land where dom_storage.cpp
    // keeps localStorage's `.storage.json`.
    if (currentCompartmentId() == 0) {
        for (const auto& [prefix, target] : engine.assetMounts().mounts()) {
            bk::addFsPrefixMount(prefix, target);
        }
        if (!engine.appDir().empty()) {
            bk::addFsBasePath(engine.appFolder());
            bk::addFetchBasePath(engine.appFolder());
            bk::addFetchUrlMount("bro://app", engine.appDir());
            const std::string& app = engine.appFolder();
            bk::setRequireBasePath(std::filesystem::path(std::u8string(app.begin(), app.end())));
        }
        // Resolve IndexedDB's folder dynamically per compartment so an
        // <appview>, its iframes, or an isolated window never reads or deletes
        // the host app's databases even though they share the main thread.
        // The Engine is asked for as a path is wanted: two on one thread have
        // one resolver between them, and either may end first.
        bk::setIndexedDBPathResolver([]() -> std::string {
            if (onPageRealmThread()) {
                for (const Compartment* c = currentCompartment(); c; c = c->parent) {
                    if (!c->storageFolder.empty()) return c->storageFolder;
                    if (c->kind == CompartmentKind::AppView) return c->appDir;
                }
            }
            const engine::Engine* eng = hostEngine();
            return !eng || eng->appDir().empty() ? std::string() : hostStorageFolder(eng->appDir());
        });

        BrokitPumps& pumps = hostContext().slot<BrokitPumps>(HostSlot::Brokit);
        pumps.fetchTick.set(globalProperty("__brokit_fetch_tick"));
        pumps.wsTick.set(globalProperty("__brokit_ws_tick"));
        pumps.fsWatchTick.set(globalProperty("__brokit_fs_watch_tick"));
        pumps.fsAsyncTick.set(globalProperty("__brokit_fs_async_tick"));
        pumps.fetchHasPending.set(globalProperty("__brokit_fetch_has_pending"));
        pumps.fsAsyncHasPending.set(globalProperty("__brokit_fs_async_has_pending"));
    }
}

void dropBrokitPumpsForCompartment(uint64_t) {}

void cleanupBrokitForEngineEnd() {
    brokit::api::dropThreadObjectURLs();
    brokit::api::setRequireBasePath({});
    brokit::api::clearThreadMounts();
    brokit::api::cleanupIndexedDB();
}

void pumpBrokitTicks() {
    drainSolveAsyncCompletions();
    BrokitPumps* pumps = brokitPumpsIfPresent();
    if (!pumps) return;
    callTick(pumps->fetchTick, "__brokit_fetch_tick");
    callTick(pumps->wsTick, "__brokit_ws_tick");
    callTick(pumps->netTick, "__brokit_net_tick");
    callTick(pumps->fsWatchTick, "__brokit_fs_watch_tick");
    callTick(pumps->fsAsyncTick, "__brokit_fs_async_tick");
}

void resetBrokitForReload() {
    // brokit's natives and facades are installed once and outlive the page;
    // what the page started on them does not. An fs.watch listener of the old
    // page run after its modules were unloaded read its freed closure and
    // aborted the process (helmapps Term, which watches its settings dir); a
    // fetch or fs.promises reaction would do the same. Only the main
    // thread's state: each worker's brokit is its own, and
    // detachAllWorkersForReload has ended the worker.
    if (!brokitPumpsIfPresent()) return;
    brokit::api::resetPageState();
}

void drainMicrotasksAndLocalFetches(bool always, double fileWaitMs) {
    // A turn's local-fetch settling stops after this long, or this many
    // rounds (each round is a task whose reactions may issue more fetches);
    // whatever is still parked settles at the next pump instead.
    constexpr double kBudgetMs = 8.0;
    constexpr int kMaxRounds = 64;
    using Clock = std::chrono::steady_clock;
    const auto msSince = [](Clock::time_point t) {
        return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
    };
    const auto start = Clock::now();
    double waited = 0;   // for files' reads, of the turn's fileWaitMs
    for (int round = 0;; ++round) {
        if ((always && round == 0) || ev::microtasksPending()) ev::drainMicrotasks();
        if (!brokitPumpsIfPresent() || round >= kMaxRounds) return;
        if (msSince(start) >= kBudgetMs && round > 0) return;
        const auto asked = Clock::now();
        if (brokit::api::settleLocalFetches(fileWaitMs - waited) == 0) return;
        waited += msSince(asked);
    }
}

bool brokitHasWorkInFlight() {
    if (hasSolveAsyncInFlight()) return true;
    BrokitPumps* pumps = brokitPumpsIfPresent();
    if (!pumps) return false;
    // Only requests that complete: brokit's websocket, net and fs.watch
    // predicates are true for as long as a socket or a watcher is merely
    // open, and an app holding one (lib/settings.js watches its settings
    // file) would never be idle and never be collected.
    return askPending(pumps->fetchHasPending) ||
           askPending(pumps->fsAsyncHasPending);
}

bool waitHostServerEvents(double timeoutMs) {
    return brokit::api::waitForNetEvents(timeoutMs);
}

void wakeHostServerWait() {
    brokit::api::wakeNetWait();
}

}  // namespace bro::bronze_host
