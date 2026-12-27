#include "bronze_host/host_worker_internal.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/eval.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_extensions.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_service_worker.h"
#include "bronze_host/host_web_globals.h"
#include "bronze_host/host_worker_role.h"
#include "bronze_host/host_worker_scope.h"
#include "engine/engine.h"
#include "util/asset_mounts.h"
#include "util/log.h"
#include "util/object_url.h"
#include "util/main_loop_wake.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

static std::mutex s_workersMutex;
static std::vector<WorkerInstance*> s_activeWorkers;
static std::atomic<uint64_t> s_workerIdSeq{1};

static HostClass g_workerClass;

// The calling thread, among all there have been (the system's ids are used
// again once a thread is gone).
static uint64_t makerThread() {
    static std::atomic<uint64_t> next{1};
    thread_local const uint64_t id = next.fetch_add(1, std::memory_order_relaxed);
    return id;
}

// Those whose Worker objects this thread holds: only it may touch them.
static std::vector<WorkerInstance*> workersMadeHere() {
    const uint64_t me = makerThread();
    std::vector<WorkerInstance*> out;
    std::lock_guard<std::mutex> lock(s_workersMutex);
    for (WorkerInstance* w : s_activeWorkers)
        if (w->maker() == me) out.push_back(w);
    return out;
}

// What a handler of a Worker object threw.
static void reportHandlerError(const char* what, Value thrown) {
    const ev::Persistent error(thrown);
    if (!reportToWorkerScope(error.get())) reportBronzeError(what, error.get());
}

static void hostWorkerDtor(void* p) {
    auto* w = static_cast<WorkerInstance*>(p);
    if (!w) return;
    {
        std::lock_guard<std::mutex> lock(s_workersMutex);
        auto it = std::find(s_activeWorkers.begin(), s_activeWorkers.end(), w);
        if (it != s_activeWorkers.end()) s_activeWorkers.erase(it);
    }
    if (w->isDraining()) {
        w->markGcFreed();
        return;
    }
    retireWorker(std::unique_ptr<WorkerInstance>(w));
}

// The threads that run, a worker's Worker object there or not.
struct RunningThreads {
    std::mutex mu;
    std::condition_variable ended;
    size_t count = 0;
};
static RunningThreads& runningThreads() {
    static auto* r = new RunningThreads();  // a thread may outlive the process's statics
    return *r;
}

static WorkerInstance* getWorker(Value v) {
    return static_cast<WorkerInstance*>(g_workerClass.unwrap(v));
}

static std::string percentDecode(const std::string& s) {
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hex(s[i + 1]) >= 0 && hex(s[i + 2]) >= 0) {
            out.push_back(static_cast<char>(hex(s[i + 1]) * 16 + hex(s[i + 2])));
            i += 2;
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

}  // namespace

bool postRtcTransform(Value worker, std::shared_ptr<void> pipe, std::span<const Value> dataAndTransfer) {
    WorkerInstance* const w = getWorker(worker);
    if (!w || dataAndTransfer.empty()) return false;
    const Rooted payload(dataAndTransfer[0]);
    const std::vector<ev::Persistent> transfers = collectTransferList(dataAndTransfer);
    auto msg = std::make_unique<Message>();
    const std::vector<Value> transferVals = currentValues(transfers);
    // (What cannot be cloned is an error of its own.)
    if (!serializeMessage(payload.get(), transferVals, *msg)) return true;
    msg->rtcTransform = std::move(pipe);
    w->postToWorker(std::move(msg));
    return true;
}

bool workerScriptPath(const std::string& url, std::string& path, std::string& err) {
    auto startsWith = [&](const char* p) { return url.rfind(p, 0) == 0; };
    std::string rest;
    if (startsWith("file://")) {
        rest = url.substr(7);
        if (rest.empty() || rest[0] != '/') { err = "unsupported file URL host"; return false; }
        if (rest.size() >= 3 && std::isalpha(static_cast<unsigned char>(rest[1])) && rest[2] == ':') {
            rest.erase(0, 1);
        }
    } else if (startsWith("bro://app/")) {
        rest = url.substr(10);
    } else {
        const size_t colon = url.find(':');
        const size_t slash = url.find('/');
        if (colon != std::string::npos && colon > 1 &&
            (slash == std::string::npos || colon < slash)) {
            err = "unsupported URL scheme '" + url.substr(0, colon) + ":'";
            return false;
        }
        if (url.find('\0') != std::string::npos) {
            err = "path contains NUL byte";
            return false;
        }
        path = url;
        return true;
    }
    const size_t cut = rest.find_first_of("?#");
    if (cut != std::string::npos) rest.erase(cut);
    path = percentDecode(rest);
    if (path.find('\0') != std::string::npos) {
        err = "path contains NUL byte";
        return false;
    }
    return true;
}

std::string workerScriptFile(const std::string& url, const std::string& path, const std::string& folder,
                             const std::string& appDir, const util::AssetMounts* mounts) {
    if (mounts && url.rfind("file://", 0) != 0 && mounts->isMountedPath(path)) {
        if (std::string file = mounts->resolve(path); !file.empty()) return file;
    }
    const std::string& from = url.rfind("bro://app/", 0) == 0 && !appDir.empty() ? appDir : folder;
    const std::filesystem::path script(std::u8string(path.begin(), path.end()));
    const std::u8string file =
        (script.is_absolute() ? script : std::filesystem::path(std::u8string(from.begin(), from.end())) / script).u8string();
    return std::string(file.begin(), file.end());
}

void WorkerInstance::start() {
    RunningThreads& running = runningThreads();
    {
        std::lock_guard<std::mutex> lock(running.mu);
        ++running.count;
    }
    const auto ended = [&running] {
        std::lock_guard<std::mutex> lock(running.mu);
        if (--running.count == 0) running.ended.notify_all();
    };
    alive_.store(true, std::memory_order_release);
    try {
        workerThread_ = std::thread([this, ended] {
            threadFunc();
            ended();
        });
    } catch (...) {
        alive_.store(false, std::memory_order_release);
        ended();
        throw;
    }
}

bool waitForWorkerThreads(double ms) {
    RunningThreads& running = runningThreads();
    std::unique_lock<std::mutex> lock(running.mu);
    return running.ended.wait_for(lock, std::chrono::duration<double, std::milli>(ms), [&] { return running.count == 0; });
}

void WorkerInstance::postToMain(std::unique_ptr<Message> msg) {
    {
        std::lock_guard<std::mutex> lock(toMainMutex_);
        if (cutOff_.load(std::memory_order_relaxed)) return;
        toMainQueue_.push_back(std::move(msg));
    }
    if (wakeMaker_) wakeMaker_();
    else util::wakeMainLoop();
}

void WorkerInstance::drainMessagesToMain() {
    const bool threadDone = !alive_.load(std::memory_order_acquire);
    std::deque<std::unique_ptr<Message>> batch;
    {
        std::lock_guard<std::mutex> lock(toMainMutex_);
        batch.swap(toMainQueue_);
    }
    struct DrainScope {
        WorkerInstance* w;
        bool done;
        ev::Persistent selfPin;
        DrainScope(WorkerInstance* inst, bool d)
            : w(inst), done(d), selfPin(inst->page().self.get()) {
            ++w->drainDepth_;
        }
        ~DrainScope() {
            if (done && !w->gcFreed_) w->unpinWrapper();
            if (--w->drainDepth_ == 0 && w->gcFreed_) retireWorker(std::unique_ptr<WorkerInstance>(w));
        }
    } drainScope(this, threadDone);
    if (batch.empty()) return;

    const auto tell = [&](Value event, const char* type, Value handler) {
        page().events.dispatch(drainScope.selfPin.get(), event, type, handler, /*scopeError=*/false,
                               [type](Value thrown) { reportHandlerError((std::string("Worker ") + type).c_str(), thrown); });
    };
    for (auto& msg : batch) {
        // (An earlier one's handler may have ended the worker.)
        if (gcFreed_ || cutOff_.load(std::memory_order_relaxed)) break;
        if (msg->isError) {
            // Nobody hears it: then it is in the log, as an uncaught error of the page is.
            if (!ev::isFunction(page().onerror.get()) && !page().events.listening("error"))
                LOG_ERROR("[bronze:worker] uncaught %s (%s:%d)", msg->errorMessage.c_str(), msg->errorFilename.c_str(),
                          msg->errorLineno);
            tell(makeWorkerErrorEvent(msg->errorMessage, msg->errorFilename, msg->errorLineno), "error",
                 page().onerror.get());
        } else {
            std::vector<ev::Persistent> ports;
            ev::CallResult data = ev::catchThrow([&] { return deserializeMessage(*msg, 0, &ports); });
            if (data.thrown) {
                LOG_ERROR("[bronze:worker] dropping a message that does not deserialize: %s",
                          thrownValueText(data.value).c_str());
                tell(makeWorkerMessageErrorEvent(), "messageerror", page().onmessageerror.get());
                continue;
            }
            ev::Persistent dataRoot(data.value);
            tell(makeWorkerMessageEvent(dataRoot, ports), "message", page().onmessage.get());
        }
    }
}

void drainWorkerMessages() {
    for (auto* w : workersMadeHere()) {
        {
            std::lock_guard<std::mutex> lock(s_workersMutex);
            if (std::find(s_activeWorkers.begin(), s_activeWorkers.end(), w) == s_activeWorkers.end()) {
                continue;
            }
        }
        w->drainMessagesToMain();
    }
}

uint64_t nextWorkerId() { return s_workerIdSeq.fetch_add(1, std::memory_order_relaxed); }

bool stopWorkers(double waitMs) {
    // The shared and service workers' first: nothing starts one again.
    closeServiceWorkers();
    requestStopOfRoleWorkers();
    {
        std::lock_guard<std::mutex> lock(s_workersMutex);
        for (WorkerInstance* w : s_activeWorkers) w->end();
    }
    return waitForWorkerThreads(waitMs);
}

void terminateAllWorkers() {
    closeServiceWorkers();
    const std::vector<WorkerInstance*> workers = workersMadeHere();
    for (auto* w : workers) w->end();
    for (auto* w : workers) {
        w->terminate();
        w->unpinWrapper();
    }
    // The shared and service workers, and those retired: the ones above have
    // retired the workers they made (endWorkersMadeHere).
    stopAllRoleWorkers();
}

void detachAllWorkersForReload() {
    for (auto* w : workersMadeHere()) w->detachFromPage();
}

void endWorkersMadeHere() {
    const std::vector<WorkerInstance*> workers = workersMadeHere();
    for (auto* w : workers) w->detachFromPage();
    std::lock_guard<std::mutex> lock(s_workersMutex);
    std::erase_if(s_activeWorkers, [&](WorkerInstance* w) { return std::find(workers.begin(), workers.end(), w) != workers.end(); });
}

void installWorkerClass(std::function<WorkerMaker()> maker) {
    g_workerClass.install("Worker", 1,
        [maker = std::move(maker)](Value, std::span<const Value> a) -> Value {
            std::string url;
            if (!a.empty() && ev::isString(a[0])) {
                url = ev::toUtf8(a[0]);
            } else if (!a.empty() && ev::isObject(a[0])) {
                Value href = ev::getProperty(a[0], "href");
                if (ev::isString(href)) url = ev::toUtf8(href);
            }
            if (url.empty()) {
                return ev::throwTypeError("new Worker(scriptURL) requires a script path or URL");
            }
            // A blob: URL (URL.createObjectURL of the script's text, as
            // pixi.js, three's DRACOLoader and Potree make their workers) or a
            // data: URL carries the script itself.
            std::string script, err, inlineSource;
            const bool inlineUrl = util::isObjectURL(url) || url.rfind("data:", 0) == 0;
            if (inlineUrl) {
                std::vector<uint8_t> bytes;
                if (!util::inlineURLBytes(url, bytes)) {
                    return ev::throwTypeError("new Worker('" + url + "'): no such object URL (revoked?)");
                }
                inlineSource.assign(bytes.begin(), bytes.end());
            } else if (!workerScriptPath(url, script, err)) {
                return ev::throwTypeError("new Worker('" + url + "'): " + err);
            }
            const WorkerMaker from = maker();
            // The script is read where the worker thread will read it: the
            // host's gate first (host_access.h).
            std::string file;
            if (!inlineUrl) {
                file = workerScriptFile(url, script, from.folder, from.appDir, from.mounts);
                requirePathAccess(file, false);
                // (A script given relative to the base stays so: it names the
                // worker's unit of an ahead-of-time build.)
                if (file != workerScriptFile({}, script, from.base, {}, nullptr)) script = file;
            }
            uint64_t wid = nextWorkerId();
            // An inline script is named as a file of the page's folder (it
            // has no path of its own), which is where its imports resolve.
            if (inlineUrl) script = "blob-worker-" + std::to_string(wid) + ".js";
            bool moduleScript = false, confined = false;
            std::string name;
            if (a.size() > 1 && ev::isObject(a[1])) {
                const Value given = ev::getProperty(a[1], "name");
                if (!ev::isUndefined(given)) name = ev::toUtf8(given);
                Value type = ev::getProperty(a[1], "type");
                moduleScript = ev::isString(type) && ev::toUtf8(type) == "module";
                confined = ev::toBool(ev::getProperty(a[1], "confined"));
            }
            auto* w = new WorkerInstance(script, from.base, from.mounts, wid, std::move(inlineSource), moduleScript,
                                         from.aotDir, from.appDir);
            w->setConfined(confined);
            w->setGpu(!confined && from.gpu);
            w->setScope(inlineUrl ? url : workerScriptUrl(file, from.appDir, url), std::move(name));
            w->setOrigin(currentWebOrigin());
            w->setGrants(currentOwnGrants());
            w->setMaker(makerThread(), threadLoopWake());
            {
                std::lock_guard<std::mutex> lock(s_workersMutex);
                s_activeWorkers.push_back(w);
            }
            w->start();
            w->pinWrapper(g_workerClass.make(w, hostWorkerDtor, ev::Finalize::Deferred));
            // A sub-document's workers end with it: stopped, terminated or
            // removed, the compartment terminates each it made that still runs
            // (found again by id, as the wrapper's sweep may have freed it).
            // (On a worker's thread this is the app's, id 0.)
            if (Compartment* owner = currentCompartment(); owner && owner->id != 0) {
                owner->teardownHooks.push_back([wid] {
                    WorkerInstance* found = nullptr;
                    {
                        std::lock_guard<std::mutex> lock(s_workersMutex);
                        for (auto* a : s_activeWorkers)
                            if (a->id() == wid) found = a;
                    }
                    if (!found) return;
                    found->end();
                    found->unpinWrapper();
                });
            }
            return w->pinnedWrapper();
        },
        [](ObjectBuilder& proto) {
            for (const char* name : {"onmessage", "onmessageerror", "onerror"}) {
                proto.accessor(name,
                    [name](Value thisVal, std::span<const Value>) -> Value {
                        auto* w = getWorker(thisVal);
                        const ev::Persistent* slot = w ? w->handler(name + 2) : nullptr;
                        return slot && ev::isFunction(slot->get()) ? slot->get() : ev::null();
                    },
                    [name](Value thisVal, std::span<const Value> a) -> Value {
                        if (auto* w = getWorker(thisVal))
                            w->handler(name + 2)->set(!a.empty() && ev::isFunction(a[0]) ? a[0] : ev::null());
                        return ev::undefined();
                    });
            }

            proto.def("addEventListener", 2, [](Value thisVal, std::span<const Value> a) -> Value {
                if (auto* w = getWorker(thisVal)) w->page().events.add(a);
                return ev::undefined();
            });

            proto.def("removeEventListener", 2, [](Value thisVal, std::span<const Value> a) -> Value {
                if (auto* w = getWorker(thisVal)) w->page().events.remove(a);
                return ev::undefined();
            });

            proto.def("dispatchEvent", 1, [](Value thisVal, std::span<const Value> a) -> Value {
                auto* w = getWorker(thisVal);
                if (!w) return ev::throwTypeError("Worker.dispatchEvent: not a Worker");
                return w->page().events.dispatchEvent(
                    thisVal, a, /*scope=*/false,
                    [w](const std::string& type) {
                        const ev::Persistent* slot = w->handler(type);
                        return slot ? slot->get() : ev::undefined();
                    },
                    [](Value thrown) { reportHandlerError("Worker event", thrown); });
            });

            proto.def("postMessage", 1, [](Value thisVal, std::span<const Value> a) -> Value {
                auto* w = getWorker(thisVal);
                if (!w) return ev::undefined();
                if (a.empty()) return ev::undefined();

                const Rooted payloadRoot(a[0]);
                std::vector<ev::Persistent> transfers = collectTransferList(a);

                auto msg = std::make_unique<Message>();
                const std::vector<Value> transferVals = currentValues(transfers);
                if (!serializeMessage(payloadRoot.get(), transferVals, *msg)) {
                    return ev::undefined();
                }
                w->postToWorker(std::move(msg));
                return ev::undefined();
            });

            proto.def("terminate", 0, [](Value thisVal, std::span<const Value>) -> Value {
                if (auto* w = getWorker(thisVal)) {
                    w->end();
                    w->unpinWrapper();
                }
                return ev::undefined();
            });
        });

    // A Worker is an EventTarget, with its own listener methods over that one's.
    const ev::GlobalValue target = ev::globalValue("EventTarget");
    if (target.found && ev::isFunction(target.value)) {
        ev::setPrototype(g_workerClass.prototype(), ev::getProperty(target.value, "prototype"));
        ev::setPrototype(g_workerClass.constructor(), ev::globalValue("EventTarget").value);
    }
}

void installWorkerGlobals(engine::Engine& engine) {
    installWorkerClass([&engine] {
        // Relative to the document that makes it: an <appview>'s worker is
        // its app's script, not one from the page's folder.
        const Compartment* comp = currentCompartment();
        const Compartment* ownerView = comp;
        while (ownerView && ownerView->kind != CompartmentKind::AppView) ownerView = ownerView->parent;
        WorkerMaker m;
        m.base = comp && !comp->basePath.empty() ? comp->basePath : engine.appFolder();
        if (m.base.empty()) m.base = ".";
        m.folder = m.base;
        m.appDir = ownerView && !ownerView->appDir.empty() ? ownerView->appDir : engine.appDir();
        m.aotDir = comp && !comp->aotDir.empty() ? comp->aotDir : engine.aotDir();
        m.mounts = &engine.assetMounts();
        m.gpu = mayDrawWithGpu();
        return m;
    });

    if (!ev::globalValue("postMessage").found) {
        ev::registerGlobal("postMessage", ev::makeFunction(
            [](Value, std::span<const Value>) { return ev::undefined(); }, 1, "postMessage"));
    }
    if (!ev::globalValue("close").found) {
        ev::registerGlobal("close", ev::makeFunction(
            [](Value, std::span<const Value>) { return ev::undefined(); }, 0, "close"));
    }
}

void installPlatformExtensions(engine::Engine& engine) {
    installImageBitmapGlobals();
    installCustomElementsGlobals();
    installWorkerGlobals(engine);
}

}  // namespace bro::bronze_host
