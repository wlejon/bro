#pragma once

#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_event_classes.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_worker_listeners.h"
#include "bronze_host/host_worker_msg.h"
#include "bronze_host/host_worker_role.h"
#include "eval/eval.h"
#include "util/asset_mounts.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace bro::engine { class AppPermissions; }

namespace bro::bronze_host {

inline Value trustedEvent(Value event) {
    if (ev::isEvent(event)) ev::setEventFlags(event, ev::EventFlag::Trusted, true);
    return event;
}

// A cancelable `error` event; `error` is what was thrown, which only the
// worker's own side has.
inline Value makeWorkerErrorEvent(const std::string& message, const std::string& filename, int lineno,
                                  Value error = ev::null()) {
    const ev::Persistent thrown(error);
    ObjectBuilder b;
    b.set("message", ev::fromUtf8(message));
    b.set("filename", ev::fromUtf8(filename));
    b.set("lineno", ev::fromDouble(lineno));
    b.set("colno", ev::fromDouble(0));
    b.set("error", thrown.get());
    b.set("cancelable", ev::fromBool(true));
    return trustedEvent(makeHostEvent("ErrorEvent", "error", b.get()));
}

inline Value makeWorkerMessageEvent(const ev::Persistent& data, const std::vector<ev::Persistent>& ports) {
    ObjectBuilder init;
    init.set("data", data.get());
    if (!ports.empty()) init.set("ports", hostArrayOf(ports.size(), [&](size_t i) -> Value { return ports[i].get(); }));
    return trustedEvent(makeHostEvent("MessageEvent", "message", init.get()));
}

// For a message that does not read back in the realm it was sent to.
inline Value makeWorkerMessageErrorEvent() {
    return trustedEvent(makeHostEvent("MessageEvent", "messageerror", ev::createObject()));
}

// `bro-headless --aot-build` builds a worker unit's module in a worker realm
// set up exactly as the worker's run sets it up (app_aot.cpp, buildAppAot):
// the thread compiles its script with this instead of running it, and ends.
struct WorkerAotBuild {
    std::string modulePath;
    std::string recordPath;
    std::string profilePath;
    bool keepCurrent = false;  // a module whose record is still current is kept
    // Out:
    bool scriptRead = false;
    bool current = false;      // kept: the module its record names
    std::string currentModule;
    bronze::eval::ModuleBuildResult result;
};

// `bro-headless --build-code-cache <dir>` compiles a worker script into the
// code cache in a worker realm set up identically to runtime, without running it.
struct WorkerCodeCacheBuild {
    std::string outDir;
    size_t buildThreads = 0;
    // Out:
    bool scriptRead = false;
    bronze::eval::CodeCacheBuildResult result;
};

// A worker's run of its ahead-of-time unit (app_aot.h, loadWorkerAotUnit):
// worker thread only.
struct WorkerAotRun {
    std::string name;
    std::string record;
    std::string profile;
    std::string harvestOut;  // this instance's harvest, renamed onto `profile` when written
    std::string appDir;      // what the rebuild is of, kept for a worker ending in the engine's teardown
    std::string aotDir;
    bool harvesting = false;
    bool isMain = false;
    const uint64_t* coldEntries = nullptr;
    uint32_t coldEntryCount = 0;
    double startMs = 0.0;
};

class WorkerInstance {
public:
    // First, as host_class.h's handle tags are.
    // `inlineSource`, when not empty, is the script's text (a blob: or data:
    // URL's); `scriptPath` then only names it. `moduleScript`: made with
    // {type: 'module'}; otherwise the script is a classic script, whose
    // top-level var and function declarations are properties of `self`.
    WorkerInstance(std::string scriptPath, std::string basePath, const util::AssetMounts* mounts, uint64_t workerId,
                   std::string inlineSource, bool moduleScript, std::string aotDir = {}, std::string appDir = {})
        : scriptPath_(std::move(scriptPath)),
          basePath_(std::move(basePath)),
          inlineSource_(std::move(inlineSource)),
          moduleScript_(moduleScript),
          ownMounts_(mounts ? *mounts : util::AssetMounts()),
          mounts_(mounts ? &ownMounts_ : nullptr),
          workerId_(workerId),
          aotDir_(std::move(aotDir)),
          appDir_(std::move(appDir)) {}

    // Waits for the thread: retireWorker is for one that may be busy.
    ~WorkerInstance() {
        terminate();
    }

    uint64_t id() const { return workerId_; }

    void start();

    // Build mode (WorkerAotBuild): set before start(); the thread builds and
    // ends by itself, and waitForExit() joins it.
    void setAotBuild(WorkerAotBuild* build) { aotBuild_ = build; }
    // Compile-only code-cache build mode (WorkerCodeCacheBuild): before start().
    void setCodeCacheBuild(WorkerCodeCacheBuild* build) { codeCacheBuild_ = build; }
    // {confined: true} (host_confine.h): set before start().
    void setConfined(bool confined) { confined_ = confined; }
    // Whether an OffscreenCanvas of its may draw with the GPU: before start().
    void setGpu(bool gpu) { gpu_ = gpu; }
    // Its global's `location` and `name` (a role has its own): before start().
    void setScope(std::string url, std::string name) {
        url_ = std::move(url);
        name_ = std::move(name);
    }
    void waitForExit() {
        if (workerThread_.joinable()) workerThread_.join();
    }

    // What it is judged by when that is not the process's grants: an
    // appview's, for a worker of its (currentOwnGrants). Before start().
    void setGrants(std::shared_ptr<engine::AppPermissions> grants) { grants_ = std::move(grants); }
    // A shared or service worker's (host_worker_role.h), and whose storage it
    // uses (host_realm_link.h): set before start().
    void setRole(std::unique_ptr<WorkerRole> role) { role_ = std::move(role); }
    void setOrigin(WebOrigin origin) { origin_ = std::move(origin); }
    // The thread that holds its Worker object (makerThread()) and what wakes
    // that thread's loop: before start().
    void setMaker(uint64_t thread, std::function<void()> wake) {
        maker_ = thread;
        wakeMaker_ = std::move(wake);
    }
    uint64_t maker() const { return maker_; }

    // Has the thread end, without waiting for it.
    void requestStop() {
        terminated_.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(compMutex_);
            if (compartment_) ev::requestCompartmentTerminate(compartment_, "Worker terminated");
        }
        std::lock_guard<std::mutex> lock(toWorkerMutex_);
        toWorkerCv_.notify_all();
    }

    // Has the thread end, and takes nothing more from it: what it has sent and
    // was not delivered goes, and so does what it sends from here on. Does not
    // wait. A thread in a native call (a model loading) ends when that comes
    // back, and until then uses this instance, which so outlives its Worker
    // object (retireWorker).
    void end() {
        std::deque<std::unique_ptr<Message>> dropped;
        {
            std::lock_guard<std::mutex> lock(toMainMutex_);
            cutOff_.store(true, std::memory_order_release);
            dropped.swap(toMainQueue_);
        }
        requestStop();
    }

    // The same, and waits for the thread.
    void terminate() {
        end();
        if (workerThread_.joinable() && std::this_thread::get_id() != workerThread_.get_id()) workerThread_.join();
        alive_.store(false, std::memory_order_release);
    }

    // The page that made it is going (a reload): the thread is ended, and its
    // handlers (the old page's closures) and the wrapper's pin go, so no reply
    // reaches code whose module is unloaded.
    void detachFromPage() {
        end();
        page().onmessage.set(ev::undefined());
        page().onerror.set(ev::undefined());
        page().onmessageerror.set(ev::undefined());
        page().events.clear();
        unpinWrapper();
    }
    // The Worker object is gone. Its thread, as for all of page().
    void dropPageSide() { page_.reset(); }

    void postToWorker(std::unique_ptr<Message> msg) {
        if (terminated_.load(std::memory_order_relaxed)) return;
        std::lock_guard<std::mutex> lock(toWorkerMutex_);
        toWorkerQueue_.push_back(std::move(msg));
        toWorkerCv_.notify_one();
    }

    void postToMain(std::unique_ptr<Message> msg);
    void drainMessagesToMain();

    bool isAlive() const { return alive_.load(std::memory_order_acquire); }

    bool isDraining() const { return drainDepth_ > 0; }
    void markGcFreed() { gcFreed_ = true; }

    void pinWrapper(Value wrapper) { page().self.set(wrapper); }
    void unpinWrapper() { page().self.set(ev::undefined()); }
    Value pinnedWrapper() { return page().self.get(); }

    // The on* attribute's slot for an event the Worker object is sent.
    ev::Persistent* handler(std::string_view type) {
        if (type == "message") return &page().onmessage;
        if (type == "messageerror") return &page().onmessageerror;
        return type == "error" ? &page().onerror : nullptr;
    }

    // The `Worker` object's side, in the realm of the page or worker that made it. Made
    // on first use, there: a role's worker, which no page has an object of,
    // is made and freed on any thread and must hold no root.
    struct PageSide {
        ev::Persistent onmessage;
        ev::Persistent onerror;
        ev::Persistent onmessageerror;
        ev::Persistent self;
        WorkerListeners events;
    };
    PageSide& page() {
        if (!page_) page_ = std::make_unique<PageSide>();
        return *page_;
    }

private:
    void threadFunc();
    static void wakeFromAtomics(void* arg);

    std::string scriptPath_;
    std::string basePath_;
    std::string inlineSource_;
    bool moduleScript_ = false;
    const util::AssetMounts ownMounts_;  // the maker's as they were: it may go first
    const util::AssetMounts* mounts_ = nullptr;
    uint64_t workerId_ = 0;
    std::string aotDir_;
    std::string appDir_;
    bool confined_ = false;
    bool gpu_ = false;
    std::string url_;
    std::string name_;
    WorkerAotBuild* aotBuild_ = nullptr;
    WorkerCodeCacheBuild* codeCacheBuild_ = nullptr;
    WorkerAotRun workerAot_;

    std::thread workerThread_;
    std::atomic<bool> alive_{false};
    std::atomic<bool> terminated_{false};
    std::atomic<bool> cutOff_{false};  // set under toMainMutex_ (end)

    std::mutex compMutex_;
    ev::Compartment* compartment_ = nullptr;

    std::mutex toWorkerMutex_;
    std::condition_variable toWorkerCv_;
    bool atomicsWake_ = false;
    std::deque<std::unique_ptr<Message>> toWorkerQueue_;

    std::mutex toMainMutex_;
    std::deque<std::unique_ptr<Message>> toMainQueue_;

    std::unique_ptr<PageSide> page_;
    std::unique_ptr<WorkerRole> role_;
    WebOrigin origin_;
    std::shared_ptr<engine::AppPermissions> grants_;
    uint64_t maker_ = 0;
    std::function<void()> wakeMaker_;
    int drainDepth_ = 0;
    bool gcFreed_ = false;
};

uint64_t nextWorkerId();

// What `new Worker` takes from the page or worker that calls it.
struct WorkerMaker {
    std::string folder;  // a relative script path is of this one
    std::string base;    // the worker's own base folder (its fs, fetch and storage)
    std::string appDir;
    std::string aotDir;
    const util::AssetMounts* mounts = nullptr;
    bool gpu = false;
};
// The `Worker` class of the current realm; `maker` is asked at each `new`.
void installWorkerClass(std::function<WorkerMaker()> maker);
// The calling worker is ending: so are those it made, and nothing of them
// reaches its realm again. Does not wait for them.
void endWorkersMadeHere();
// The last of a worker whose Worker object is gone: ended, and freed once its
// thread has (reapRoleWorkers). The thread that held the object.
void retireWorker(std::unique_ptr<WorkerInstance> worker);
// Waits until no worker's thread runs, for so long. Any thread.
bool waitForWorkerThreads(double ms);

// An exception for the calling worker's own `error` event. False on the page.
bool reportToWorkerScope(Value thrown);

// The file `path` (workerScriptPath's, of `url`) is: under a mount, in the app's
// folder for a bro://app/ URL, or relative to `folder`.
std::string workerScriptFile(const std::string& url, const std::string& path, const std::string& folder,
                             const std::string& appDir, const util::AssetMounts* mounts);

// The file a Worker or importScripts URL names: a file:// or bro://app/ URL's
// path (percent-decoded, query and fragment dropped), or a path as given.
// False, with `err`, for another scheme.
bool workerScriptPath(const std::string& url, std::string& path, std::string& err);

}  // namespace bro::bronze_host
