// bro.app.update: the page's view of the app updating itself
// (docs/app-api.js, engine/app_update.h):
//
//   bro.app.update.status()   { state, number, newNumber, newVersion, done, total, error }
//   bro.app.update.check()    look for a newer version now -> bool
//   bro.app.update.restart()  end, and start the version that is ready -> bool
//   bro.app.update.onchange   called when status() has changed
//
// and bro.app.versions, the same for apps that this one keeps for a person
// (engine/update_fetch.h):
//
//   bro.app.versions.fetch(dir, { url, key, app, onProgress })  -> Promise<{ number, version, path, changed }>
//   bro.app.versions.current(dir)                               -> { number, path } | null

#include "bronze_host/host_builder.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "engine/app_permissions.h"
#include "engine/app_runtime.h"
#include "engine/app_update.h"
#include "engine/engine.h"
#include "engine/update_fetch.h"
#include "util/interrupt.h"

#include <filesystem>
#include <map>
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

std::filesystem::path u8path(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

std::string versionPath(const std::string& dir, uint64_t number) {
    const std::u8string u = (u8path(dir) / engine::kUpdateVersionsDir / std::to_string(number)).generic_u8string();
    return {u.begin(), u.end()};
}

// One bro.app.versions.fetch in flight; kept by key, so that no function's
// finalizer frees a Persistent.
struct Fetch {
    std::string dir;
    std::unique_ptr<engine::VersionFetchJob> job;
    ev::Persistent promise, onProgress;
    uint64_t done = ~uint64_t{0};
};

std::map<int, std::unique_ptr<Fetch>>& fetches() {
    static auto* m = new std::map<int, std::unique_ptr<Fetch>>();
    return *m;
}

void rejectWith(const ev::Persistent& promise, const std::string& why) {
    const Value text = ev::fromUtf8("bro.app.versions.fetch: " + why);
    const auto ctor = ev::globalValue("Error");
    const ev::CallResult r = ev::construct(ctor.value, std::span<const Value>(&text, 1));
    ev::rejectPromise(promise.get(), r.value);
}

void tick(int key) {
    auto it = fetches().find(key);
    if (it == fetches().end()) return;
    const engine::VersionFetchJob::Snapshot now = it->second->job->snapshot();
    if (now.total && now.done != it->second->done && ev::isFunction(it->second->onProgress.get())) {
        it->second->done = now.done;
        ObjectBuilder o;
        o.set("done", ev::fromDouble(static_cast<double>(now.done)));
        o.set("total", ev::fromDouble(static_cast<double>(now.total)));
        const Value arg = o.get();
        const ev::CallResult r = ev::call(it->second->onProgress.get(), ev::undefined(), std::span<const Value>(&arg, 1));
        if (r.thrown) reportBronzeError("bro.app.versions.fetch onProgress", r.value);
        it = fetches().find(key);
        if (it == fetches().end()) return;
    }
    if (!now.settled) {
        hostSetTimeout([key] { tick(key); }, 50);
        return;
    }
    const std::unique_ptr<Fetch> f = std::move(it->second);
    fetches().erase(it);
    if (!now.error.empty()) return rejectWith(f->promise, now.error);
    ObjectBuilder o;
    o.set("number", ev::fromDouble(static_cast<double>(now.number)));
    o.set("version", ev::fromUtf8(now.version));
    o.set("path", ev::fromUtf8(versionPath(f->dir, now.number)));
    o.set("changed", ev::fromBool(now.changed));
    ev::resolvePromise(f->promise.get(), o.get());
}

std::string textOf(Value object, const char* name) {
    const Value v = ev::getProperty(object, name);
    return ev::isString(v) ? ev::toUtf8(v) : std::string();
}

Value fetchVersion(Value, std::span<const Value> a) {
    if (!hasArg(a, 0) || !ev::isString(a[0]) || !hasArg(a, 1) || !ev::isObject(a[1]))
        return ev::throwTypeError("bro.app.versions.fetch: a folder and { url, key, app } are needed");
    auto f = std::make_unique<Fetch>();
    f->promise.set(ev::createPromise());
    const ev::Persistent promise(f->promise.get());
    f->dir = ev::toUtf8(a[0]);
    engine::UpdateSource source{textOf(a[1], "app"), textOf(a[1], "url"), textOf(a[1], "key")};
    f->onProgress.set(ev::getProperty(a[1], "onProgress"));
    std::string why;
    if (inChildCompartment()) why = "only the app itself keeps others";
    else if (!u8path(f->dir).is_absolute()) why = "the folder is not a whole path";
    else if (engine::checkUpdateSource(source, why)) {
        why = engine::appPermissions().checkFs(f->dir, true);
        if (why.empty()) why = engine::appPermissions().use("net", "fetch an app from " + source.url);
    }
    if (!why.empty()) {
        rejectWith(promise, why);
        return promise.get();
    }
    static bool hooked = false;
    if (engine::Engine* e = hostEngine(); e && !hooked) {
        e->addShutdownHook([] { fetches().clear(); });
        hooked = true;
    }
    static int next = 1;
    const int key = next++;
    f->job = std::make_unique<engine::VersionFetchJob>(u8path(f->dir), source);
    fetches()[key] = std::move(f);
    hostSetTimeout([key] { tick(key); }, 0);
    return promise.get();
}

Value currentVersion(Value, std::span<const Value> a) {
    if (!hasArg(a, 0) || !ev::isString(a[0])) return ev::throwTypeError("bro.app.versions.current: a folder is needed");
    const std::string dir = ev::toUtf8(a[0]);
    if (const std::string refused = engine::appPermissions().checkFs(dir, false); !refused.empty()) return ev::throwError(refused);
    engine::UpdateState state;
    std::error_code ec;
    if (!engine::readUpdateState(u8path(dir) / engine::kUpdateVersionsDir, state) || !state.current ||
        !std::filesystem::is_directory(u8path(versionPath(dir, state.current)), ec))
        return ev::null();
    ObjectBuilder o;
    o.set("number", ev::fromDouble(static_cast<double>(state.current)));
    o.set("path", ev::fromUtf8(versionPath(dir, state.current)));
    return o.get();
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
    ObjectBuilder versions;
    versions.def("fetch", 2, fetchVersion);
    versions.def("current", 1, currentVersion);
    app.set("versions", versions.get());
}

void clearAppUpdateHandler() {
    engine::onAppUpdate(nullptr);
    handler().reset();
    fetches().clear();
}

}  // namespace bro::bronze_host
