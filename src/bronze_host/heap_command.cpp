// bro-ctl heap (docs/agent-control.md): what is on the app's JavaScript heap,
// what there is more of than at a mark, and what keeps it.

#include "bronze_host/host_natives.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/profile_capture.h"
#include "embed/embed_heap_report.h"
#include "engine/control.h"
#include "engine/engine.h"

#include <algorithm>
#include <optional>
#include <string>

namespace bro::bronze_host {
namespace {

std::optional<bronze::embed::HeapCensus> g_mark;

void cmdHeap(const engine::ControlCallPtr& c) {
    hostDomSweepNow();  // the DOM's unreachable wrappers are not live
    if (c->flag("mark")) {
        g_mark = bronze::embed::heapCensus();
        return c->ok("marked at " + std::to_string(g_mark->objects) + " objects, " + std::to_string(g_mark->bytes) +
                     " bytes");
    }
    const bool since = c->flag("since");
    if (since && !g_mark) return c->fail("heap: mark first (heap --mark), then use the app, then heap --since");
    const auto limit = static_cast<size_t>(std::clamp(c->number("limit", 20), 1.0, 1000.0));
    const bronze::embed::HeapReport report = bronze::embed::heapReport(since ? &*g_mark : nullptr, limit);
    c->ok(bronze::embed::formatHeapReport(report, since));
}

}  // namespace

void registerHeapControlCommand(engine::Engine& engine) {
    engine.control().registerCommand(
        "heap",
        "[--limit=20] | --mark | --since [--limit=20]  the JavaScript heap by kind of object, what would free the "
        "most and what keeps it (--since: what there is more of than at the mark)",
        [](const engine::ControlCallPtr& c) { cmdHeap(c); });
    engine.addShutdownHook([] { g_mark.reset(); });
}

}  // namespace bro::bronze_host
