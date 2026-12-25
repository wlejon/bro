#pragma once

// The service worker state of one app, shared by its documents, its workers,
// the loaders and the service workers themselves. Everything is under one
// mutex; nothing of a JS heap is touched under it. What must be told goes to
// the realm concerned through its mailbox (host_realm_link.h).

#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_worker_msg.h"
#include "util/resource_interceptor.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace bro::util {
class AssetMounts;
class JsonOut;
struct JsonValue;
}

namespace bro::bronze_host {

class WorkerRole;

// Parsed: started for the first time, its script not run yet.
enum class SwState : uint8_t { Parsed, Installing, Installed, Activating, Activated, Redundant };

// A FetchEvent's outcome. Network: respondWith was not called, or the worker
// ended before it answered, and the load goes on without it.
struct SwReply {
    enum class Kind : uint8_t { Network, Response, Error };
    Kind kind = Kind::Network;
    std::string head;  // JSON {status, statusText, headers, url}; an Error's message
    std::shared_ptr<const std::string> body;
};

struct SwEvent {
    std::string type;  // install, activate, fetch, message
    std::string info;  // JSON: a fetch's request, a message's source
    std::string client;  // the id of the client a fetch is of
    std::shared_ptr<const std::string> body;     // a fetch's request body
    std::shared_ptr<Message> message;            // a message's data and ports
    std::function<void(SwReply)> reply;          // fetch; called once
    std::function<void(bool ok)> done;           // its waitUntil promises have settled
};

struct SwRun;

struct SwVersion {
    uint64_t id = 0;
    uint64_t registration = 0;
    SwState state = SwState::Parsed;
    std::string scriptUrl;
    bool module = false;
    std::string source;
    std::map<std::string, std::string> imports;  // file -> its text
    bool hasFetch = false;  // it has listened for `fetch`
    bool skipWaiting = false;
    std::shared_ptr<SwRun> run;  // while its thread is up
    std::vector<SwEvent> whenActive;
};

// One life of a version's thread.
struct SwRun {
    struct InFlight {
        std::function<void(SwReply)> reply;
        std::function<void(bool)> done;
        double startedMs = 0;
    };
    uint64_t id = 0;
    uint64_t worker = 0;  // host_worker_role.h's name for it
    std::shared_ptr<SwVersion> version;
    std::shared_ptr<Mailbox> box;
    std::map<uint64_t, InFlight> events;
    double lastUsedMs = 0;
    bool retired = false;  // ends once `events` is empty
};

struct SwWaiter {
    RealmLink link;
    uint64_t request = 0;  // 0: nobody waits
};

struct SwRegistration {
    uint64_t id = 0;
    std::string scope;
    std::string updateViaCache = "imports";
    std::shared_ptr<SwVersion> incoming;  // Parsed or Installing
    std::shared_ptr<SwVersion> installing, waiting, active;
    SwWaiter waiter;  // for `incoming`
    std::vector<std::function<void()>> jobs;  // held until `incoming` is decided
    bool unregistered = false;  // goes when its last client does

    SwVersion* newest() const {
        return incoming ? incoming.get() : waiting ? waiting.get() : active.get();
    }
    bool empty() const { return !incoming && !waiting && !active; }
};

struct SwClient {
    std::string id;
    std::string url;
    std::string type;       // window, worker
    std::string frameType;  // top-level, nested, auxiliary, none
    RealmLink link;
    std::shared_ptr<SwVersion> controller;
    bool visible = true;
    bool focused = false;
};

class ServiceWorkerBroker {
public:
    static ServiceWorkerBroker& instance();

    // Reads what the app registered, once per app folder.
    void open(const std::string& appDir, const std::string& folder, const util::AssetMounts* mounts);
    void close();
    // Whether the app has any registration: one atomic read.
    bool active() const { return active_.load(std::memory_order_acquire); }

    // ---- clients. Of a realm that is one already, these change it.
    void addClient(const RealmLink& link, const std::string& url, const std::string& type,
                   const std::string& frameType);
    void setClientState(const RealmLink& link, const std::string& url, bool visible, bool focused);
    void endClient(const RealmLink& link);
    bool controlled(const RealmLink& link);
    // {client, controller, registrations}, as js/service_worker.js reads it.
    std::string snapshot(const RealmLink& link);

    // ---- a page's calls. Each settles `waiter` at the realm's hook.
    void registerWorker(const SwWaiter& waiter, const std::string& scope, const std::string& scriptUrl, bool module,
                        const std::string& updateViaCache);
    void update(const SwWaiter& waiter, uint64_t registration);
    void unregister(const SwWaiter& waiter, uint64_t registration);
    // As a page loads: is its worker's script still the one installed?
    void updateFor(const RealmLink& link);
    void postMessage(uint64_t version, const RealmLink& from, std::shared_ptr<Message> message);
    // A request of the realm, to the worker that controls it. False when none
    // does, or it listens for no fetch.
    bool fetch(const RealmLink& link, SwEvent event);
    // The same for the app's own page, asked by its loaders from any thread.
    bool fetchForPage(SwEvent event);

    // ---- a service worker's own calls, by its run.
    void scriptRan(uint64_t run, bool ok, const std::string& error);
    void setHasFetch(uint64_t run);
    void eventReply(uint64_t run, uint64_t event, SwReply reply);
    void eventDone(uint64_t run, uint64_t event, bool ok);
    void skipWaiting(uint64_t run);
    void claim(uint64_t run, const SwWaiter& waiter);
    std::string clientsOf(uint64_t run, bool includeUncontrolled, const std::string& type);
    void messageClient(uint64_t run, const std::string& client, std::shared_ptr<Message> message);
    // Asks a window to do something (focus, navigate) or, with no client
    // named, the app's own (open). False when there is no such window.
    bool askWindow(const std::string& client, const std::string& what, const std::string& url);
    std::string stateOf(uint64_t run);
    bool idle(uint64_t run);
    void ended(uint64_t run);
    bool importedText(uint64_t run, const std::string& file, std::string& text);
    void imported(uint64_t run, const std::string& file, const std::string& text);

    // Once a frame.
    void frame();
    // bro://app/ and the path of a file in the app's folder, "" for another.
    std::string urlOfFile(const std::string& path) const;

private:
    // Holds the mutex; what was put off with `after` runs once it is let go.
    struct Guard {
        explicit Guard(ServiceWorkerBroker& b) : lock(b.mu_) {}
        ~Guard() {
            lock.unlock();
            for (const std::function<void()>& f : after) f();
        }
        std::unique_lock<std::mutex> lock;
        std::vector<std::function<void()>> after;
    };
    using RegistrationPtr = std::shared_ptr<SwRegistration>;
    using VersionPtr = std::shared_ptr<SwVersion>;

    RegistrationPtr registrationNumbered(uint64_t id) const;
    RegistrationPtr registrationFor(const std::string& url) const;
    SwClient* clientAt(const RealmLink& link) const;
    const SwClient* pageClient() const;
    std::shared_ptr<SwRun> runNumbered(uint64_t id) const;
    bool controls(const SwVersion& v) const;
    bool fetchFor(Guard& g, const SwClient* client, SwEvent event);
    // A client of `registration` has gone, or is another's now.
    void lostClient(Guard& g, uint64_t registration);

    void beginInstall(Guard& g, const RegistrationPtr& reg, const std::string& scriptUrl, bool module,
                      std::string source, const SwWaiter& waiter);
    void decided(Guard& g, const RegistrationPtr& reg);  // `incoming` is
    void installed(uint64_t registration, uint64_t version, bool ok);
    void tryActivate(Guard& g, const RegistrationPtr& reg);
    void activated(uint64_t registration, uint64_t version);
    void retire(Guard& g, const VersionPtr& v);
    void clearRegistration(Guard& g, const RegistrationPtr& reg);
    void checkUpdate(const SwWaiter& waiter, uint64_t registration);

    void start(const VersionPtr& v);
    void send(Guard& g, const VersionPtr& v, SwEvent event);
    void failRun(Guard& g, const std::shared_ptr<SwRun>& run);

    void settle(const SwWaiter& waiter, bool ok, const std::string& json) const;
    void settleRegistration(const SwWaiter& waiter, const SwRegistration& reg) const;
    void broadcast() const;
    std::string stateJson(const SwClient* client) const;
    void refreshInterceptor();
    void noteActive();
    void save();
    void load();

    mutable std::mutex mu_;
    std::atomic<bool> active_{false};
    std::atomic<size_t> runCount_{0};
    std::string appDir_, folder_;
    std::filesystem::path root_;
    const util::AssetMounts* mounts_ = nullptr;
    bool open_ = false;
    uint64_t next_ = 1;
    mutable uint64_t serial_ = 0;  // of the states sent, so a reader keeps the newest
    double lastFrameMs_ = 0;
    std::vector<RegistrationPtr> registrations_;
    std::vector<std::unique_ptr<SwClient>> clients_;
    std::map<uint64_t, std::shared_ptr<SwRun>> runs_;
};

const char* swStateName(SwState state);

// The role a version's thread runs under (host_service_worker_scope.cpp).
struct SwRoleSetup {
    uint64_t run = 0;
    std::string scriptUrl;
    std::shared_ptr<Mailbox> box;
    WebOrigin origin;
};
std::unique_ptr<WorkerRole> makeServiceWorkerRole(SwRoleSetup setup);
// Calls the realm's hook with (what, json), giving a page's realm its module
// first when `needed`.
void postServiceWorkerNews(const RealmLink& link, const char* what, std::string json, bool needed);
// The same for a message: (`message`, json, data, ports).
void postServiceWorkerMessage(const RealmLink& link, std::string json, std::shared_ptr<Message> message);
// What a loader is given as resource_interceptor.h's function.
std::optional<util::InterceptedResource> interceptPageLoad(const std::string& pathOrUrl, util::ResourceKind kind);
// Hands an event to js/service_worker_scope.js, on the worker's thread.
void deliverServiceEvent(uint64_t id, const SwEvent& event);
// The calling thread is a service worker's: its loads are never intercepted.
bool onServiceWorkerThread();

// The hook both modules leave for C++ (setRealmHook).
inline constexpr const char* kServiceWorkerHook = "service worker";

}  // namespace bro::bronze_host
