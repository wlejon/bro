// A client's side of service workers: the natives js/service_worker.js runs
// over, becoming a client as a page or a worker starts, and the page's own
// loads (util/resource_interceptor.h) as fetch events.

#include "bronze_host/host_service_worker.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_service_worker_broker.h"
#include "bronze_host/host_service_worker_internal.h"
#include "bronze_host/host_web_globals.h"
#include "engine/engine.h"
#include "util/json_in.h"
#include "util/json_out.h"
#include "util/log.h"
#include "util/remote_asset.h"

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

extern "C" void bro_service_worker_main();

namespace bro::bronze_host {

namespace {

// How long a page's own load waits for the worker before it goes on alone.
constexpr std::chrono::seconds kLoadWait{10};

thread_local std::string t_workerUrl;  // a controlled dedicated worker's script

ServiceWorkerBroker& broker() { return ServiceWorkerBroker::instance(); }

// A document of the app's own: an appview (and what it hosts) is another app,
// and a system panel is bro's.
bool isAppDocument(const Compartment* c) {
    return c && !c->dying && sameApp(c, &appCompartment()) &&
           (c->kind == CompartmentKind::App || c->kind == CompartmentKind::Frame || c->kind == CompartmentKind::Window);
}

std::string pageUrl() {
    engine::Engine* eng = hostEngine();
    return eng && !eng->pageUrl().empty() ? eng->pageUrl() : std::string("bro://app/");
}

void addDocument(const Compartment& c) {
    const bool app = c.kind == CompartmentKind::App;
    dom::Document* doc = app ? nullptr : compartmentDocument(c.id);
    if (!app && !doc) return;
    broker().addClient(realmLinkOfCompartment(c.id), app ? pageUrl() : documentUrl(doc), "window",
                       app                                  ? "top-level"
                       : c.kind == CompartmentKind::Frame ? "nested"
                                                            : "auxiliary");
}

bool ensureHook() {
    if (!hasRealmHook(kServiceWorkerHook)) ensureServiceWorkerModule();
    return hasRealmHook(kServiceWorkerHook);
}

void callHook(std::span<const Value> args) { callRealmHook(kServiceWorkerHook, args); }

Value stateHere(Value, std::span<const Value>) {
    if (onPageRealmThread() && !isAppDocument(currentCompartment()))
        return ev::fromUtf8(R"({"serial":0,"registrations":[]})");
    return ev::fromUtf8(broker().snapshot(currentRealmLink()));
}

// Before a register(): every document of the app is a client from here on.
// Answers why this one may not, or "".
Value attachAll(Value, std::span<const Value>) {
    if (!onPageRealmThread() || !isAppDocument(currentCompartment()))
        return ev::fromUtf8("only the app's own documents may register a service worker");
    engine::Engine* eng = hostEngine();
    if (!eng || eng->appDir().empty()) return ev::fromUtf8("the app has no folder");
    for (const Compartment* c : allCompartments())
        if (isAppDocument(c)) addDocument(*c);
    return ev::fromUtf8("");
}

Value registerNative(Value, std::span<const Value> a) {
    const SwWaiter waiter{currentRealmLink(), u64At(a, 0)};
    const std::string scope = ev::toUtf8(argAt(a, 1));
    const std::string script = ev::toUtf8(argAt(a, 2));
    const std::string cache = ev::toUtf8(argAt(a, 4));
    broker().registerWorker(waiter, scope, script, boolAt(a, 3), cache);
    return ev::undefined();
}

const char* destinationOf(util::ResourceKind kind) {
    switch (kind) {
    case util::ResourceKind::Document: return "document";
    case util::ResourceKind::Script: return "script";
    case util::ResourceKind::Style: return "style";
    case util::ResourceKind::Image: return "image";
    case util::ResourceKind::Font: return "font";
    case util::ResourceKind::Media: return "video";
    }
    return "";
}

const char* kindName(SwReply::Kind kind) {
    switch (kind) {
    case SwReply::Kind::Network: return "network";
    case SwReply::Kind::Response: return "response";
    case SwReply::Kind::Error: return "error";
    }
    return "network";
}

// (request, info, body): the worker's answer comes as the hook's `reply`.
// False when no worker is to be asked.
Value fetchNative(Value, std::span<const Value> a) {
    const uint64_t request = u64At(a, 0);
    const RealmLink link = currentRealmLink();
    SwEvent event;
    event.info = ev::toUtf8(argAt(a, 1));
    event.body = serviceWorkerBytes(argAt(a, 2));
    event.reply = [link, request](SwReply reply) {
        postToRealm(link, [request, reply = std::move(reply)] {
            const ev::Persistent what(ev::fromUtf8("reply"));
            const ev::Persistent kind(ev::fromUtf8(kindName(reply.kind)));
            const ev::Persistent head(ev::fromUtf8(reply.head));
            const ev::Persistent body(serviceWorkerBuffer(reply.body));
            const Value args[5] = {what.get(), ev::fromDouble(static_cast<double>(request)), kind.get(), head.get(),
                                   body.get()};
            callHook(args);
        });
    };
    return ev::fromBool(broker().fetch(link, std::move(event)));
}

}  // namespace

// ---- shared with a service worker's own side ----------------------------------

std::shared_ptr<Message> messageOfArgs(std::span<const Value> args, size_t at) {
    const ev::Persistent value(argAt(args, at));
    const std::vector<ev::Persistent> transfers = collectTransferList(args, at + 1);
    const std::vector<Value> values = currentValues(transfers);
    auto msg = std::make_shared<Message>();
    if (!serializeMessage(value.get(), values, *msg)) return nullptr;
    return msg;
}

std::shared_ptr<const std::string> serviceWorkerBytes(Value v) {
    const uint8_t* data = nullptr;
    size_t size = 0, element = 0;
    if (!ev::isObject(v) || !bufferBytes(v, &data, &size, &element)) return nullptr;
    return std::make_shared<const std::string>(reinterpret_cast<const char*>(data), data ? size : 0);
}

Value serviceWorkerBuffer(const std::shared_ptr<const std::string>& bytes) {
    if (!bytes) return ev::null();
    return ev::createArrayBuffer(
        std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(bytes->data()), bytes->size()));
}

void addServiceWorkerNatives(ObjectBuilder& n) {
    n.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook(kServiceWorkerHook, argAt(a, 0));
        return ev::undefined();
    });
    n.def("update", 2, [](Value, std::span<const Value> a) -> Value {
        broker().update(SwWaiter{currentRealmLink(), u64At(a, 0)}, u64At(a, 1));
        return ev::undefined();
    });
    n.def("unregister", 2, [](Value, std::span<const Value> a) -> Value {
        broker().unregister(SwWaiter{currentRealmLink(), u64At(a, 0)}, u64At(a, 1));
        return ev::undefined();
    });
    n.def("post", 3, [](Value, std::span<const Value> a) -> Value {
        const uint64_t version = u64At(a, 0);
        if (std::shared_ptr<Message> msg = messageOfArgs(a, 1))
            broker().postMessage(version, currentRealmLink(), std::move(msg));
        return ev::undefined();
    });
}

void postServiceWorkerNews(const RealmLink& link, const char* what, std::string json, bool needed) {
    postToRealm(link, [what, json = std::move(json), needed] {
        if (!hasRealmHook(kServiceWorkerHook) && (!needed || onServiceWorkerThread() || !ensureHook())) return;
        const ev::Persistent word(ev::fromUtf8(what));
        const ev::Persistent text(ev::fromUtf8(json));
        const Value args[2] = {word.get(), text.get()};
        callHook(args);
    });
}

void postServiceWorkerMessage(const RealmLink& link, std::string json, std::shared_ptr<Message> message) {
    postToRealm(link, [json = std::move(json), message = std::move(message)] {
        // Only a document has navigator.serviceWorker to hear it at.
        if (!onPageRealmThread() || !ensureHook()) return;
        std::vector<ev::Persistent> ports;
        const ev::CallResult data = ev::catchThrow([&] { return deserializeMessage(*message, 0, &ports); });
        if (data.thrown) {
            LOG_ERROR("[bronze:service worker] dropping a message that does not deserialize: %s",
                      thrownValueText(data.value).c_str());
            return;
        }
        const ev::Persistent held(data.value);
        const ev::Persistent list(hostArrayOf(ports.size(), [&](size_t i) -> Value { return ports[i].get(); }));
        const ev::Persistent word(ev::fromUtf8("message"));
        const ev::Persistent text(ev::fromUtf8(json));
        const Value args[4] = {word.get(), text.get(), held.get(), list.get()};
        callHook(args);
    });
}

// ---- becoming a client --------------------------------------------------------

void installServiceWorkerModule() {
    const bool document = onPageRealmThread();
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder n;
    n.set("kind", document ? "document" : "worker");
    n.set("base", ev::fromUtf8(t_workerUrl));
    addServiceWorkerNatives(n);
    n.def("state", 0, stateHere);
    n.def("attach", 0, attachAll);
    n.def("register", 5, registerNative);
    n.def("fetch", 3, fetchNative);
    ev::setProperty(global.get(), "__bro_service_worker", n.get());
    ev::runEntry(bro_service_worker_main);
    ev::deleteProperty(global.get(), "__bro_service_worker");
    if (!document) return;
    for (const char* name : {"ServiceWorker", "ServiceWorkerRegistration", "ServiceWorkerContainer"})
        adoptGlobalProperty(name);
}

bool hasServiceWorkers(engine::Engine& engine) {
    if (engine.appDir().empty()) return false;
    const std::string file = hostStorageFolder(engine.appDir()) + "/.service-workers.json";
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::path(std::u8string(file.begin(), file.end())), ec);
}

void prepareServiceWorkerPage(engine::Engine& engine) {
    if (engine.appDir().empty()) return;
    // Closed as the engine's shutdown begins, before its windows go: a worker
    // left waiting must not start for the last of them.
    static engine::Engine* hooked = nullptr;
    if (hooked != &engine) {
        hooked = &engine;
        engine.addShutdownHook([] {
            hooked = nullptr;
            closeServiceWorkers();
        });
    }
    broker().open(engine.appDir(), hostStorageFolder(engine.appDir()), &engine.assetMounts());
    if (!broker().active()) return;
    // At launch nothing has needed the realm yet: the page's scripts, which
    // the worker may answer for, are not read before it (pageWaitsForRealm).
    if (!isWebHostGlobalsInstalled()) installWebHostGlobals(engine);
    attachServiceWorkerDocument();
    // Whether its script has changed is looked at once the page has loaded.
    const RealmLink link = currentRealmLink();
    postToRealm(link, [link] { broker().updateFor(link); });
}

void attachServiceWorkerDocument() {
    if (!broker().active()) return;
    const Compartment* c = currentCompartment();
    if (!isAppDocument(c)) return;
    addDocument(*c);
    // The module may be there already: the app's realm outlives a reload.
    if (!hasRealmHook(kServiceWorkerHook)) {
        if (broker().controlled(currentRealmLink())) ensureHook();
        return;
    }
    const ev::Persistent word(ev::fromUtf8("attached"));
    const Value args[1] = {word.get()};
    callHook(args);
}

void attachServiceWorkerToWorker(const std::string& scriptPath, const char* type) {
    if (!broker().active()) return;
    t_workerUrl = broker().urlOfFile(scriptPath);
    if (t_workerUrl.empty()) return;
    const RealmLink link = currentRealmLink();
    broker().addClient(link, t_workerUrl, type, "none");
    if (broker().controlled(link)) installServiceWorkerModule();
    else broker().endClient(link);
}

void endServiceWorkerClient(const RealmLink& link) { broker().endClient(link); }

void serviceWorkerFrame() {
    broker().frame();
    engine::Engine* eng = hostEngine();
    if (!broker().active() || !eng) return;
    // What clients.matchAll() says of each document.
    for (const Compartment* c : allCompartments()) {
        dom::Document* doc = isAppDocument(c) ? compartmentDocument(c->id) : nullptr;
        if (!doc) continue;
        broker().setClientState(realmLinkOfCompartment(c->id), documentUrl(doc), eng->documentPageVisible(doc),
                                c->kind != CompartmentKind::Window && eng->isWindowFocused());
    }
}

void closeServiceWorkers() { broker().close(); }

// ---- the page's own loads -----------------------------------------------------

std::optional<util::InterceptedResource> interceptPageLoad(const std::string& pathOrUrl, util::ResourceKind kind) {
    if (onServiceWorkerThread()) return std::nullopt;
    std::string url = util::isHttpUrl(pathOrUrl) || pathOrUrl.rfind("bro://app/", 0) == 0
                          ? pathOrUrl
                          : broker().urlOfFile(pathOrUrl);
    if (url.empty()) return std::nullopt;
    // A page is asked for by its folder, as its URL is.
    const std::string index = "/index.html";
    if (kind == util::ResourceKind::Document && url.size() > index.size() &&
        url.compare(url.size() - index.size(), index.size(), index) == 0)
        url.resize(url.size() - index.size() + 1);

    util::JsonOut info;
    info.beginObject();
    info.key("url").string(url);
    info.key("method").string("GET");
    info.key("headers").beginArray();
    info.endArray();
    info.key("destination").string(destinationOf(kind));
    info.key("mode").string(kind == util::ResourceKind::Document ? "navigate" : "no-cors");
    info.key("referrer").string("");
    info.endObject();

    struct Waiting {
        std::mutex mu;
        std::condition_variable cv;
        bool done = false;
        SwReply reply;
    };
    const auto waiting = std::make_shared<Waiting>();
    SwEvent event;
    event.info = info.take();
    event.reply = [waiting](SwReply reply) {
        std::lock_guard<std::mutex> lock(waiting->mu);
        waiting->reply = std::move(reply);
        waiting->done = true;
        waiting->cv.notify_all();
    };
    if (!broker().fetchForPage(std::move(event))) return std::nullopt;
    SwReply reply;
    {
        std::unique_lock<std::mutex> lock(waiting->mu);
        if (!waiting->cv.wait_for(lock, kLoadWait, [&] { return waiting->done; })) {
            LOG_WARN("[bronze:service worker] no answer for %s in %lld s: loading it without", url.c_str(),
                     static_cast<long long>(kLoadWait.count()));
            return std::nullopt;
        }
        reply = std::move(waiting->reply);
    }
    if (reply.kind == SwReply::Kind::Network) return std::nullopt;
    util::InterceptedResource out;
    if (reply.kind == SwReply::Kind::Error) {
        LOG_ERROR("[bronze:service worker] %s failed: %s", url.c_str(), reply.head.c_str());
        out.failed = true;
        return out;
    }
    util::JsonValue head;
    util::parseJson(reply.head, head);
    const double status = head.get("status").number;
    out.failed = status < 200 || status >= 300;
    for (const util::JsonValue& h : head.get("headers").array)
        if (h.array.size() == 2 && h.array[0].string == "content-type") out.contentType = h.array[1].string;
    if (reply.body) out.bytes = *reply.body;
    return out;
}

}  // namespace bro::bronze_host
