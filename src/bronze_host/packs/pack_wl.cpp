// Optional capability pack: wl (browl / bro.wl, Linux-only).

#include "bronze_host/host_extensions.h"
#include "engine/engine.h"

#include <browl/api.h>

namespace bro::bronze_host {

namespace {

namespace ev = bronze::embed;

void attachWlEngine(engine::Engine& engine) {
    browl::api::setAutoConnect(engine.displayMode() != engine::DisplayMode::Headless);
    engine.addFramePump([] {
        browl::api::tickWlAsync();
        if (ev::microtasksPending()) ev::drainMicrotasks();
    });
    engine.addShutdownHook([] { browl::api::shutdownWlAsync(); });
}

void installWlRealm(engine::Engine* engine) {
    if (engine) browl::api::setAutoConnect(engine->displayMode() != engine::DisplayMode::Headless);
    browl::api::installWl();
}

void shutdownWlReload() { browl::api::shutdownWlAsync(); }

const PackExtension* wlExtension() {
    static const PackExtension kExt{
        .name = "wl",
        .onEngineAttach = &attachWlEngine,
        .installRealm = &installWlRealm,
        .installSecondary = nullptr,
        .installWorker = nullptr,
        .tickWorker = nullptr,
        .shutdownWorker = nullptr,
        .shutdownForReload = &shutdownWlReload,
    };
    return &kExt;
}

}  // namespace

}  // namespace bro::bronze_host

BRO_DEFINE_PACK_ENTRY(wl, bro::bronze_host::wlExtension)
