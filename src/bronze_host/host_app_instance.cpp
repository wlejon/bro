// bro.app's members for an app that manages its own single-instance channel and
// shows files in the system's file browser (docs/app-api.js):
//
//   bro.app.releaseInstance()    give the channel up: later launches open their own window
//   bro.app.claimInstance()      take it back, if no other instance holds it -> bool
//   bro.app.revealPath(path)     the file browser, on the file, selected -> bool
//
// In a file of its own so host_app.cpp stays under the size limit; installed
// on the same object by makeBroAppValue.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "engine/app_runtime.h"
#include "engine/capabilities.h"
#include "engine/engine.h"
#include "platform/reveal_path.h"
#include "util/log.h"

#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

bool headless() {
    auto* eng = hostEngine();
    return eng && eng->displayMode() == engine::DisplayMode::Headless;
}

std::vector<std::string>& revealRecords() {
    static std::vector<std::string> r;
    return r;
}

}  // namespace

void installAppInstanceDefs(ObjectBuilder& o) {
    // releaseInstance(): this window stops taking later launches. The next
    // launch finds no owner and becomes the primary itself — a window of its
    // own. What an app's "keep this window to itself" control does.
    o.def("releaseInstance", 0, [](Value, std::span<const Value>) -> Value {
        engine::releaseSingleInstance();
        return ev::undefined();
    });

    // claimInstance() -> bool: take the channel back without handing anything
    // over. False while another instance holds it (it was launched while this
    // one had let go), and in a process that had no channel at launch.
    o.def("claimInstance", 0, [](Value, std::span<const Value>) -> Value {
        return ev::fromBool(engine::reclaimSingleInstance());
    });

    // revealPath(path) -> bool: the system's file browser on the file's folder
    // with the file selected. Where a file is on disk is the `files`
    // capability's, as reading it is. Headless records the path (revealedPaths())
    // and starts nothing.
    o.def("revealPath", 1, [](Value, std::span<const Value> a) -> Value {
        if (!hasArg(a, 0) || !ev::isString(a[0])) return ev::throwError("revealPath: a path is needed");
        const std::string path = ev::toUtf8(a[0]);
        if (std::string refused = engine::appPermissions().use("files", "bro.app.revealPath"); !refused.empty())
            return ev::throwError(refused);
        if (headless()) {
            revealRecords().push_back(path);
            return ev::fromBool(false);
        }
        std::string err;
        if (!platform::revealPath(path, err)) {
            LOG_WARN("bro.app.revealPath: %s", err.c_str());
            return ev::fromBool(false);
        }
        return ev::fromBool(true);
    });
}

Value revealRecordsValue() {
    const auto& r = revealRecords();
    return hostArrayOf(r.size(), [&r](size_t i) -> Value { return ev::fromUtf8(r[i]); });
}

void clearRevealRecords() { revealRecords().clear(); }

}  // namespace bro::bronze_host
