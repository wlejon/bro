// `bro.appDir`, `bro.resolvePath`, `bro.resolveWritePath` directly on `bro`.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_runtime.h"
#include "embed/embed_bind.h"
#include "engine/app_runtime.h"
#include "engine/engine.h"
#include "util/asset_path.h"

#include <filesystem>

namespace ev = bronze::embed;

namespace {

std::string appDirGet() {
    if (const auto* comp = bro::bronze_host::currentCompartment()) {
        if (comp->app && !comp->app->dir.empty()) {
            return std::filesystem::path(comp->app->dir).make_preferred().string();
        }
        if (!comp->appDir.empty()) {
            return std::filesystem::path(comp->appDir).make_preferred().string();
        }
        // Never leak the host engine's directory into a foreign compartment
        // (such as an <appview> or a nested frame inside one).
        if (!bro::bronze_host::sameApp(comp, &bro::bronze_host::appCompartment())) {
            return {};
        }
    }
    auto* eng = bro::bronze_host::hostEngine();
    if (eng && !eng->appDir().empty())
        return std::filesystem::path(eng->appDir()).make_preferred().string();
    return {};
}

ev::Value resolvePathFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.resolvePath: path required");
    }
    const std::string resolved = bro::util::resolveAssetPath(ev::toUtf8(args[0]));
    return ev::fromUtf8(std::filesystem::path(resolved).make_preferred().string());
}

ev::Value resolveWritePathFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.resolveWritePath: path required");
    }
    const std::string resolved = bro::util::resolveAssetWritePath(ev::toUtf8(args[0]));
    return ev::fromUtf8(std::filesystem::path(resolved).make_preferred().string());
}

}  // namespace

namespace bro::bronze_host {

void installPathsApi(ev::Value broRoot) {
    ev::bindNamespace(broRoot, "bro")
        .prop<&appDirGet>("appDir")
        .rawFn("resolvePath", 1, &resolvePathFn)
        .rawFn("resolveWritePath", 1, &resolveWritePathFn);
}

}  // namespace bro::bronze_host
