// A service worker's thread: the role its WorkerInstance runs under, and the
// natives js/service_worker_scope.js builds the global from.

#include "bronze_host/host_service_worker_internal.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_service_worker_broker.h"
#include "bronze_host/host_worker_msg.h"
#include "bronze_host/host_worker_role.h"
#include "util/json_in.h"
#include "util/log.h"
#include <api/api.h>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

extern "C" void bro_service_worker_main();
extern "C" void bro_service_worker_scope_main();

namespace bro::bronze_host {

namespace {

thread_local uint64_t t_run = 0;  // the broker's name for this thread's life

ServiceWorkerBroker& broker() { return ServiceWorkerBroker::instance(); }

void callHook(std::span<const Value> args) { callRealmHook(kServiceWorkerHook, args); }

Value scopeNatives(const std::string& scriptUrl, uint64_t run) {
    const std::string state = broker().stateOf(run);
    util::JsonValue json;
    util::parseJson(state, json);

    ObjectBuilder n;
    n.set("kind", "service");
    n.set("base", ev::fromUtf8(scriptUrl));
    n.set("registration", json.get("registration").number);
    n.set("version", json.get("version").number);
    addServiceWorkerNatives(n);
    n.def("state", 0, [run](Value, std::span<const Value>) -> Value { return ev::fromUtf8(broker().stateOf(run)); });
    n.def("listensForFetch", 0, [run](Value, std::span<const Value>) -> Value {
        broker().setHasFetch(run);
        return ev::undefined();
    });
    n.def("reply", 4, [run](Value, std::span<const Value> a) -> Value {
        const uint64_t event = u64At(a, 0);
        const std::string kind = ev::toUtf8(argAt(a, 1));
        SwReply reply;
        reply.head = ev::toUtf8(argAt(a, 2));
        if (kind == "error") reply.kind = SwReply::Kind::Error;
        if (kind == "response") {
            reply.kind = SwReply::Kind::Response;
            reply.body = serviceWorkerBytes(argAt(a, 3));
        }
        broker().eventReply(run, event, std::move(reply));
        return ev::undefined();
    });
    n.def("done", 2, [run](Value, std::span<const Value> a) -> Value {
        broker().eventDone(run, u64At(a, 0), boolAt(a, 1));
        return ev::undefined();
    });
    n.def("skipWaiting", 0, [run](Value, std::span<const Value>) -> Value {
        broker().skipWaiting(run);
        return ev::undefined();
    });
    n.def("claim", 1, [run](Value, std::span<const Value> a) -> Value {
        broker().claim(run, SwWaiter{currentRealmLink(), u64At(a, 0)});
        return ev::undefined();
    });
    n.def("clients", 2, [run](Value, std::span<const Value> a) -> Value {
        const bool uncontrolled = boolAt(a, 0);
        return ev::fromUtf8(broker().clientsOf(run, uncontrolled, ev::toUtf8(argAt(a, 1))));
    });
    n.def("postMessage", 3, [run](Value, std::span<const Value> a) -> Value {
        const std::string client = ev::toUtf8(argAt(a, 0));
        std::shared_ptr<Message> msg = messageOfArgs(a, 1);
        if (msg) broker().messageClient(run, client, std::move(msg));
        return ev::undefined();
    });
    n.def("askWindow", 3, [](Value, std::span<const Value> a) -> Value {
        const std::string client = ev::toUtf8(argAt(a, 0));
        const std::string what = ev::toUtf8(argAt(a, 1));
        return ev::fromBool(broker().askWindow(client, what, ev::toUtf8(argAt(a, 2))));
    });
    n.def("report", 1, [scriptUrl](Value, std::span<const Value> a) -> Value {
        LOG_ERROR("[bronze:service worker] %s: uncaught %s", scriptUrl.c_str(), ev::toUtf8(argAt(a, 0)).c_str());
        return ev::undefined();
    });
    return n.get();
}

class ServiceWorkerRole final : public WorkerRole {
public:
    explicit ServiceWorkerRole(SwRoleSetup setup) : setup_(std::move(setup)) {}

    const char* globalClass() const override { return "ServiceWorkerGlobalScope"; }
    std::shared_ptr<Mailbox> mailbox() const override { return setup_.box; }
    WebOrigin origin() const override { return setup_.origin; }
    std::string url() const override { return setup_.scriptUrl; }

    void install() override {
        t_run = setup_.run;
        const ev::Persistent global(ev::globalValue("globalThis").value);
        for (const char* type : {"oninstall", "onactivate", "onfetch", "onmessage", "onmessageerror"})
            ev::setGlobalValue(type, ev::null());
        const ev::Persistent natives(scopeNatives(setup_.scriptUrl, setup_.run));
        ev::setProperty(global.get(), "__bro_service_worker", natives.get());
        ev::runEntry(bro_service_worker_main);
        ev::runEntry(bro_service_worker_scope_main);
        ev::deleteProperty(global.get(), "__bro_service_worker");
        for (const char* name :
             {"ServiceWorker", "ServiceWorkerRegistration", "registration", "serviceWorker", "clients", "skipWaiting",
 "addEventListener", "removeEventListener", "dispatchEvent", "ExtendableEvent",
              "FetchEvent", "ExtendableMessageEvent", "Client", "WindowClient", "Clients"})
            adoptGlobalProperty(name);
    }

    void scriptRan(bool ok, const std::string& error) override {
        if (ok) {
            const ev::Persistent what(ev::fromUtf8("ran"));
            const Value args[1] = {what.get()};
            callHook(args);
        }
        broker().scriptRan(setup_.run, ok, error);
    }

    void reportError(const std::string& message, const std::string& file, int line) override {
        LOG_ERROR("[bronze:service worker] %s:%d: %s", file.c_str(), line, message.c_str());
    }

    bool idle() override { return broker().idle(setup_.run); }
    void ended() override { broker().ended(setup_.run); }

    // Once installed it runs the text it was installed with.
    std::optional<std::string> importedText(const std::string& file) override {
        std::string text;
        if (!broker().importedText(setup_.run, file, text)) return std::nullopt;
        return text;
    }
    void imported(const std::string& file, const std::string& text) override {
        broker().imported(setup_.run, file, text);
    }

private:
    SwRoleSetup setup_;
};

}  // namespace

std::unique_ptr<WorkerRole> makeServiceWorkerRole(SwRoleSetup setup) {
    return std::make_unique<ServiceWorkerRole>(std::move(setup));
}

bool onServiceWorkerThread() { return t_run != 0; }

void deliverServiceEvent(uint64_t id, const SwEvent& event) {
    const ev::Persistent type(ev::fromUtf8(event.type));
    const Value number = ev::fromDouble(static_cast<double>(id));
    const ev::Persistent info(ev::fromUtf8(event.info));
    if (event.type == "message") {
        std::vector<ev::Persistent> ports;
        const ev::CallResult data = ev::catchThrow([&] { return deserializeMessage(*event.message, 0, &ports); });
        if (data.thrown) {
            LOG_ERROR("[bronze:service worker] dropping a message that does not deserialize: %s",
                      thrownValueText(data.value).c_str());
            broker().eventDone(t_run, id, false);
            return;
        }
        const ev::Persistent held(data.value);
        const ev::Persistent list(hostArrayOf(ports.size(), [&](size_t i) -> Value { return ports[i].get(); }));
        const Value args[5] = {type.get(), number, info.get(), held.get(), list.get()};
        callHook(args);
        return;
    }
    const ev::Persistent body(serviceWorkerBuffer(event.body));
    const ev::Persistent client(ev::fromUtf8(event.client));
    const Value args[5] = {type.get(), number, info.get(), body.get(), client.get()};
    callHook(args);
}

}  // namespace bro::bronze_host
