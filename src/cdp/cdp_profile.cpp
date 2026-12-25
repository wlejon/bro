// Performance, Profiler and HeapProfiler, over what the engine measures: its
// frame rate, bronze's heap and bronze's sampling profiler.

#include "cdp/cdp_host.h"

#include "bronze_host/profile_capture.h"
#include "dom/document.h"
#include "engine/engine.h"
#include "engine/host_runtime_bridge.h"

#include <algorithm>
#include <cmath>

namespace bro::cdp {

namespace {

uint32_t g_hz = 1000;

std::string metrics(Host& h) {
    engine::Engine& e = h.engine();
    const engine::JsMemoryStats heap = engine::hostRuntimeBridge().jsMemoryStats();
    size_t nodes = 0;
    for (const Frame& f : h.frames())
        if (f.comp == 0 && e.document()) nodes += e.document()->ownedNodeCount();
    const std::pair<const char*, double> all[] = {
        {"Timestamp", monotonicSeconds()},
        {"Documents", static_cast<double>(h.frames().size())},
        {"Frames", static_cast<double>(h.frames().size())},
        {"Nodes", static_cast<double>(nodes)},
        {"JSHeapUsedSize", static_cast<double>(heap.heapUsed)},
        {"JSHeapTotalSize", static_cast<double>(heap.heapCommitted)},
        {"FramesPerSecond", e.perfFps()},
        {"FrameTimeMs", e.perfFrameTimeMs()}};
    return object([&](JsonOut& j) {
        j.key("metrics").beginArray();
        for (const auto& [name, value] : all) j.beginObject().key("name").string(name).key("value").raw(number(value)).endObject();
        j.endArray();
    });
}

// CDP's Profile from bronze's tree of call paths. The report has each path's
// time rather than the samples in order, so the samples are given back
// grouped by where they fell, not when.
std::string profileJson(const bronze_host::ProfileReport& r, double startUs) {
    struct Node {
        std::string name;
        double selfMs = 0;
        std::vector<int> children;
    };
    std::vector<Node> nodes(1);
    nodes[0].name = "(root)";
    std::vector<int> line;  // the open node at each depth
    for (const auto& path : r.paths) {
        line.resize(std::min<size_t>(line.size(), path.depth));
        int parent = line.empty() ? 0 : line.back();
        for (const std::string& frame : path.frames) {
            nodes.push_back({frame, 0, {}});
            const int id = static_cast<int>(nodes.size()) - 1;
            nodes[static_cast<size_t>(parent)].children.push_back(id);
            parent = id;
        }
        nodes[static_cast<size_t>(parent)].selfMs += path.selfMs;
        line.push_back(parent);
    }
    double about = 0;
    for (const Node& n : nodes) about += n.selfMs;
    nodes.push_back({"(idle)", std::max(0.0, r.durationMs - about), {}});
    nodes[0].children.push_back(static_cast<int>(nodes.size()) - 1);

    const double sampleMs = r.sampleMs > 0 ? r.sampleMs : 1.0;
    std::string samples, deltas;
    std::string list;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const Node& n = nodes[i];
        const int hits = static_cast<int>(std::lround(n.selfMs / sampleMs));
        const std::string id = std::to_string(i + 1);
        for (int k = 0; k < hits; ++k) {
            samples += (samples.empty() ? "" : ",") + id;
            deltas += (deltas.empty() ? "" : ",") + number(std::round(sampleMs * 1000));
        }
        // A JS function's file and line, when the report knows it.
        const bronze_host::ProfileReport::Function* fn = nullptr;
        for (const auto& f : r.functions)
            if (f.name == n.name && !f.file.empty()) {
                fn = &f;
                break;
            }
        list += (list.empty() ? "" : ",") + object([&](JsonOut& j) {
            j.key("id").integer(static_cast<int64_t>(i) + 1).key("hitCount").integer(hits);
            j.key("callFrame").beginObject().key("functionName").string(n.name);
            j.key("scriptId").string("0").key("url").string(fn ? fn->file : std::string());
            j.key("lineNumber").integer(fn && fn->line ? static_cast<int64_t>(fn->line) - 1 : -1);
            j.key("columnNumber").integer(fn ? 0 : -1).endObject();
            if (!n.children.empty()) {
                j.key("children").beginArray();
                for (int child : n.children) j.integer(child + 1);
                j.endArray();
            }
        });
    }
    return "{\"nodes\":[" + list + "],\"startTime\":" + number(startUs) +
           ",\"endTime\":" + number(startUs + std::round(r.durationMs * 1000)) + ",\"samples\":[" + samples +
           "],\"timeDeltas\":[" + deltas + "]}";
}

double g_startedUs = 0;
bool g_ours = false;  // the capture running is a client's

void toggle(Host& h, const std::string& domain) {
    h.on(domain + ".enable", [domain](Host& h, const CallPtr& c) {
        h.sessionOf(c)->domains.insert(domain);
        h.reply(c);
    });
    h.on(domain + ".disable", [domain](Host& h, const CallPtr& c) {
        h.sessionOf(c)->domains.erase(domain);
        h.reply(c);
    });
}

}  // namespace

void profilerClosed() {
    if (!g_ours) return;
    g_ours = false;
    bronze_host::dropCapture();
}

void registerProfileMethods(Host& h) {
    for (const char* domain : {"Performance", "Profiler", "HeapProfiler"}) toggle(h, domain);
    h.on("Performance.getMetrics", [](Host& h, const CallPtr& c) { h.reply(c, metrics(h)); });

    h.on("Profiler.setSamplingInterval", [](Host& h, const CallPtr& c) {
        const double us = c->num("interval");
        if (us <= 0) return h.fail(c, kInvalidParams, "The interval is a number of microseconds");
        g_hz = static_cast<uint32_t>(std::clamp(1.0e6 / us, 10.0, 10000.0));
        h.reply(c);
    });
    h.on("Profiler.start", [](Host& h, const CallPtr& c) {
        if (g_ours && bronze_host::captureRunning()) return h.reply(c);
        bronze_host::ProfileCaptureOptions options;
        options.hz = g_hz;
        options.threads = "main";
        options.label = "DevTools";
        std::string error;
        if (!bronze_host::startCapture(options, &h.engine(), &error)) return h.fail(c, kServerError, error);
        g_ours = true;
        g_startedUs = std::round(monotonicSeconds() * 1.0e6);
        h.reply(c);
    });
    h.on("Profiler.stop", [](Host& h, const CallPtr& c) {
        if (!g_ours) return h.fail(c, kServerError, "No recording profiles found");
        g_ours = false;
        bronze_host::CapturedProfile profile;
        std::string error;
        if (!bronze_host::finishCapture(false, profile, &error)) return h.fail(c, kServerError, error);
        h.reply(c, "{\"profile\":" + profileJson(profile.report, g_startedUs) + "}");
    });

    h.on("HeapProfiler.collectGarbage", [](Host& h, const CallPtr& c) {
        engine::hostRuntimeBridge().hostCollectGarbage();
        h.reply(c);
    });
    h.on("Runtime.getHeapUsage", [](Host& h, const CallPtr& c) {
        const engine::JsMemoryStats heap = engine::hostRuntimeBridge().jsMemoryStats();
        h.reply(c, object([&](JsonOut& j) {
            j.key("usedSize").integer(static_cast<int64_t>(heap.heapUsed));
            j.key("totalSize").integer(static_cast<int64_t>(heap.heapCommitted));
            j.key("embedderHeapUsedSize").integer(0).key("backingStorageSize").integer(0);
        }));
    });
}

}  // namespace bro::cdp
