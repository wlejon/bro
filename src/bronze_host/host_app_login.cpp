// bro.app.setOpenAtLogin / opensAtLogin / openedAtLogin (docs/app-api.js): the
// app started by the OS when the person signs in (platform/login_item.h).
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_runtime.h"
#include "engine/app_permissions.h"
#include "engine/app_runtime.h"
#include "engine/app_update.h"
#include "engine/engine.h"
#include "platform/login_item.h"
#include "util/sha.h"

#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

// A headless run, or one in a scratch profile, keeps it to itself.
bool recordedOnly() {
    const char* home = std::getenv("BRO_APP_HOME");
    if (home && *home) return true;
    const engine::Engine* e = hostEngine();
    return e && e->displayMode() == engine::DisplayMode::Headless;
}
bool g_recorded = false;

// One per (app, folder): two copies of an app are two entries.
std::string itemName(const engine::AppRuntimeInfo& app) {
    std::string id;
    for (const char c : app.id.empty() ? std::string("app") : app.id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_';
        id += ok ? c : '_';
    }
    const std::string dir = engine::withoutUpdateVersion(app.dir);
    util::Sha256 h;
    h.update(dir.data(), dir.size());
    return "bro-" + id.substr(0, 48) + "-" + h.hex().substr(0, 8);
}

}  // namespace

void installAppLogin(ObjectBuilder& app) {
    app.def("setOpenAtLogin", 2, [](Value, std::span<const Value> a) -> Value {
        const bool on = !a.empty() && ev::toBool(a[0]);
        const bool hidden = a.size() > 1 && ev::isObject(a[1]) && ev::toBool(ev::getProperty(a[1], "hidden"));
        if (inChildCompartment()) ev::throwError("bro.app.setOpenAtLogin: only the app's top-level page may");
        const engine::AppRuntimeInfo info = compartmentApp();
        std::string why;
        if (on) {
            why = engine::appPermissions().use("schedule", "bro.app.setOpenAtLogin");
            if (!why.empty()) ev::throwError("bro.app.setOpenAtLogin: " + why);
        }
        if (recordedOnly()) {
            g_recorded = on;
            return ev::undefined();
        }
        const std::string name = itemName(info);
        platform::login_item::Item item;
        item.name = name;
        item.title = info.manifest.name.empty() ? info.id : info.manifest.name;
        item.command = appStartCommand(info, {hidden ? "--at-login-hidden" : "--at-login"});
        if (!(on ? platform::login_item::add(item, why) : platform::login_item::remove(name, why)))
            ev::throwError("bro.app.setOpenAtLogin: " + why);
        return ev::undefined();
    });
    app.accessor("opensAtLogin", [](Value, std::span<const Value>) -> Value {
        return ev::fromBool(recordedOnly() ? g_recorded : platform::login_item::enabled(itemName(compartmentApp())));
    }, nullptr);
    app.accessor("openedAtLogin", [](Value, std::span<const Value>) -> Value {
        return ev::fromBool(engine::startedAtLogin());
    }, nullptr);
}

}  // namespace bro::bronze_host
