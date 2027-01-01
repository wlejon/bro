// What the process is building now, wherever it runs (bronze_host.h's
// buildingWork): the line the splash and the work status show, and
// bro.building() (docs/compile-progress.md "What is building"), which a page's
// own loading screen reads; and how far the page says its own loading is
// (bro.loading()).

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_rooted.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"
#include "engine/splash_status.h"

#include "embed/embed.h"
#include "eval/eval.h"

#include <brokernel/api.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// (Declared in scene_vk_target_format.h, which needs the scene's Vulkan
// function table; these are the counts read from it.)
namespace bro::scene::vk::pipeline_async {
int inFlight();
int stagesInFlight();
}

namespace bro::bronze_host {

namespace ev = bronze::embed;

void buildingWork(std::vector<std::string>& out) {
    const auto add = [&](const char* what, int n) {
        if (n > 0) out.push_back(std::string(what) + " " + std::to_string(n));
    };
    add("compiling shaders", scene::vk::pipeline_async::stagesInFlight());
    add("building pipelines", scene::vk::pipeline_async::inFlight());
    add("compiling kernels", brokernel::api::compilesInFlight());
    add("building CPU kernels", brokernel::api::cpuBuildsInFlight());
    add("building native code", bronze::eval::nativeBuildsInFlight());
}

void installBuilding() {
    const auto bro = ev::globalValue("bro");
    if (!bro.found || !ev::isObject(bro.value)) return;
    const Rooted fn(ev::makeFunction(
        [](bronze::Value, std::span<const bronze::Value>) -> bronze::Value {
            std::vector<std::string> lines;
            buildingWork(lines);
            return ev::hostArrayOf(lines.size(), [&](size_t i) { return ev::fromUtf8(lines[i]); });
        },
        0, "building"));
    ev::setProperty(bro.value, "building", fn);
    const Rooted loading(ev::makeFunction(
        [](bronze::Value, std::span<const bronze::Value> args) -> bronze::Value {
            const double done = !args.empty() && args[0].isNumber() ? args[0].asNumber() : NAN;
            bool show = false;
            if (args.size() > 1 && ev::isObject(args[1])) show = ev::toBool(ev::getProperty(args[1], "show"));
            if (auto* engine = hostEngine()) {
                engine->splash().setLoadProgress(std::isnan(done) ? -1.0 : std::clamp(done, 0.0, 1.0));
                if (show) engine->splash().showForLoading();
            }
            return ev::undefined();
        },
        1, "loading"));
    ev::setProperty(bro.value, "loading", loading);
}

} // namespace bro::bronze_host
