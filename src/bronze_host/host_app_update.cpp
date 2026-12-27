// bro.app.update: the page's view of the app updating itself
// (docs/app-api.js, engine/app_update.h):
//
//   bro.app.update.status()   { state, number, newNumber, newVersion, done, total, error }
//   bro.app.update.check()    look for a newer version now -> bool
//   bro.app.update.restart()  end, and start the version that is ready -> bool
//   bro.app.update.onchange   called when status() has changed

#include "bronze_host/host_builder.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "engine/app_runtime.h"
#include "engine/app_update.h"
#include "util/interrupt.h"

#include <atomic>
#include <memory>
#include <span>
#include <string>

namespace bro::bronze_host {

namespace {

std::unique_ptr<ev::Persistent>& handler() {
    static auto* h = new std::unique_ptr<ev::Persistent>();
    return *h;
}

void tell() {
    if (!handler() || !ev::isFunction(handler()->get())) return;
    const ev::Persistent cb(handler()->get());
    const ev::CallResult r = ev::call(cb.get(), ev::undefined(), {});
    if (r.thrown) reportBronzeError("bro.app.update.onchange", r.value);
}

}  // namespace

void installAppUpdate(ObjectBuilder& app) {
    ObjectBuilder o;
    o.def("status", 0, [](Value, std::span<const Value>) -> Value {
        const engine::AppUpdateStatus s = engine::appUpdateStatus();
        ObjectBuilder r;
        r.set("state", ev::fromUtf8(s.state));
        r.set("number", ev::fromDouble(static_cast<double>(s.number)));
        r.set("newNumber", ev::fromDouble(static_cast<double>(s.newNumber)));
        r.set("newVersion", ev::fromUtf8(s.newVersion));
        r.set("done", ev::fromDouble(static_cast<double>(s.done)));
        r.set("total", ev::fromDouble(static_cast<double>(s.total)));
        r.set("error", ev::fromUtf8(s.error));
        return r.get();
    });
    o.def("check", 0, [](Value, std::span<const Value>) -> Value {
        return ev::fromBool(!inChildCompartment() && engine::checkAppUpdate());
    });
    o.def("restart", 0, [](Value, std::span<const Value>) -> Value {
        std::string error;
        if (inChildCompartment() || !engine::relaunchThroughLauncher(engine::currentApp().argv, error))
            return ev::fromBool(false);
        util::requestInterrupt();  // as bro.quit() does
        return ev::fromBool(true);
    });
    o.accessor("onchange",
        [](Value, std::span<const Value>) -> Value {
            return !inChildCompartment() && handler() ? handler()->get() : ev::null();
        },
        [](Value, std::span<const Value> a) -> Value {
            if (inChildCompartment()) return ev::undefined();
            if (!handler()) handler() = std::make_unique<ev::Persistent>();
            handler()->set(hasArg(a, 0) && ev::isFunction(a[0]) ? a[0] : ev::null());
            const std::shared_ptr<Mailbox> box = threadMailbox();
            engine::onAppUpdate([box] { box->post(tell); });
            return ev::undefined();
        });
    app.set("update", o.get());
}

void clearAppUpdateHandler() {
    engine::onAppUpdate(nullptr);
    handler().reset();
}

}  // namespace bro::bronze_host
