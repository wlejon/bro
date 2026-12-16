// `bro.appDir`, `bro.resolvePath`, `bro.resolveWritePath` directly on `bro`.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_runtime.h"
#include "embed/embed_bind.h"
#include "engine/engine.h"
#include "util/asset_path.h"

#include <filesystem>

namespace ev = bronze::embed;

namespace {

std::string appDirGet() {
    auto* eng = bro::bronze_host::hostEngine();
    if (eng && !eng->appDir().empty()) {
        // Spelled as on disk, as the /app mount resolves (config_loader's
        // populateAssetMounts): "d:/x" given on the command line reads D:\x.
        std::error_code ec;
        std::filesystem::path p = std::filesystem::weakly_canonical(std::filesystem::path(eng->appDir()), ec);
        if (ec || p.empty()) p = std::filesystem::path(eng->appDir());
        return p.make_preferred().string();
    }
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
