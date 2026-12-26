// Tracing and heap snapshots: the engine's profile as a Chrome trace
// (bronze_host/profile_report.h) and bronze's heap as a .heapsnapshot, each
// handed over in the pieces a client reads. IO is how it reads a stream.

#include "cdp/cdp_host.h"

#include "bronze_host/host_node_sweep.h"
#include "bronze_host/profile_capture.h"
#include "embed/embed_gc.h"
#include "engine/engine.h"
#include "util/string_utils.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <unordered_map>

namespace bro::cdp {

namespace {

constexpr size_t kPiece = 256 * 1024;

bool g_tracing = false;
uint64_t g_tracer = 0;  // whose connection it is
bool g_asStream = false;

struct Stream {
    std::string bytes;
    size_t at = 0;  // how far it is read
    bool binary = false;
};
std::map<std::string, Stream> g_streams;  // by handle
int g_nextStream = 1;

// At most `size` bytes of `text` from `at`, ending between characters.
std::string_view piece(const std::string& text, size_t at, size_t size) {
    size_t end = std::min(text.size(), at + std::max<size_t>(size, 4));
    while (end < text.size() && end > at && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
    return std::string_view(text).substr(at, end - at);
}

void startTracing(Host& h, const CallPtr& c) {
    if (g_tracing) return h.fail(c, kServerError, "Tracing has already been started (possibly in another tab).");
    bronze_host::ProfileCaptureOptions options;
    options.label = "DevTools";
    std::string error;
    if (!bronze_host::startCapture(options, &h.engine(), &error)) return h.fail(c, kServerError, error);
    g_tracing = true;
    g_tracer = c->conn;
    g_asStream = c->str("transferMode") == "ReturnAsStream";
    h.reply(c);
}

void endTracing(Host& h, const CallPtr& c) {
    if (!g_tracing) return h.fail(c, kServerError, "Tracing is not started");
    g_tracing = false;
    bronze_host::CapturedProfile profile;
    std::string error;
    if (!bronze_host::finishCapture(true, profile, &error)) return h.fail(c, kServerError, error);
    h.reply(c);
    const Session* s = h.sessionOf(c);
    if (!s) return;
    std::string stream;
    if (g_asStream) {
        stream = openStream(std::move(profile.trace), /*binary=*/false);
    } else {
        // The events alone, which the trace's text has between its first
        // bracket and its last.
        const size_t from = profile.trace.find('['), to = profile.trace.rfind(']');
        if (from != std::string::npos && to != std::string::npos && to > from)
            h.eventTo(*s, "Tracing.dataCollected", "{\"value\":" + profile.trace.substr(from, to - from + 1) + "}");
    }
    h.eventTo(*s, "Tracing.tracingComplete", object([&](JsonOut& j) {
        j.key("dataLossOccurred").boolean(false);
        if (!stream.empty()) j.key("stream").string(stream).key("traceFormat").string("json").key("streamCompression").string("none");
    }));
}

void readStream(Host& h, const CallPtr& c) {
    const auto it = g_streams.find(c->str("handle"));
    if (it == g_streams.end()) return h.fail(c, kInvalidParams, "Invalid stream handle");
    Stream& s = it->second;
    if (c->param("offset").isNumber())
        s.at = static_cast<size_t>(std::clamp(c->num("offset"), 0.0, double(s.bytes.size())));
    const double asked = c->num("size");
    const size_t size = asked > 0 ? static_cast<size_t>(std::min(asked, double(s.bytes.size()) + 1)) : kPiece;
    const std::string_view data = s.binary ? std::string_view(s.bytes).substr(s.at, size) : piece(s.bytes, s.at, size);
    s.at += data.size();
    h.reply(c, object([&](JsonOut& j) {
        j.key("base64Encoded").boolean(s.binary).key("data");
        if (s.binary) j.string(util::base64Encode(reinterpret_cast<const uint8_t*>(data.data()), data.size()));
        else j.string(data);
        j.key("eof").boolean(s.at >= s.bytes.size());
    }));
}

// ---- the heap ---------------------------------------------------------------

// V8's snapshot format: every node and edge a few numbers in one flat list,
// the names in a table. What an object holds in storage of its own (its
// overflow slots, an array's elements, a Map's entries) hangs from a node of
// that storage, which an internal edge named "storage" leads to.
std::string snapshotJson(const bronze::embed::HeapSnapshot& heap) {
    std::vector<std::string> strings;
    std::unordered_map<std::string, size_t> known;
    const auto name = [&](const std::string& s) {
        const auto [it, added] = known.emplace(s, strings.size());
        if (added) strings.push_back(s);
        return it->second;
    };
    enum NodeType { Hidden = 0, Array = 1, String = 2, Object = 3, Closure = 5, Native = 8, Synthetic = 9 };
    static const NodeType types[] = {Synthetic, Object, Closure, Array, Native, String, Hidden};
    constexpr size_t kNodeFields = 6;
    enum EdgeType { Context = 0, Element = 1, Property = 2, Internal = 3 };
    using Via = bronze::embed::HeapVia;

    // Node 0 is the one all others hang from; bronze's own follow in order.
    std::unordered_map<uint32_t, size_t> place;
    for (size_t i = 0; i < heap.nodes.size(); ++i) place[heap.nodes[i].id] = i + 1;
    std::vector<std::vector<const bronze::embed::HeapSnapshotEdge*>> from(heap.nodes.size() + 1);
    size_t edgeCount = 0, rootCount = 0;
    for (const auto& e : heap.edges) {
        const auto src = place.find(e.src);
        if (src == place.end() || !place.count(e.dst)) continue;
        from[src->second].push_back(&e);
        ++edgeCount;
    }

    std::string nodes, edges;
    const auto addEdge = [&](EdgeType type, size_t nameOrIndex, size_t to) {
        edges += (edges.empty() ? "" : ",") + std::to_string(type) + "," + std::to_string(nameOrIndex) + "," +
                 std::to_string(to * kNodeFields);
    };
    const auto addReference = [&](const bronze::embed::HeapSnapshotEdge& e) {
        const size_t to = place[e.dst];
        switch (e.via) {
        case Via::Property: return addEdge(Property, name(heap.names[e.at]), to);
        case Via::Symbol: return addEdge(Property, name("[symbol]"), to);
        case Via::Prototype: return addEdge(Property, name("__proto__"), to);
        case Via::Element: return addEdge(Element, e.at, to);
        case Via::Captured: return addEdge(Context, name("captured"), to);
        case Via::MapValue:
            return addEdge(Internal, name(bronze::embed::heapReferenceText(heap, e).substr(1)), to);
        case Via::MapKey: return addEdge(Internal, name("key"), to);
        case Via::Member: return addEdge(Internal, name("member"), to);
        case Via::Storage: return addEdge(Internal, name("storage"), to);
        case Via::Unknown: break;
        }
        addEdge(Internal, name(e.kind == 1 ? "root" : "reference"), to);
    };
    if (!heap.nodes.empty()) {  // the first is the root the other roots hang from
        addEdge(Internal, name("root"), 1);
        rootCount = 1;
    }
    // An object keeps its id from one snapshot to the next: a full collection
    // leaves it where it is from then on, and DevTools wants 32 bits.
    const auto idOf = [](const bronze::embed::HeapSnapshotNode& n) {
        return (n.addr ? (n.addr >> 3) & 0x7fffffff : uint64_t{n.id} + 1) * 2 + 1;
    };
    nodes = std::to_string(Synthetic) + "," + std::to_string(name("")) + ",1,0," + std::to_string(rootCount) + ",0";
    for (size_t i = 0; i < heap.nodes.size(); ++i) {
        const auto& n = heap.nodes[i];
        const std::string& label = n.label.empty() ? n.kindName : n.label;
        nodes += "," + std::to_string(n.kind < std::size(types) ? types[n.kind] : Hidden) + "," +
                 std::to_string(name(label)) + "," + std::to_string(idOf(n)) + "," +
                 std::to_string(n.selfBytes + n.externalBytes) + "," + std::to_string(from[i + 1].size()) + ",0";
        for (const auto* e : from[i + 1]) addReference(*e);
    }

    std::string out =
        "{\"snapshot\":{\"meta\":{"
        "\"node_fields\":[\"type\",\"name\",\"id\",\"self_size\",\"edge_count\",\"trace_node_id\"],"
        "\"node_types\":[[\"hidden\",\"array\",\"string\",\"object\",\"code\",\"closure\",\"regexp\",\"number\","
        "\"native\",\"synthetic\",\"concatenated string\",\"sliced string\",\"symbol\",\"bigint\",\"object shape\"],"
        "\"string\",\"number\",\"number\",\"number\",\"number\"],"
        "\"edge_fields\":[\"type\",\"name_or_index\",\"to_node\"],"
        "\"edge_types\":[[\"context\",\"element\",\"property\",\"internal\",\"hidden\",\"shortcut\",\"weak\"],"
        "\"string_or_number\",\"node\"],"
        "\"trace_function_info_fields\":[\"function_id\",\"name\",\"script_name\",\"script_id\",\"line\",\"column\"],"
        "\"trace_node_fields\":[\"id\",\"function_info_index\",\"count\",\"size\",\"children\"],"
        "\"sample_fields\":[\"timestamp_us\",\"last_assigned_id\"],"
        "\"location_fields\":[\"object_index\",\"script_id\",\"line\",\"column\"]},";
    out += "\"node_count\":" + std::to_string(heap.nodes.size() + 1) + ",\"edge_count\":" +
           std::to_string(edgeCount + rootCount) + ",\"trace_function_count\":0},";
    out += "\"nodes\":[" + nodes + "],\"edges\":[" + edges + "],\"trace_function_infos\":[],\"trace_tree\":[],"
           "\"samples\":[],\"locations\":[],\"strings\":[";
    for (size_t i = 0; i < strings.size(); ++i) out += (i ? "," : "") + JsonOut::quoted(strings[i]);
    return out + "]}";
}

void takeSnapshot(Host& h, const CallPtr& c) {
    bronze_host::hostDomSweepNow();  // the DOM's unreachable wrappers are not live
    bronze::embed::HeapSnapshot heap;
    if (!bronze::embed::captureHeapSnapshot(heap, /*collectFirst=*/true))
        return h.fail(c, kServerError, "The heap could not be read");
    const std::string text = snapshotJson(heap);
    const Session* s = h.sessionOf(c);
    if (c->flag("reportProgress")) {
        const std::string n = std::to_string(heap.nodes.size());
        h.eventTo(*s, "HeapProfiler.reportHeapSnapshotProgress", "{\"done\":" + n + ",\"total\":" + n + ",\"finished\":true}");
    }
    for (size_t at = 0; at < text.size();) {
        const std::string_view chunk = piece(text, at, kPiece);
        h.eventTo(*s, "HeapProfiler.addHeapSnapshotChunk", "{\"chunk\":" + JsonOut::quoted(chunk) + "}");
        at += chunk.size();
    }
    h.reply(c);
}

}  // namespace

std::string openStream(std::string bytes, bool binary) {
    const std::string handle = "stream" + std::to_string(g_nextStream++);
    g_streams[handle] = {std::move(bytes), 0, binary};
    return handle;
}

void tracingClosed(uint64_t conn) {
    if (!g_tracing || g_tracer != conn) return;
    g_tracing = false;
    bronze_host::dropCapture();
}

void registerTracingMethods(Host& h) {
    h.on("Tracing.start", startTracing);
    h.on("Tracing.end", endTracing);
    h.on("Tracing.getCategories", [](Host& h, const CallPtr& c) { h.reply(c, "{\"categories\":[]}"); });
    h.on("IO.read", readStream);
    h.on("IO.close", [](Host& h, const CallPtr& c) {
        if (g_streams.erase(c->str("handle")) == 0) return h.fail(c, kInvalidParams, "Invalid stream handle");
        h.reply(c);
    });
    h.on("HeapProfiler.takeHeapSnapshot", takeSnapshot);
}

}  // namespace bro::cdp
