// The broker's running side (host_service_worker_broker.h): the threads, the
// events in flight, and the clients.

#include "bronze_host/host_service_worker_broker.h"

#include "bronze_host/host_worker_role.h"
#include "util/asset_path.h"
#include "util/json_out.h"
#include "util/log.h"

#include <algorithm>
#include <chrono>
#include <random>
#include <string_view>
#include <utility>

namespace bro::bronze_host {

namespace fs = std::filesystem;

namespace {

constexpr double kIdleMs = 30'000;      // with no event, a worker ends
constexpr double kEventMs = 300'000;    // an event that has not settled by then ends it

double nowMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string newClientId() {
    static std::mt19937_64 random{std::random_device{}()};  // under the broker's mutex
    static const char* kHex = "0123456789abcdef";
    std::string id;
    uint64_t bits[2] = {random(), random()};
    for (int i = 0; i < 32; ++i) {
        if (i == 8 || i == 12 || i == 16 || i == 20) id += '-';
        id += kHex[(bits[i / 16] >> ((i % 16) * 4)) & 15];
    }
    return id;
}

void writeClient(util::JsonOut& out, const SwClient& c) {
    out.beginObject();
    out.key("id").string(c.id);
    out.key("url").string(c.url);
    out.key("type").string(c.type);
    out.key("frameType").string(c.frameType);
    out.key("visible").boolean(c.visible);
    out.key("focused").boolean(c.focused);
    out.endObject();
}

}  // namespace

// ---- threads and events -------------------------------------------------------

std::shared_ptr<SwRun> ServiceWorkerBroker::runNumbered(uint64_t id) const {
    const auto it = runs_.find(id);
    return it == runs_.end() ? nullptr : it->second;
}

void ServiceWorkerBroker::start(const VersionPtr& v) {
    auto run = std::make_shared<SwRun>();
    run->id = next_++;
    run->version = v;
    run->box = std::make_shared<Mailbox>();
    run->lastUsedMs = nowMs();
    v->run = run;
    runs_[run->id] = run;
    runCount_.store(runs_.size(), std::memory_order_release);

    SwRoleSetup setup;
    setup.run = run->id;
    setup.scriptUrl = v->scriptUrl;
    setup.box = run->box;
    setup.origin.appDir = appDir_;
    setup.origin.folder = folder_;
    RoleWorkerScript script;
    script.path = util::pathForAppUrl(v->scriptUrl);
    script.source = v->source;
    script.baseFolder = appDir_;
    script.appDir = appDir_;
    script.mounts = mounts_;
    script.module = v->module;
    run->worker = startRoleWorker(std::move(script), makeServiceWorkerRole(std::move(setup)));
}

void ServiceWorkerBroker::send(Guard& g, const VersionPtr& v, SwEvent event) {
    if (v->state == SwState::Redundant || !open_) {
        if (event.reply) g.after.push_back([reply = std::move(event.reply)] { reply({}); });
        if (event.done) g.after.push_back([done = std::move(event.done)] { done(false); });
        return;
    }
    if (event.type == "fetch" && v->state != SwState::Activated) {
        v->whenActive.push_back(std::move(event));
        return;
    }
    if (!v->run) start(v);
    const std::shared_ptr<SwRun> run = v->run;
    const uint64_t id = next_++;
    SwRun::InFlight& flight = run->events[id];
    flight.reply = std::move(event.reply);
    flight.done = std::move(event.done);
    flight.startedMs = run->lastUsedMs = nowMs();
    event.reply = nullptr;
    event.done = nullptr;
    run->box->post([id, event = std::move(event)] { deliverServiceEvent(id, event); });
}

void ServiceWorkerBroker::failRun(Guard& g, const std::shared_ptr<SwRun>& run) {
    if (runs_.erase(run->id) == 0) return;
    runCount_.store(runs_.size(), std::memory_order_release);
    if (run->version->run == run) run->version->run = nullptr;
    run->box->close();
    for (auto& [id, flight] : run->events) {
        if (flight.reply) g.after.push_back([reply = std::move(flight.reply)] { reply({}); });
        if (flight.done) g.after.push_back([done = std::move(flight.done)] { done(false); });
    }
    run->events.clear();
}

void ServiceWorkerBroker::eventReply(uint64_t runId, uint64_t event, SwReply reply) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    if (!run) return;
    const auto it = run->events.find(event);
    if (it == run->events.end() || !it->second.reply) return;
    g.after.push_back([answer = std::move(it->second.reply), reply = std::move(reply)] { answer(reply); });
    it->second.reply = nullptr;
}

void ServiceWorkerBroker::eventDone(uint64_t runId, uint64_t event, bool ok) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    if (!run) return;
    const auto it = run->events.find(event);
    if (it == run->events.end()) return;
    SwRun::InFlight flight = std::move(it->second);
    run->events.erase(it);
    run->lastUsedMs = nowMs();
    if (flight.reply) g.after.push_back([reply = std::move(flight.reply)] { reply({}); });
    if (flight.done) g.after.push_back([done = std::move(flight.done), ok] { done(ok); });
    if (!run->events.empty()) return;
    if (run->retired) {
        stopRoleWorker(run->worker);
        failRun(g, run);
        return;
    }
    // A waiting worker may have been held up by this event alone.
    if (const RegistrationPtr reg = registrationNumbered(run->version->registration);
        reg && reg->waiting && reg->active == run->version && run->version->state == SwState::Activated) {
        tryActivate(g, reg);
    }
}

bool ServiceWorkerBroker::idle(uint64_t runId) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    if (!run) return true;
    if (!run->events.empty() || run->version->state == SwState::Parsed) return false;
    if (!run->retired && nowMs() - run->lastUsedMs < kIdleMs) return false;
    failRun(g, run);
    return true;
}

void ServiceWorkerBroker::ended(uint64_t runId) {
    // One that ends before its script has run fails the install it was for.
    scriptRan(runId, false, "the worker ended");
    Guard g(*this);
    if (const std::shared_ptr<SwRun> run = runNumbered(runId)) failRun(g, run);
}

void ServiceWorkerBroker::frame() {
    if (runCount_.load(std::memory_order_acquire) == 0) return;
    std::vector<uint64_t> stuck;
    {
        Guard g(*this);
        const double now = nowMs();
        if (now - lastFrameMs_ < 1000) return;
        lastFrameMs_ = now;
        for (const auto& [id, run] : runs_) {
            const bool held = std::any_of(run->events.begin(), run->events.end(),
                                          [now](const auto& e) { return now - e.second.startedMs > kEventMs; });
            const bool starting = run->version->state == SwState::Parsed && now - run->lastUsedMs > kEventMs;
            if (!held && !starting) continue;
            LOG_ERROR("[bronze:service worker] %s has held an event for %.0f s and is ended",
                      run->version->scriptUrl.c_str(), kEventMs / 1000);
            stopRoleWorker(run->worker);
            stuck.push_back(id);
        }
    }
    for (const uint64_t id : stuck) ended(id);
}

void ServiceWorkerBroker::setHasFetch(uint64_t runId) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    if (!run || run->version->hasFetch) return;
    run->version->hasFetch = true;
    refreshInterceptor();
}

bool ServiceWorkerBroker::importedText(uint64_t runId, const std::string& file, std::string& text) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    if (!run) return false;
    const auto it = run->version->imports.find(file);
    if (it == run->version->imports.end()) return false;
    text = it->second;
    return true;
}

void ServiceWorkerBroker::imported(uint64_t runId, const std::string& file, const std::string& text) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    if (run && (run->version->state == SwState::Parsed || run->version->state == SwState::Installing))
        run->version->imports[file] = text;
}

std::string ServiceWorkerBroker::stateOf(uint64_t runId) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    util::JsonOut out;
    out.beginObject();
    out.key("registration").integer(run ? static_cast<int64_t>(run->version->registration) : 0);
    out.key("version").integer(run ? static_cast<int64_t>(run->version->id) : 0);
    out.key("scope");
    const RegistrationPtr reg = run ? registrationNumbered(run->version->registration) : nullptr;
    out.string(reg ? reg->scope : std::string());
    out.key("state").string(run ? swStateName(run->version->state) : "redundant");
    out.key("all").raw(stateJson(nullptr));
    out.endObject();
    return out.take();
}

// ---- clients ------------------------------------------------------------------

SwClient* ServiceWorkerBroker::clientAt(const RealmLink& link) const {
    for (const auto& c : clients_)
        if (c->link.sameRealm(link)) return c.get();
    return nullptr;
}

const SwClient* ServiceWorkerBroker::pageClient() const {
    for (const auto& c : clients_)
        if (c->frameType == "top-level") return c.get();
    return nullptr;
}

void ServiceWorkerBroker::addClient(const RealmLink& link, const std::string& url, const std::string& type,
                                    const std::string& frameType) {
    Guard g(*this);
    if (!open_) return;
    if (SwClient* known = clientAt(link)) {
        known->url = url;
        return;
    }
    auto client = std::make_unique<SwClient>();
    client->id = newClientId();
    client->url = url;
    client->type = type;
    client->frameType = frameType;
    client->link = link;
    const RegistrationPtr reg = registrationFor(url);
    if (reg) {
        // One left waiting takes over before the first page it will control.
        if (reg->waiting && (!reg->active || !controls(*reg->active))) tryActivate(g, reg);
        client->controller = reg->active;
    }
    clients_.push_back(std::move(client));
    refreshInterceptor();
}

void ServiceWorkerBroker::setClientState(const RealmLink& link, const std::string& url, bool visible, bool focused) {
    Guard g(*this);
    SwClient* c = clientAt(link);
    if (!c) return;
    c->url = url;
    c->visible = visible;
    c->focused = focused;
}

void ServiceWorkerBroker::endClient(const RealmLink& link) {
    if (!active()) return;
    Guard g(*this);
    const SwClient* c = clientAt(link);
    if (!c) return;
    const uint64_t registration = c->controller ? c->controller->registration : 0;
    std::erase_if(clients_, [&](const auto& p) { return p->link.sameRealm(link); });
    refreshInterceptor();
    lostClient(g, registration);
}

void ServiceWorkerBroker::lostClient(Guard& g, uint64_t registration) {
    const RegistrationPtr reg = registrationNumbered(registration);
    if (!reg || (reg->active && controls(*reg->active))) return;
    if (reg->unregistered) clearRegistration(g, reg);
    else tryActivate(g, reg);
}

bool ServiceWorkerBroker::controlled(const RealmLink& link) {
    Guard g(*this);
    const SwClient* c = clientAt(link);
    return c && c->controller;
}

std::string ServiceWorkerBroker::snapshot(const RealmLink& link) {
    Guard g(*this);
    return stateJson(clientAt(link));
}

void ServiceWorkerBroker::claim(uint64_t runId, const SwWaiter& waiter) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    if (!run) return;
    const VersionPtr v = run->version;
    const RegistrationPtr mine = registrationNumbered(v->registration);
    if (!mine || mine->active != v) {
        return settle(waiter, false,
                      R"({"name":"InvalidStateError","message":"clients.claim: this worker is not the active one"})");
    }
    std::vector<uint64_t> lost;
    for (const auto& c : clients_) {
        if (c->controller == v || registrationFor(c->url) != mine) continue;
        if (c->controller) lost.push_back(c->controller->registration);
        c->controller = v;
    }
    refreshInterceptor();
    broadcast();
    for (const uint64_t id : lost) lostClient(g, id);
    settle(waiter, true, "null");
}

std::string ServiceWorkerBroker::clientsOf(uint64_t runId, bool includeUncontrolled, const std::string& type) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    util::JsonOut out;
    out.beginArray();
    for (const auto& c : clients_) {
        if (!run || (type != "all" && c->type != type)) continue;
        if (!includeUncontrolled && c->controller != run->version) continue;
        writeClient(out, *c);
    }
    out.endArray();
    return out.take();
}

bool ServiceWorkerBroker::askWindow(const std::string& client, const std::string& what, const std::string& url) {
    Guard g(*this);
    const SwClient* to = client.empty() ? pageClient() : nullptr;
    for (const auto& c : clients_)
        if (!client.empty() && c->id == client && c->type == "window") to = c.get();
    if (!to) return false;
    util::JsonOut out;
    out.beginObject();
    out.key("what").string(what);
    out.key("url").string(url);
    out.endObject();
    postServiceWorkerNews(to->link, "ask", out.take(), true);
    return true;
}

// ---- messages and fetches -----------------------------------------------------

void ServiceWorkerBroker::postMessage(uint64_t version, const RealmLink& from, std::shared_ptr<Message> message) {
    Guard g(*this);
    VersionPtr to;
    for (const RegistrationPtr& reg : registrations_)
        for (const VersionPtr& v : {reg->incoming, reg->waiting, reg->active})
            if (v && v->id == version) to = v;
    if (!to) return;
    SwEvent event;
    event.type = "message";
    event.message = std::move(message);
    util::JsonOut out;
    if (const SwClient* c = clientAt(from)) writeClient(out, *c);
    else out.null();
    event.info = out.take();
    send(g, to, std::move(event));
}

void ServiceWorkerBroker::messageClient(uint64_t runId, const std::string& client, std::shared_ptr<Message> message) {
    Guard g(*this);
    const std::shared_ptr<SwRun> run = runNumbered(runId);
    if (!run) return;
    for (const auto& c : clients_) {
        if (c->id != client) continue;
        util::JsonOut out;
        out.beginObject();
        out.key("version").integer(static_cast<int64_t>(run->version->id));
        out.key("state").raw(stateJson(c.get()));
        out.endObject();
        postServiceWorkerMessage(c->link, out.take(), std::move(message));
        return;
    }
}

bool ServiceWorkerBroker::fetchFor(Guard& g, const SwClient* client, SwEvent event) {
    if (!client || !client->controller || !client->controller->hasFetch) return false;
    event.type = "fetch";
    event.client = client->id;
    send(g, client->controller, std::move(event));
    return true;
}

bool ServiceWorkerBroker::fetch(const RealmLink& link, SwEvent event) {
    Guard g(*this);
    return fetchFor(g, clientAt(link), std::move(event));
}

bool ServiceWorkerBroker::fetchForPage(SwEvent event) {
    Guard g(*this);
    return fetchFor(g, pageClient(), std::move(event));
}

void ServiceWorkerBroker::refreshInterceptor() {
    const SwClient* page = pageClient();
    const bool on = page && page->controller && page->controller->hasFetch;
    util::setResourceInterceptor(on ? &interceptPageLoad : nullptr, on ? page->controller->id : 0);
}

std::string ServiceWorkerBroker::urlOfFile(const std::string& path) const {
    fs::path root;
    {
        std::lock_guard<std::mutex> lock(mu_);
        root = root_;
    }
    std::error_code ec;
    const fs::path file =
        fs::weakly_canonical(fs::absolute(fs::path(std::u8string(path.begin(), path.end())), ec), ec);
    if (ec || root.empty()) return {};
    const fs::path inside = file.lexically_relative(root);
    if (inside.empty() || *inside.begin() == "..") return {};
    const std::u8string rel = inside.generic_u8string();
    static const char* kHex = "0123456789ABCDEF";
    std::string url = "bro://app/";
    if (rel == u8".") return url;
    for (const char8_t u : rel) {
        const auto c = static_cast<unsigned char>(u);
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                           std::string_view("/-._~!$&'()*+,;=:@").find(static_cast<char>(c)) != std::string_view::npos;
        if (plain) {
            url += static_cast<char>(c);
        } else {
            url += '%';
            url += kHex[c >> 4];
            url += kHex[c & 15];
        }
    }
    return url;
}

}  // namespace bro::bronze_host
