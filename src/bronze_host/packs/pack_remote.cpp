// Optional capability pack: remote (broremote / bro.remote / <remoteview>, Linux & Windows).

#include "bronze_host/host_extensions.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_remote.h"
#include "bronze_host/host_remote_view.h"
#include "engine/engine.h"

namespace bro::bronze_host {

namespace {

void attachRemoteEngine(engine::Engine& engine) {
    setRemoteViewProtoDecorator(&decorateRemoteViewProto);
    attachRemoteHost(engine);
}

void installRemoteRealm(engine::Engine* engine) {
    setRemoteViewProtoDecorator(&decorateRemoteViewProto);
    if (engine) attachRemoteHost(*engine);
    installRemoteRealmJs();
}

const PackExtension* remoteExtension() {
    static const PackExtension kExt{
        .name = "remote",
        .onEngineAttach = &attachRemoteEngine,
        .installRealm = &installRemoteRealm,
        .installSecondary = nullptr,
        .installWorker = nullptr,
        .tickWorker = nullptr,
        .shutdownWorker = nullptr,
        .shutdownForReload = nullptr,
    };
    return &kExt;
}

}  // namespace

}  // namespace bro::bronze_host

BRO_DEFINE_PACK_ENTRY(remote, bro::bronze_host::remoteExtension)
