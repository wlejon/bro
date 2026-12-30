#include "bronze_host/host_realm_link.h"

#include "bronze_host/host_broadcast_channel.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_cookies.h"
#include "bronze_host/host_extensions.h"
#include "bronze_host/host_message_ports.h"
#include "bronze_host/host_permission_status.h"
#include "bronze_host/host_presence.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_service_worker.h"
#include "bronze_host/host_shared_worker.h"
#include "bronze_host/host_web_globals.h"
#include "bronze_host/host_web_locks.h"
#include "engine/app_manifest.h"
#include "engine/app_runtime.h"
#include "engine/engine.h"
#include "util/log.h"

#include "api/api.h"  // brokit::api::setIndexedDBWaker

#include <atomic>
#include <filesystem>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::bronze_host {

// ---- Mailbox ----------------------------------------------------------------

void Mailbox::post(Task task) {
    std::function<void()> wake;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (closed_) return;
        tasks_.push_back(std::move(task));
        wake = wake_;
    }
    if (wake) wake();
}

void Mailbox::adopt(std::function<void()> wake) {
    std::lock_guard<std::mutex> lock(mu_);
    wake_ = std::move(wake);
}

bool Mailbox::drain() {
    std::deque<Task> batch;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (tasks_.empty()) return false;
        batch.swap(tasks_);
    }
    for (Task& task : batch) {
        task();
        if (ev::microtasksPending()) ev::drainMicrotasks();
    }
    return true;
}

void Mailbox::close() {
    std::deque<Task> dropped;  // destroyed outside the lock
    std::lock_guard<std::mutex> lock(mu_);
    closed_ = true;
    wake_ = nullptr;
    dropped.swap(tasks_);
}

namespace {

thread_local std::shared_ptr<Mailbox> t_mailbox;
thread_local const std::atomic<bool>* t_cutOff = nullptr;
std::atomic<uint64_t> g_pageEpoch{1};

struct HookTable {
    std::unordered_map<uint64_t, std::unordered_map<std::string, std::unique_ptr<ev::Persistent>>> byCompartment;
};

// Never destroyed by the thread's exit, which comes after its heap has gone:
// dropRealmHooks empties it while the realm still stands.
HookTable& hookTable() {
    thread_local auto* table = new HookTable();
    return *table;
}

ev::Persistent* findHook(const std::string& name) {
    HookTable& table = hookTable();
    const auto realm = table.byCompartment.find(currentCompartmentId());
    if (realm == table.byCompartment.end()) return nullptr;
    const auto it = realm->second.find(name);
    return it == realm->second.end() ? nullptr : it->second.get();
}

thread_local WebOrigin t_origin;
thread_local bool t_originSet = false;

std::string foldered(const std::string& text) {
    uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : text) h = (h ^ c) * 1099511628211ull;
    static const char* kHex = "0123456789abcdef";
    std::string out;
    for (int shift = 60; shift >= 0; shift -= 4) out.push_back(kHex[(h >> shift) & 15]);
    return out;
}

}  // namespace

std::shared_ptr<Mailbox> threadMailbox() {
    if (!t_mailbox) {
        t_mailbox = std::make_shared<Mailbox>();
        t_mailbox->adopt(threadLoopWake());
    }
    return t_mailbox;
}

void adoptThreadMailbox(std::shared_ptr<Mailbox> box) {
    t_mailbox = std::move(box);
    if (t_mailbox) t_mailbox->adopt(threadLoopWake());
}

void closeThreadMailbox() {
    if (t_mailbox) {
        t_mailbox->close();
        t_mailbox.reset();
    }
}

bool drainThreadMailbox() {
    const std::shared_ptr<Mailbox> box = t_mailbox;
    return box && box->drain();
}

// ---- RealmLink --------------------------------------------------------------

RealmLink realmLinkOfCompartment(uint64_t compartment) {
    RealmLink link;
    link.box = threadMailbox();
    link.page = onPageRealmThread();
    link.compartment = link.page ? compartment : 0;
    link.epoch = link.page ? g_pageEpoch.load(std::memory_order_acquire) : 0;
    return link;
}

void setThreadCutOff(const std::atomic<bool>* cutOff) { t_cutOff = cutOff; }

RealmLink currentRealmLink() { return realmLinkOfCompartment(currentCompartmentId()); }

void postToRealm(const RealmLink& link, std::function<void()> body) {
    if (!link.box || (t_cutOff && t_cutOff->load(std::memory_order_acquire))) return;
    if (!link.page) {
        link.box->post(std::move(body));
        return;
    }
    link.box->post([id = link.compartment, epoch = link.epoch, body = std::move(body)] {
        if (epoch != g_pageEpoch.load(std::memory_order_acquire)) return;
        Compartment* c = compartmentById(id);
        if (c && !c->dying) runEntry(c, EntryKind::Async, body);
    });
}

void wakeNextIndexedDB() {
    brokit::api::setIndexedDBWaker([link = currentRealmLink()](std::function<void()> pump) {
        postToRealm(link, std::move(pump));
    });
}

// ---- hooks ------------------------------------------------------------------

void setRealmHook(const std::string& name, Value fn) {
    auto& realm = hookTable().byCompartment[currentCompartmentId()];
    if (!ev::isFunction(fn)) {
        realm.erase(name);
        return;
    }
    realm[name] = std::make_unique<ev::Persistent>(fn);
}

bool hasRealmHook(const std::string& name) { return findHook(name) != nullptr; }

bool callRealmHook(const std::string& name, std::span<const Value> args) {
    const ev::Persistent* hook = findHook(name);
    if (!hook) return false;
    const ev::Persistent fn(hook->get());  // the call may drop the hook
    const ev::CallResult r = ev::call(fn.get(), ev::undefined(), args);
    if (r.thrown) {
        if (onPageRealmThread()) reportBronzeError(name.c_str(), r.value);
        else LOG_ERROR("[bronze:%s] uncaught %s", name.c_str(), thrownValueText(r.value).c_str());
    }
    return true;
}

void dropRealmHooks(uint64_t compartment) { hookTable().byCompartment.erase(compartment); }

// ---- WebOrigin --------------------------------------------------------------

void setThreadWebOrigin(WebOrigin origin) {
    t_origin = std::move(origin);
    t_originSet = true;
}

WebOrigin currentWebOrigin() {
    if (t_originSet) return t_origin;
    WebOrigin origin;
    engine::Engine* eng = hostEngine();
    origin.appDir = eng ? eng->appDir() : std::string();
    const Compartment* c = currentCompartment();
    while (c->parent && c->kind != CompartmentKind::AppView && c->storageFolder.empty()) c = c->parent;
    if (c->kind != CompartmentKind::AppView) {
        origin.folder = !c->storageFolder.empty()
                            ? c->storageFolder
                            : hostStorageFolder(origin.appDir.empty() ? std::string(".") : origin.appDir);
        return origin;
    }
    // An appview is an app of its own: use its dedicated storageFolder directly
    // so main-thread IndexedDB and its Workers/SharedWorkers share one folder.
    origin.appDir = c->appDir;
    if (!c->storageFolder.empty()) {
        origin.folder = c->storageFolder;
        return origin;
    }
    const engine::AppRuntimeInfo& app = compartmentApp();
    if (engine::scratchProfileHome().empty() && !app.manifest.id.empty() && !app.dirs.data.empty()) {
        origin.folder = app.dirs.data;
    } else {
        const std::string host = hostStorageFolder(eng && !eng->appDir().empty() ? eng->appDir() : std::string("."));
        origin.folder = host + "/.appview-" + foldered(c->appDir);
    }
    return origin;
}

void endRealmSharing() {
    const RealmLink link = currentRealmLink();
    closeRealmPorts(link.compartment);
    releaseRealmLocks(link);
    releaseSharedWorkers(link);
    endServiceWorkerClient(link);
    closeRealmBroadcasts(link);
    forgetRealmCookies(link);
    forgetRealmPermissionStatuses(link);
    releaseRealmWakeLocks(link);
}

void endPageSharing() {
    endRealmSharing();
    std::vector<std::string> names;
    if (const auto realm = hookTable().byCompartment.find(currentCompartmentId());
        realm != hookTable().byCompartment.end())
        for (const auto& [name, fn] : realm->second) names.push_back(name);
    for (const std::string& name : names) {
        const ev::Persistent word(ev::fromUtf8("reset"));
        const Value args[1] = {word.get()};
        callRealmHook(name, args);
    }
    g_pageEpoch.fetch_add(1, std::memory_order_acq_rel);
}

}  // namespace bro::bronze_host
