// A ProfileReport as JSON and back (docs/profiler-api.js, "THE REPORT").

#include "bronze_host/profile_report.h"

#include "util/json_in.h"
#include "util/json_out.h"

#include <filesystem>
#include <fstream>
#include <iterator>

namespace bro::bronze_host {
namespace {

using util::JsonOut;
using util::JsonValue;
using Named = std::vector<std::pair<std::string, double>>;

void writeNamed(JsonOut& j, const char* key, const Named& list) {
    j.key(key).beginArray();
    for (const auto& [name, ms] : list) {
        j.beginObject();
        j.key("name").string(name);
        j.key("ms").number(ms);
        j.endObject();
    }
    j.endArray();
}

void writePasses(JsonOut& j, const char* key, const std::vector<ProfileReport::GpuPass>& list) {
    j.key(key).beginArray();
    for (const auto& p : list) {
        j.beginObject();
        j.key("name").string(p.name);
        j.key("ms").number(p.ms, 4);
        j.endObject();
    }
    j.endArray();
}

Named readNamed(const JsonValue& v) {
    Named out;
    for (const JsonValue& e : v.array) out.emplace_back(e.get("name").string, e.get("ms").number);
    return out;
}

std::vector<ProfileReport::GpuPass> readPasses(const JsonValue& v) {
    std::vector<ProfileReport::GpuPass> out;
    for (const JsonValue& e : v.array) out.push_back({e.get("name").string, e.get("ms").number});
    return out;
}

uint32_t count(const JsonValue& v) { return v.number > 0 ? static_cast<uint32_t>(v.number) : 0; }

} // namespace

std::string profileJson(const ProfileReport& p) {
    JsonOut j;
    j.beginObject();
    j.key("broProfile").integer(1);
    j.key("label").string(p.label);
    j.key("durationMs").number(p.durationMs);
    j.key("hz").integer(p.hz);
    j.key("sampleMs").number(p.sampleMs, 5);
    j.key("samples").integer(static_cast<int64_t>(p.samples));
    j.key("truncated").boolean(p.truncated);
    j.key("about").string(p.about);
    j.key("busyMs").number(p.busyMs);
    j.key("waitMs").number(p.waitMs);
    j.key("idleMs").number(p.idleMs);

    j.key("frames").beginObject();
    j.key("count").integer(static_cast<int64_t>(p.frames.count));
    j.key("meanMs").number(p.frames.meanMs);
    j.key("p95Ms").number(p.frames.p95Ms);
    j.key("maxMs").number(p.frames.maxMs);
    j.endObject();

    j.key("phases").beginArray();
    for (const auto& x : p.phases) {
        j.beginObject();
        j.key("name").string(x.name);
        j.key("ms").number(x.ms);
        j.key("waitMs").number(x.waitMs);
        writeNamed(j, "top", x.top);
        j.endObject();
    }
    j.endArray();

    j.key("functions").beginArray();
    for (const auto& f : p.functions) {
        j.beginObject();
        j.key("name").string(f.name);
        j.key("kind").string(f.kind);
        if (f.kind == "js") {
            j.key("file").string(f.file);
            j.key("line").integer(f.line);
            j.key("tiers").string(f.tiers);
        } else {
            j.key("module").string(f.module);
        }
        if (!f.note.empty()) j.key("note").string(f.note);
        j.key("selfMs").number(f.selfMs);
        j.key("totalMs").number(f.totalMs);
        j.endObject();
    }
    j.endArray();

    j.key("lines").beginArray();
    for (const auto& l : p.lines) {
        j.beginObject();
        j.key("file").string(l.file);
        j.key("line").integer(l.line);
        j.key("function").string(l.function);
        j.key("source").string(l.source);
        j.key("ms").number(l.ms);
        j.key("engineMs").number(l.engineMs);
        j.endObject();
    }
    j.endArray();

    j.key("paths").beginArray();
    for (const auto& x : p.paths) {
        j.beginObject();
        j.key("depth").integer(x.depth);
        j.key("frames").beginArray();
        for (const std::string& f : x.frames) j.string(f);
        j.endArray();
        j.key("totalMs").number(x.totalMs);
        j.key("selfMs").number(x.selfMs);
        j.endObject();
    }
    j.endArray();

    j.key("waits").beginArray();
    for (const auto& w : p.waits) {
        j.beginObject();
        j.key("name").string(w.name);
        j.key("ms").number(w.ms);
        j.endObject();
    }
    j.endArray();

    j.key("threads").beginArray();
    for (const auto& t : p.threads) {
        j.beginObject();
        j.key("id").integer(t.id);
        j.key("kind").string(t.kind);
        j.key("name").string(t.name);
        j.key("busyMs").number(t.busyMs);
        j.key("waitMs").number(t.waitMs);
        writeNamed(j, "top", t.top);
        j.endObject();
    }
    j.endArray();

    if (p.gpu.known()) {
        j.key("gpu").beginObject();
        j.key("renders").integer(p.gpu.renders);
        j.key("meanMs").number(p.gpu.meanMs, 4);
        j.key("maxMs").number(p.gpu.maxMs, 4);
        j.key("presentMs").number(p.gpu.presentMs, 4);
        writePasses(j, "passes", p.gpu.passes);
        writePasses(j, "compute", p.gpu.compute);
        j.key("kernels").beginArray();
        for (const auto& k : p.gpu.kernels) {
            j.beginObject();
            j.key("name").string(k.name);
            j.key("ms").number(k.ms, 4);
            j.key("dispatches").integer(k.dispatches);
            j.endObject();
        }
        j.endArray();
        j.endObject();
    }
    j.endObject();
    return j.take();
}

bool readProfileJson(const std::string& text, ProfileReport& out, std::string* error) {
    JsonValue v;
    if (!util::parseJson(text, v, error)) return false;
    if (v.get("broProfile").number != 1) {
        if (error) *error = "not a bro profile (bro-headless --profile <out>.json writes one)";
        return false;
    }
    out = ProfileReport{};
    out.label = v.get("label").string;
    out.durationMs = v.get("durationMs").number;
    out.hz = count(v.get("hz"));
    out.sampleMs = v.get("sampleMs").number;
    out.samples = static_cast<uint64_t>(v.get("samples").number);
    out.truncated = v.get("truncated").boolean;
    out.about = v.get("about").string;
    out.busyMs = v.get("busyMs").number;
    out.waitMs = v.get("waitMs").number;
    out.idleMs = v.get("idleMs").number;
    const JsonValue& frames = v.get("frames");
    out.frames.count = static_cast<uint64_t>(frames.get("count").number);
    out.frames.meanMs = frames.get("meanMs").number;
    out.frames.p95Ms = frames.get("p95Ms").number;
    out.frames.maxMs = frames.get("maxMs").number;

    for (const JsonValue& e : v.get("phases").array) {
        out.phases.push_back({e.get("name").string, e.get("ms").number, e.get("waitMs").number, readNamed(e.get("top"))});
    }
    for (const JsonValue& e : v.get("functions").array) {
        ProfileReport::Function f;
        f.name = e.get("name").string;
        f.kind = e.get("kind").string;
        f.module = e.get("module").string;
        f.file = e.get("file").string;
        f.line = count(e.get("line"));
        f.tiers = e.get("tiers").string;
        f.note = e.get("note").string;
        f.selfMs = e.get("selfMs").number;
        f.totalMs = e.get("totalMs").number;
        out.functions.push_back(std::move(f));
    }
    for (const JsonValue& e : v.get("lines").array) {
        ProfileReport::Line l;
        l.file = e.get("file").string;
        l.line = count(e.get("line"));
        l.function = e.get("function").string;
        l.source = e.get("source").string;
        l.ms = e.get("ms").number;
        l.engineMs = e.get("engineMs").number;
        out.lines.push_back(std::move(l));
    }
    for (const JsonValue& e : v.get("paths").array) {
        ProfileReport::Path x;
        x.depth = count(e.get("depth"));
        for (const JsonValue& f : e.get("frames").array) x.frames.push_back(f.string);
        x.totalMs = e.get("totalMs").number;
        x.selfMs = e.get("selfMs").number;
        out.paths.push_back(std::move(x));
    }
    for (const JsonValue& e : v.get("waits").array) out.waits.push_back({e.get("name").string, e.get("ms").number});
    for (const JsonValue& e : v.get("threads").array) {
        ProfileReport::Thread t;
        t.id = count(e.get("id"));
        t.kind = e.get("kind").string;
        t.name = e.get("name").string;
        t.busyMs = e.get("busyMs").number;
        t.waitMs = e.get("waitMs").number;
        t.top = readNamed(e.get("top"));
        out.threads.push_back(std::move(t));
    }
    if (const JsonValue* gpu = v.find("gpu")) {
        out.gpu.renders = count(gpu->get("renders"));
        out.gpu.meanMs = gpu->get("meanMs").number;
        out.gpu.maxMs = gpu->get("maxMs").number;
        out.gpu.presentMs = gpu->get("presentMs").number;
        out.gpu.passes = readPasses(gpu->get("passes"));
        out.gpu.compute = readPasses(gpu->get("compute"));
        for (const JsonValue& e : gpu->get("kernels").array) {
            out.gpu.kernels.push_back({e.get("name").string, e.get("ms").number, count(e.get("dispatches"))});
        }
    }
    return true;
}

bool readProfileFile(const std::string& path, ProfileReport& out, std::string* error) {
    std::ifstream in(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    if (!in) {
        if (error) *error = "could not read " + path;
        return false;
    }
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    std::string why;
    if (readProfileJson(text, out, &why)) return true;
    if (error) *error = path + ": " + why;
    return false;
}

std::string comparisonJson(const ProfileComparison& c) {
    JsonOut j;
    j.beginObject();
    j.key("per").string(c.per);
    j.key("beforeMs").number(c.beforeMs, 4);
    j.key("afterMs").number(c.afterMs, 4);
    if (c.beforeGpuMs >= 0 && c.afterGpuMs >= 0) {
        j.key("beforeGpuMs").number(c.beforeGpuMs, 4);
        j.key("afterGpuMs").number(c.afterGpuMs, 4);
    }
    for (const auto& [key, rows] : {std::pair{"slower", &c.slower}, std::pair{"faster", &c.faster}}) {
        j.key(key).beginArray();
        for (const ProfileComparison::Row& r : *rows) {
            j.beginObject();
            j.key("what").string(r.what);
            j.key("name").string(r.name);
            j.key("beforeMs").number(r.beforeMs, 4);
            j.key("afterMs").number(r.afterMs, 4);
            j.key("deltaMs").number(r.deltaMs(), 4);
            j.key("noiseMs").number(r.noiseMs, 4);
            j.endObject();
        }
        j.endArray();
    }
    j.endObject();
    return j.take();
}

} // namespace bro::bronze_host
