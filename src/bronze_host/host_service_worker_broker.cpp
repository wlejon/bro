// The registrations and their lifecycle: register, update, install, activate,
// unregister, and what of them is kept on disk. The threads, the events and
// the clients are host_service_worker_events.cpp's.

#include "bronze_host/host_service_worker_broker.h"

#include "bronze_host/host_worker_role.h"
#include "util/asset_path.h"
#include "util/json_in.h"
#include "util/json_out.h"
#include "util/storage_file.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <optional>
#include <utility>

namespace bro::bronze_host {

namespace fs = std::filesystem;

namespace {

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }

std::string textOf(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::optional<std::string> readText(const std::string& path) {
    std::ifstream in(pathOf(path), std::ios::binary);
    if (path.empty() || !in.is_open()) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string failure(const char* name, const std::string& message) {
    util::JsonOut out;
    out.beginObject();
    out.key("name").string(name);
    out.key("message").string(message);
    out.endObject();
    return out.take();
}

void writeVersion(util::JsonOut& out, const char* key, const SwVersion* v) {
    if (!v) {
        out.key(key).null();
        return;
    }
    out.key(key).beginObject();
    out.key("id").integer(static_cast<int64_t>(v->id));
    out.key("state").string(swStateName(v->state));
    out.key("scriptURL").string(v->scriptUrl);
    out.key("fetch").boolean(v->hasFetch);
    out.endObject();
}

void saveVersion(util::JsonOut& out, const char* key, const SwVersion* v) {
    if (!v) return;
    out.key(key).beginObject();
    out.key("script").string(v->scriptUrl);
    out.key("module").boolean(v->module);
    out.key("fetch").boolean(v->hasFetch);
    out.key("source").string(v->source);
    out.key("imports").beginObject();
    for (const auto& [file, text] : v->imports) out.key(file).string(text);
    out.endObject();
    out.endObject();
}

}  // namespace

const char* swStateName(SwState state) {
    switch (state) {
    case SwState::Parsed: return "parsed";
    case SwState::Installing: return "installing";
    case SwState::Installed: return "installed";
    case SwState::Activating: return "activating";
    case SwState::Activated: return "activated";
    case SwState::Redundant: return "redundant";
    }
    return "redundant";
}

ServiceWorkerBroker& ServiceWorkerBroker::instance() {
    // Never destroyed: a worker's thread may still be ending as the process does.
    static auto* broker = new ServiceWorkerBroker();
    return *broker;
}

// ---- the disk -----------------------------------------------------------------

void ServiceWorkerBroker::open(const std::string& appDir, const std::string& folder, const util::AssetMounts* mounts) {
    Guard g(*this);
    mounts_ = mounts;
    if (open_ && appDir == appDir_ && folder == folder_) return;
    registrations_.clear();
    clients_.clear();
    appDir_ = appDir;
    folder_ = folder;
    std::error_code ec;
    root_ = fs::weakly_canonical(fs::absolute(pathOf(appDir), ec), ec);
    open_ = true;
    load();
    noteActive();
}

void ServiceWorkerBroker::close() {
    Guard g(*this);
    open_ = false;
    std::vector<std::shared_ptr<SwRun>> runs;
    for (const auto& [id, run] : runs_) runs.push_back(run);
    for (const auto& run : runs) failRun(g, run);
    registrations_.clear();
    clients_.clear();
    refreshInterceptor();
    noteActive();
}

void ServiceWorkerBroker::noteActive() { active_.store(!registrations_.empty(), std::memory_order_release); }

void ServiceWorkerBroker::load() {
    std::map<std::string, std::string> kept;
    if (!util::readStorageFile(textOf(pathOf(folder_) / ".service-workers.json"), kept)) return;
    for (const auto& [scope, text] : kept) {
        util::JsonValue json;
        if (!util::parseJson(text, json) || !json.isObject()) continue;
        auto reg = std::make_shared<SwRegistration>();
        reg->id = next_++;
        reg->scope = scope;
        if (json.get("updateViaCache").isString()) reg->updateViaCache = json.get("updateViaCache").string;
        const auto read = [&](const char* key, SwState state) -> VersionPtr {
            const util::JsonValue& v = json.get(key);
            if (!v.isObject()) return nullptr;
            auto version = std::make_shared<SwVersion>();
            version->id = next_++;
            version->registration = reg->id;
            version->state = state;
            version->scriptUrl = v.get("script").string;
            version->module = v.get("module").boolean;
            version->hasFetch = v.get("fetch").boolean;
            version->source = v.get("source").string;
            for (const auto& [file, source] : v.get("imports").object) version->imports[file] = source.string;
            return version;
        };
        reg->waiting = read("waiting", SwState::Installed);
        reg->active = read("active", SwState::Activated);
        if (!reg->empty()) registrations_.push_back(std::move(reg));
    }
}

void ServiceWorkerBroker::save() {
    std::map<std::string, std::string> kept;
    for (const RegistrationPtr& reg : registrations_) {
        if (reg->unregistered || (!reg->waiting && !reg->active)) continue;
        util::JsonOut out;
        out.beginObject();
        out.key("updateViaCache").string(reg->updateViaCache);
        saveVersion(out, "waiting", reg->waiting.get());
        saveVersion(out, "active", reg->active.get());
        out.endObject();
        kept[reg->scope] = out.take();
    }
    const fs::path file = pathOf(folder_) / ".service-workers.json";
    std::error_code ec;
    if (kept.empty()) {
        fs::remove(file, ec);
        return;
    }
    fs::create_directories(file.parent_path(), ec);
    util::writeStorageFile(textOf(file), kept);
}

// ---- finding ------------------------------------------------------------------

ServiceWorkerBroker::RegistrationPtr ServiceWorkerBroker::registrationNumbered(uint64_t id) const {
    for (const RegistrationPtr& reg : registrations_)
        if (reg->id == id) return reg;
    return nullptr;
}

// The registration with the longest scope `url` starts with.
ServiceWorkerBroker::RegistrationPtr ServiceWorkerBroker::registrationFor(const std::string& url) const {
    RegistrationPtr best;
    for (const RegistrationPtr& reg : registrations_) {
        if (reg->unregistered || url.rfind(reg->scope, 0) != 0) continue;
        if (!best || reg->scope.size() > best->scope.size()) best = reg;
    }
    return best;
}

bool ServiceWorkerBroker::controls(const SwVersion& v) const {
    return std::any_of(clients_.begin(), clients_.end(),
                       [&](const auto& c) { return c->controller && c->controller->registration == v.registration; });
}

// ---- telling ------------------------------------------------------------------

std::string ServiceWorkerBroker::stateJson(const SwClient* client) const {
    util::JsonOut out;
    out.beginObject();
    out.key("serial").integer(static_cast<int64_t>(++serial_));
    if (client) {
        out.key("client").string(client->id);
        writeVersion(out, "controller", client->controller.get());
    }
    out.key("registrations").beginArray();
    for (const RegistrationPtr& reg : registrations_) {
        // One whose first script has not run is not a registration yet.
        if (!reg->installing && !reg->waiting && !reg->active) continue;
        out.beginObject();
        out.key("id").integer(static_cast<int64_t>(reg->id));
        out.key("scope").string(reg->scope);
        out.key("updateViaCache").string(reg->updateViaCache);
        out.key("unregistered").boolean(reg->unregistered);
        writeVersion(out, "installing", reg->installing.get());
        writeVersion(out, "waiting", reg->waiting.get());
        writeVersion(out, "active", reg->active.get());
        out.endObject();
    }
    out.endArray();
    out.endObject();
    return out.take();
}

void ServiceWorkerBroker::broadcast() const {
    for (const auto& client : clients_)
        postServiceWorkerNews(client->link, "state", stateJson(client.get()), client->controller != nullptr);
    if (runs_.empty()) return;
    const std::string state = stateJson(nullptr);
    for (const auto& [id, run] : runs_) {
        RealmLink link;
        link.box = run->box;
        postServiceWorkerNews(link, "state", state, false);
    }
}

void ServiceWorkerBroker::settle(const SwWaiter& waiter, bool ok, const std::string& json) const {
    if (!waiter.request) return;
    util::JsonOut out;
    out.beginObject();
    out.key("request").integer(static_cast<int64_t>(waiter.request));
    out.key("ok").boolean(ok);
    out.key("value").raw(json);
    out.key("state").raw(stateJson(clientAt(waiter.link)));
    out.endObject();
    postServiceWorkerNews(waiter.link, "settle", out.take(), true);
}

void ServiceWorkerBroker::settleRegistration(const SwWaiter& waiter, const SwRegistration& reg) const {
    settle(waiter, true, std::to_string(reg.id));
}

// ---- register, update, unregister ---------------------------------------------

void ServiceWorkerBroker::registerWorker(const SwWaiter& waiter, const std::string& scope, const std::string& scriptUrl,
                                         bool module, const std::string& updateViaCache) {
    std::optional<std::string> source = readText(util::pathForAppUrl(scriptUrl));
    Guard g(*this);
    if (!open_) return settle(waiter, false, failure("InvalidStateError", "the app is closing"));
    if (!source) return settle(waiter, false, failure("TypeError", "register: cannot read '" + scriptUrl + "'"));
    RegistrationPtr reg;
    for (const RegistrationPtr& r : registrations_)
        if (r->scope == scope) reg = r;
    if (reg && reg->incoming) {
        reg->jobs.push_back([this, waiter, scope, scriptUrl, module, updateViaCache] {
            registerWorker(waiter, scope, scriptUrl, module, updateViaCache);
        });
        return;
    }
    if (reg) {
        const bool revived = reg->unregistered;
        reg->unregistered = false;
        const SwVersion* newest = reg->newest();
        if (newest && newest->scriptUrl == scriptUrl && newest->module == module &&
            reg->updateViaCache == updateViaCache) {
            if (revived) {
                save();
                broadcast();
            }
            settleRegistration(waiter, *reg);
            return;
        }
        reg->updateViaCache = updateViaCache;
    } else {
        reg = std::make_shared<SwRegistration>();
        reg->id = next_++;
        reg->scope = scope;
        reg->updateViaCache = updateViaCache;
        registrations_.push_back(reg);
        noteActive();
    }
    beginInstall(g, reg, scriptUrl, module, std::move(*source), waiter);
}

void ServiceWorkerBroker::update(const SwWaiter& waiter, uint64_t registration) { checkUpdate(waiter, registration); }

void ServiceWorkerBroker::updateFor(const RealmLink& link) {
    uint64_t id = 0;
    {
        Guard g(*this);
        const SwClient* client = clientAt(link);
        if (client && client->controller) id = client->controller->registration;
    }
    if (id) checkUpdate({}, id);
}

void ServiceWorkerBroker::checkUpdate(const SwWaiter& waiter, uint64_t registration) {
    std::string scriptUrl, source;
    std::map<std::string, std::string> imports;
    bool module = false;
    {
        Guard g(*this);
        const RegistrationPtr reg = registrationNumbered(registration);
        if (!reg || reg->unregistered || !open_)
            return settle(waiter, false, failure("TypeError", "update: the registration is gone"));
        if (reg->incoming) {
            reg->jobs.push_back([this, waiter, registration] { checkUpdate(waiter, registration); });
            return;
        }
        const SwVersion* newest = reg->newest();
        if (!newest) return settle(waiter, false, failure("InvalidStateError", "update: no worker is installed"));
        scriptUrl = newest->scriptUrl;
        source = newest->source;
        module = newest->module;
        imports = newest->imports;
    }
    std::optional<std::string> now = readText(util::pathForAppUrl(scriptUrl));
    bool changed = now && *now != source;
    for (const auto& [file, text] : imports) {
        if (changed || !now) break;
        const std::optional<std::string> import = readText(file);
        changed = !import || *import != text;
    }
    Guard g(*this);
    const RegistrationPtr reg = registrationNumbered(registration);
    if (!reg || reg->unregistered)
        return settle(waiter, false, failure("TypeError", "update: the registration is gone"));
    if (!now) return settle(waiter, false, failure("TypeError", "update: cannot read '" + scriptUrl + "'"));
    if (!changed) return settleRegistration(waiter, *reg);
    if (reg->incoming) {
        reg->jobs.push_back([this, waiter, registration] { checkUpdate(waiter, registration); });
        return;
    }
    beginInstall(g, reg, scriptUrl, module, std::move(*now), waiter);
}

void ServiceWorkerBroker::unregister(const SwWaiter& waiter, uint64_t registration) {
    Guard g(*this);
    const RegistrationPtr reg = registrationNumbered(registration);
    if (!reg || reg->unregistered) return settle(waiter, true, "false");
    reg->unregistered = true;
    if (reg->active && controls(*reg->active)) {
        save();
        broadcast();
    } else {
        clearRegistration(g, reg);
    }
    settle(waiter, true, "true");
}

void ServiceWorkerBroker::clearRegistration(Guard& g, const RegistrationPtr& reg) {
    if (reg->incoming) settle(reg->waiter, false, failure("AbortError", "the registration was removed"));
    const VersionPtr versions[] = {reg->incoming, reg->waiting, reg->active};
    reg->incoming = reg->installing = reg->waiting = reg->active = nullptr;
    for (const auto& c : clients_)
        if (c->controller && c->controller->registration == reg->id) c->controller = nullptr;
    for (const VersionPtr& v : versions)
        if (v) retire(g, v);
    // What waited for the install to be decided finds the registration gone.
    for (auto& job : reg->jobs) g.after.push_back(std::move(job));
    reg->jobs.clear();
    std::erase(registrations_, reg);
    noteActive();
    save();
    refreshInterceptor();
    broadcast();
}

// ---- install and activate -----------------------------------------------------

void ServiceWorkerBroker::beginInstall(Guard&, const RegistrationPtr& reg, const std::string& scriptUrl, bool module,
                                       std::string source, const SwWaiter& waiter) {
    auto v = std::make_shared<SwVersion>();
    v->id = next_++;
    v->registration = reg->id;
    v->scriptUrl = scriptUrl;
    v->module = module;
    v->source = std::move(source);
    reg->incoming = v;
    reg->waiter = waiter;
    start(v);
}

void ServiceWorkerBroker::decided(Guard& g, const RegistrationPtr& reg) {
    reg->incoming = nullptr;
    reg->installing = nullptr;
    reg->waiter = {};
    for (auto& job : reg->jobs) g.after.push_back(std::move(job));
    reg->jobs.clear();
}

void ServiceWorkerBroker::scriptRan(uint64_t runId, bool ok, const std::string& error) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    if (!run) return;
    const VersionPtr v = run->version;
    if (v->state != SwState::Parsed) {
        // It ran when it was installed and does not now.
        if (!ok) {
            stopRoleWorker(run->worker);
            failRun(g, run);
        }
        return;
    }
    const RegistrationPtr reg = registrationNumbered(v->registration);
    if (!reg || reg->incoming != v) return retire(g, v);
    if (!ok) {
        settle(reg->waiter, false, failure("TypeError", "the service worker's script did not run: " + error));
        decided(g, reg);
        retire(g, v);
        if (reg->empty()) clearRegistration(g, reg);
        return;
    }
    v->state = SwState::Installing;
    reg->installing = v;
    broadcast();
    settleRegistration(reg->waiter, *reg);
    // Told after the promise, so a page that listens on what register()
    // answers hears its first worker being found.
    for (const auto& client : clients_)
        postServiceWorkerNews(client->link, "updatefound", std::to_string(reg->id), false);
    for (const auto& [id, other] : runs_) {
        RealmLink link;
        link.box = other->box;
        if (other->version->registration == reg->id)
            postServiceWorkerNews(link, "updatefound", std::to_string(reg->id), false);
    }
    SwEvent install;
    install.type = "install";
    install.done = [this, registration = reg->id, version = v->id](bool worked) {
        installed(registration, version, worked);
    };
    send(g, v, std::move(install));
}

void ServiceWorkerBroker::installed(uint64_t registration, uint64_t version, bool ok) {
    Guard g(*this);
    const RegistrationPtr reg = registrationNumbered(registration);
    if (!reg || !reg->incoming || reg->incoming->id != version) return;
    const VersionPtr v = reg->incoming;
    decided(g, reg);
    if (!ok) {
        retire(g, v);
        if (reg->empty()) clearRegistration(g, reg);
        else broadcast();
        return;
    }
    if (reg->waiting) retire(g, reg->waiting);
    reg->waiting = v;
    v->state = SwState::Installed;
    save();
    broadcast();
    tryActivate(g, reg);
}

// The waiting worker takes over once no page is controlled by the active one
// and none of its events is running, or at once when it asked to
// (skipWaiting).
void ServiceWorkerBroker::tryActivate(Guard& g, const RegistrationPtr& reg) {
    const VersionPtr v = reg->waiting;
    const VersionPtr old = reg->active;
    if (!v || reg->unregistered) return;
    if (old && !v->skipWaiting) {
        if (controls(*old)) return;
        if (old->run && !old->run->events.empty()) return;
    }
    reg->active = v;
    reg->waiting = nullptr;
    v->state = SwState::Activating;
    for (const auto& c : clients_)
        if (c->controller && c->controller->registration == reg->id) c->controller = v;
    if (old) retire(g, old);
    save();
    refreshInterceptor();
    broadcast();
    SwEvent activate;
    activate.type = "activate";
    activate.done = [this, registration = reg->id, version = v->id](bool) { activated(registration, version); };
    send(g, v, std::move(activate));
}

void ServiceWorkerBroker::activated(uint64_t registration, uint64_t version) {
    Guard g(*this);
    const RegistrationPtr reg = registrationNumbered(registration);
    if (!reg || !reg->active || reg->active->id != version) return;
    const VersionPtr v = reg->active;
    v->state = SwState::Activated;
    broadcast();
    std::vector<SwEvent> held;
    held.swap(v->whenActive);
    for (SwEvent& e : held) send(g, v, std::move(e));
    tryActivate(g, reg);
}

void ServiceWorkerBroker::retire(Guard& g, const VersionPtr& v) {
    v->state = SwState::Redundant;
    std::vector<SwEvent> held;
    held.swap(v->whenActive);
    for (SwEvent& e : held) send(g, v, std::move(e));
    const std::shared_ptr<SwRun> run = v->run;
    if (!run) return;
    run->retired = true;
    if (!run->events.empty()) return;  // eventDone ends it
    stopRoleWorker(run->worker);
    failRun(g, run);
}

void ServiceWorkerBroker::skipWaiting(uint64_t runId) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    if (!run) return;
    run->version->skipWaiting = true;
    if (const RegistrationPtr reg = registrationNumbered(run->version->registration); reg && reg->waiting == run->version)
        tryActivate(g, reg);
}

}  // namespace bro::bronze_host
