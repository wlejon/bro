// Optional capability pack: flora (broflora / bro.flora / FloraWorld).

#include "bronze_host/host_extensions.h"
#include "bronze_host/host_js_modules.h"

#include <broflora/api/api.h>

namespace bro::bronze_host {

namespace {

void installFloraRealm(engine::Engine*) {
    ensureMeshApi();
    broflora::api::installFlora();
    adoptGlobalProperty("FloraWorld");
}

void installFloraWorker() {
    broflora::api::installFlora();
    adoptGlobalProperty("FloraWorld");
}

const PackExtension* floraExtension() {
    static const PackExtension kExt{
        .name = "flora",
        .onEngineAttach = nullptr,
        .installRealm = &installFloraRealm,
        .installSecondary = nullptr,
        .installWorker = &installFloraWorker,
        .tickWorker = nullptr,
        .shutdownWorker = nullptr,
        .shutdownForReload = nullptr,
    };
    return &kExt;
}

}  // namespace

}  // namespace bro::bronze_host

BRO_DEFINE_PACK_ENTRY(flora, bro::bronze_host::floraExtension)
