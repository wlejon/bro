// `bro.profiler` (docs/profiler-api.js): bronze's sampling profiler
// (bronze/src/embed/embed_profiler.h) started and stopped from script, the
// report of where an app's time goes (profile_capture.h), and heap snapshots
// as bro.table Tables (embed/embed_gc.h). Also the thread registrations that
// decide what a profile can see: the main thread as the realm is built, each
// Worker's thread for its lifetime (ProfilerThreadScope).

#include "bronze_host/host_access.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/profile_capture.h"
#include "bronze_host/slow_run.h"
#include "embed/embed_bind.h"
#include "embed/embed_gc.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_profiler.h"
#include <brotable/api.h>
#include <brotable/table.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace ev = bronze::embed;
namespace rt = bronze::runtime;

namespace {

void startFromOpts(ev::Value optsVal, const char* fnName) {
    double hz = 1000.0;
    std::string threads = "main";
    if (!ev::isUndefined(optsVal)) {
        if (ev::isNull(optsVal) || !ev::isObject(optsVal)) {
            ev::throwTypeError(std::string(fnName) + ": opts must be an object");
        }
        ev::Persistent opts(optsVal);
        ev::Value hzV = ev::getProperty(opts.get(), "hz");
        if (!ev::isUndefined(hzV)) {
            if (!ev::isNumber(hzV) || !(ev::toDouble(hzV) > 0.0)) {
                ev::throwTypeError(std::string(fnName) + ": opts.hz must be > 0");
            }
            hz = ev::toDouble(hzV);
        }
        ev::Value thV = ev::getProperty(opts.get(), "threads");
        if (!ev::isUndefined(thV)) {
            threads = ev::toUtf8(thV);
        }
    }

    rt::ProfilerOptions o;
    o.hz = static_cast<uint32_t>(hz);
    if (threads == "main") {
        o.threads = rt::kProfilerThreadMain;
    } else if (threads == "workers") {
        o.threads = rt::kProfilerThreadWorker;
    } else if (threads == "js") {
        o.threads = rt::kProfilerThreadMain | rt::kProfilerThreadWorker;
    } else if (threads == "all") {
        o.threads = rt::kProfilerThreadMain | rt::kProfilerThreadWorker | rt::kProfilerThreadOther;
        o.processThreads = true;
    } else {
        ev::throwTypeError(
            "bro.profiler.start: threads must be 'main', 'workers', 'js' or 'all', not '" + threads + "'");
    }

    std::string err;
    bro::bronze_host::pauseSlowRunWatch();
    if (!ev::profilerStart(o, &err)) {
        ev::throwError("bro.profiler.start: " + err);
    }
}

ev::Value stopFromOpts(ev::Value optsVal, const char* fnName) {
    bool callers = false;
    bool report = false;
    int32_t top = 40;
    if (!ev::isUndefined(optsVal)) {
        if (ev::isNull(optsVal) || !ev::isObject(optsVal)) {
            ev::throwTypeError(std::string(fnName) + ": opts must be an object");
        }
        ev::Persistent opts(optsVal);
        ev::Value cV = ev::getProperty(opts.get(), "callers");
        if (!ev::isUndefined(cV)) callers = ev::toBool(cV);
        ev::Value rV = ev::getProperty(opts.get(), "report");
        if (!ev::isUndefined(rV)) report = ev::toBool(rV);
        ev::Value topV = ev::getProperty(opts.get(), "top");
        if (!ev::isUndefined(topV)) {
            if (!ev::isNumber(topV) || !(ev::toDouble(topV) > 0.0)) {
                ev::throwTypeError(std::string(fnName) + ": opts.top must be > 0");
            }
            top = static_cast<int32_t>(ev::toDouble(topV));
        }
    }

    rt::ProfilerStopOptions o;
    o.callers = callers;
    o.text = report;
    o.top = static_cast<uint32_t>(top);
    rt::ProfilerResult r;
    std::string err;
    // (A profile of the whole run, or bro-ctl's, is not the script's to end.)
    if (bro::bronze_host::slowRunWatchSampling() || bro::bronze_host::captureRunning() ||
        !ev::profilerStop(o, r, &err)) {
        ev::throwError("bro.profiler.stop: no profile is running");
    }

    ev::ObjectBuilder out;
    out.set("hz", r.hz);
    out.set("durationMs", r.durationMs);
    out.set("samples", r.samples);
    out.set("truncated", r.truncated);

    ev::ArrayBuilder threadsArr;
    for (const rt::ProfilerThread& t : r.threads) {
        ev::ObjectBuilder to;
        to.set("id", t.id);
        to.set("kind", t.kind);
        to.set("name", t.name);
        to.set("samples", t.samples);
        threadsArr.push(to.build());
    }
    out.set("threads", threadsArr.build());

    ev::ArrayBuilder funcsArr;
    for (const rt::ProfilerFunction& f : r.functions) {
        ev::ObjectBuilder fo;
        fo.set("name", f.name);
        fo.set("tier", f.tier);
        fo.set("module", f.module);
        if (!f.file.empty()) {
            fo.set("file", f.file);
            fo.set("line", f.line);
        }
        if (!f.tier1Rejected.empty()) {
            fo.set("tier1Rejected", f.tier1Rejected);
        }
        fo.set("self", f.self);
        fo.set("total", f.total);
        funcsArr.push(fo.build());
    }
    out.set("functions", funcsArr.build());

    if (callers) {
        ev::ArrayBuilder callersArr;
        for (const rt::ProfilerEdge& e : r.edges) {
            ev::ObjectBuilder eo;
            eo.set("caller", e.caller);
            eo.set("callee", e.callee);
            eo.set("count", e.count);
            callersArr.push(eo.build());
        }
        out.set("callers", callersArr.build());
    }
    if (report) {
        out.set("report", r.text);
    }
    return out.build();
}

ev::Value profilerStartFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    startFromOpts(args.empty() ? ev::undefined() : args[0], "bro.profiler.start");
    return ev::undefined();
}

bool profilerRunningGet() {
    return ev::profilerRunning() && !bro::bronze_host::slowRunWatchSampling();
}

ev::Value profilerStopFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    return stopFromOpts(args.empty() ? ev::undefined() : args[0], "bro.profiler.stop");
}

ev::Value profilerProfileFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.empty() || !ev::isFunction(args[0])) {
        ev::throwTypeError("bro.profiler.profile: first argument must be a function");
    }
    ev::Persistent fn(args[0]);
    ev::Persistent opts(args.size() > 1 ? args[1] : ev::undefined());
    startFromOpts(opts.get(), "bro.profiler.profile");
    ev::CallResult cr = ev::call(fn.get(), ev::undefined(), {});
    if (cr.thrown) {
        if (ev::profilerRunning()) {
            rt::ProfilerStopOptions o;
            rt::ProfilerResult r;
            std::string err;
            ev::profilerStop(o, r, &err);
        }
        ev::throwValue(cr.value);
    }
    return stopFromOpts(opts.get(), "bro.profiler.profile");
}

std::string stringOption(ev::Value opts, const char* name, const char* fnName) {
    if (!ev::isObject(opts)) return {};
    ev::Value v = ev::getProperty(opts, name);
    if (ev::isUndefined(v)) return {};
    if (!ev::isString(v)) ev::throwTypeError(std::string(fnName) + ": opts." + name + " must be a string");
    return ev::toUtf8(v);
}

double numberOption(ev::Value opts, const char* name, double fallback, const char* fnName) {
    if (!ev::isObject(opts)) return fallback;
    ev::Value v = ev::getProperty(opts, name);
    if (ev::isUndefined(v)) return fallback;
    if (!ev::isNumber(v) || !(ev::toDouble(v) > 0.0)) {
        ev::throwTypeError(std::string(fnName) + ": opts." + name + " must be > 0");
    }
    return ev::toDouble(v);
}

// `json` parsed, with `text` beside it.
ev::Value reportObject(const std::string& json, const std::string& text) {
    ev::CallResult parsed = ev::parseJson(json);
    if (parsed.thrown) ev::throwValue(parsed.value);
    ev::Persistent obj(parsed.value);
    ev::Persistent said(ev::fromUtf8(text));
    obj.set(ev::setProperty(obj.get(), "text", said.get()));
    return obj.get();
}

bro::bronze_host::ProfileReport readKept(const std::string& path) {
    bro::bronze_host::requirePathAccess(path, false);
    bro::bronze_host::ProfileReport report;
    std::string err;
    if (!bro::bronze_host::readProfileFile(path, report, &err)) ev::throwError("bro.profiler: " + err);
    return report;
}

// bro.profiler.hotspots(body, opts): body run under a profile of the whole
// app, and where the time went (profile_capture.h).
ev::Value profilerHotspotsFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    namespace host = bro::bronze_host;
    constexpr const char* kName = "bro.profiler.hotspots";
    if (args.empty() || !ev::isFunction(args[0])) {
        ev::throwTypeError(std::string(kName) + ": first argument must be a function");
    }
    ev::Persistent fn(args[0]);
    ev::Persistent opts(args.size() > 1 ? args[1] : ev::undefined());
    if (!ev::isUndefined(opts.get()) && !ev::isObject(opts.get())) {
        ev::throwTypeError(std::string(kName) + ": opts must be an object");
    }
    host::ProfileCaptureOptions capture;
    capture.hz = static_cast<uint32_t>(std::min(numberOption(opts.get(), "hz", 1000, kName), 4000.0));
    if (const std::string threads = stringOption(opts.get(), "threads", kName); !threads.empty()) capture.threads = threads;
    if (!host::isProfileThreads(capture.threads)) {
        ev::throwTypeError(std::string(kName) + ": threads must be 'main', 'workers', 'js' or 'all', not '" +
                           capture.threads + "'");
    }
    capture.label = stringOption(opts.get(), "label", kName);
    const size_t top = static_cast<size_t>(std::clamp(numberOption(opts.get(), "top", 15, kName), 1.0, 200.0));
    const std::string json = stringOption(opts.get(), "json", kName);
    const std::string trace = stringOption(opts.get(), "trace", kName);
    const std::string against = stringOption(opts.get(), "against", kName);
    if (!json.empty()) host::requirePathAccess(json, true);
    if (!trace.empty()) host::requirePathAccess(trace, true);
    host::ProfileReport before;
    if (!against.empty()) before = readKept(against);

    std::string err;
    if (!host::startCapture(capture, host::hostEngine(), &err)) ev::throwError(std::string(kName) + ": " + err);
    ev::CallResult ran = ev::call(fn.get(), ev::undefined(), {});
    if (ran.thrown) {
        ev::Persistent thrown(ran.value);
        host::dropCapture();
        ev::throwValue(thrown.get());
    }
    host::CapturedProfile profile;
    if (!host::finishCapture(!trace.empty(), profile, &err) ||
        (!json.empty() && !host::writeProfileFile(json, host::profileJson(profile.report), &err)) ||
        (!trace.empty() && !host::writeProfileFile(trace, profile.trace, &err))) {
        ev::throwError(std::string(kName) + ": " + err);
    }
    std::string text = host::profileText(profile.report, top);
    if (against.empty()) return reportObject(host::profileJson(profile.report), text);

    const host::ProfileComparison change = host::compareProfiles(before, profile.report);
    const std::string changeText = host::comparisonText(change);
    ev::Persistent out(reportObject(host::profileJson(profile.report), text + "\n" + changeText));
    ev::Persistent comparison(reportObject(host::comparisonJson(change), changeText));
    out.set(ev::setProperty(out.get(), "comparison", comparison.get()));
    return out.get();
}

// A profile given to compare(): the path of a kept one, or a report object.
bro::bronze_host::ProfileReport reportOf(ev::Value v) {
    if (ev::isString(v)) return readKept(ev::toUtf8(v));
    bro::bronze_host::ProfileReport report;
    if (ev::isObject(v)) {
        ev::Persistent obj(v);
        ev::Persistent json(ev::globalValue("JSON").value);
        const ev::Value stringify = ev::getProperty(json.get(), "stringify");
        const ev::Value arg = obj.get();
        const ev::CallResult r = ev::call(stringify, json.get(), std::span<const ev::Value>(&arg, 1));
        if (r.thrown) ev::throwValue(r.value);
        if (ev::isString(r.value) && bro::bronze_host::readProfileJson(ev::toUtf8(r.value), report, nullptr)) return report;
    }
    ev::throwTypeError("bro.profiler.compare: each profile is a hotspots() report or the path of a kept one's JSON");
}

ev::Value profilerCompareFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (args.size() < 2) ev::throwTypeError("bro.profiler.compare: needs the earlier profile and the later one");
    ev::Persistent after(args[1]);
    const bro::bronze_host::ProfileReport a = reportOf(args[0]);
    const bro::bronze_host::ProfileReport b = reportOf(after.get());
    const bro::bronze_host::ProfileComparison change = bro::bronze_host::compareProfiles(a, b);
    return reportObject(bro::bronze_host::comparisonJson(change), bro::bronze_host::comparisonText(change));
}

// bro.profiler.heapSnapshot(opts): the JS heap as two bro.table Tables, one
// row per object and one per reference, with totals. The DOM's unreachable
// wrappers are swept first (sweepDom, default: collect) so they are not
// counted as live.
ev::Value profilerHeapSnapshotFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    using namespace brotable;
    bool collect = true;
    bool sweepDom = true;
    bool hasSweepArg = false;
    if (!args.empty() && ev::isObject(args[0])) {
        ev::Value cv = ev::getProperty(args[0], "collect");
        if (!ev::isUndefined(cv)) collect = ev::toBool(cv);
        ev::Value sv = ev::getProperty(args[0], "sweepDom");
        if (!ev::isUndefined(sv)) {
            sweepDom = ev::toBool(sv);
            hasSweepArg = true;
        }
    }
    if (!hasSweepArg) sweepDom = collect;

    const auto t0 = std::chrono::steady_clock::now();
    if (sweepDom) bro::bronze_host::hostDomSweepNow();
    ev::HeapSnapshot hs;
    if (!ev::captureHeapSnapshot(hs, collect)) {
        return ev::throwError("bro.profiler.heapSnapshot: snapshot capture failed");
    }
    const double captureMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    auto nodesTbl = std::make_shared<Table>(std::vector<ColumnDef>{
        {"id", ColType::I32},
        {"addr", ColType::U64},
        {"kind", ColType::I32},
        {"kind_name", ColType::String},
        {"label", ColType::String},
        {"gen", ColType::I32},
        {"self_bytes", ColType::F32},
        {"external_bytes", ColType::F32},
        {"total_bytes", ColType::F32},
    });

    double totalSelfBytes = 0.0;
    std::array<ScalarValue, 9> nrow;
    for (const auto& n : hs.nodes) {
        const double sb = static_cast<double>(n.selfBytes);
        const double eb = static_cast<double>(n.externalBytes);
        totalSelfBytes += sb;
        nrow[0] = ScalarValue::makeI32(static_cast<int32_t>(n.id));
        nrow[1] = ScalarValue::makeU64(n.addr);
        nrow[2] = ScalarValue::makeI32(static_cast<int32_t>(n.kind));
        nrow[3] = ScalarValue::makeString(n.kindName);
        nrow[4] = ScalarValue::makeString(n.label);
        nrow[5] = ScalarValue::makeI32(static_cast<int32_t>(n.gen));
        nrow[6] = ScalarValue::makeF32(static_cast<float>(sb));
        nrow[7] = ScalarValue::makeF32(static_cast<float>(eb));
        nrow[8] = ScalarValue::makeF32(static_cast<float>(sb + eb));
        nodesTbl->appendRow(nrow);
    }

    auto edgesTbl = std::make_shared<Table>(std::vector<ColumnDef>{
        {"src", ColType::I32},
        {"dst", ColType::I32},
        {"kind", ColType::I32},
        {"weight", ColType::F32},
    });
    const size_t nEdges = hs.edges.size();
    if (nEdges > 0) {
        std::vector<int32_t> eSrc(nEdges), eDst(nEdges), eKind(nEdges);
        std::vector<float> eWeight(nEdges, 1.0f);
        for (size_t i = 0; i < nEdges; ++i) {
            eSrc[i] = static_cast<int32_t>(hs.edges[i].src);
            eDst[i] = static_cast<int32_t>(hs.edges[i].dst);
            eKind[i] = static_cast<int32_t>(hs.edges[i].kind);
        }
        const void* ptrs[4] = {eSrc.data(), eDst.data(), eKind.data(), eWeight.data()};
        edgesTbl->appendTypedBatch(static_cast<uint32_t>(nEdges), ptrs);
    }

    ev::Persistent nodesVal(brotable::api::wrapTable(std::move(nodesTbl)));
    ev::Persistent edgesVal(brotable::api::wrapTable(std::move(edgesTbl)));

    ev::ObjectBuilder stObj;
    stObj.set("nodeCount", ev::fromDouble(static_cast<double>(hs.nodes.size())));
    stObj.set("edgeCount", ev::fromDouble(static_cast<double>(hs.edges.size())));
    stObj.set("totalSelfBytes", ev::fromDouble(totalSelfBytes));
    stObj.set("externalBytes", ev::fromDouble(static_cast<double>(hs.externalBytes)));
    stObj.set("youngUsedBytes", ev::fromDouble(static_cast<double>(hs.youngUsedBytes)));
    stObj.set("oldUsedBytes", ev::fromDouble(static_cast<double>(hs.oldUsedBytes)));
    stObj.set("committedBytes", ev::fromDouble(static_cast<double>(hs.committedBytes)));
    stObj.set("collectionCount", ev::fromDouble(static_cast<double>(hs.collectionCount)));
    stObj.set("captureMs", ev::fromDouble(captureMs));
    ev::Persistent statsVal(stObj.get());

    ev::ObjectBuilder ob;
    ob.set("nodes", nodesVal.get());
    ob.set("edges", edgesVal.get());
    ob.set("stats", statsVal.get());
    return ob.get();
}

}  // namespace

namespace bro::bronze_host {

void installProfilerApi(ev::Value broRoot) {
    ev::Persistent root(broRoot);
    ev::Value profilerObj = ev::getProperty(root.get(), "profiler");
    if (!ev::isObject(profilerObj)) return;
    ev::bindNamespace(profilerObj, "bro.profiler")
        .rawFn("start", 1, &profilerStartFn)
        .prop<&profilerRunningGet>("running")
        .rawFn("stop", 1, &profilerStopFn)
        .rawFn("profile", 2, &profilerProfileFn)
        .rawFn("hotspots", 2, &profilerHotspotsFn)
        .rawFn("compare", 2, &profilerCompareFn)
        .rawFn("heapSnapshot", 1, &profilerHeapSnapshotFn);
}

void registerProfilerMainThread() { ev::profilerRegisterThread(rt::kProfilerThreadMain, "main"); }

ProfilerThreadScope::ProfilerThreadScope(const std::string& name) {
    ev::profilerRegisterThread(rt::kProfilerThreadWorker, name);
}

ProfilerThreadScope::~ProfilerThreadScope() { ev::profilerUnregisterThread(); }

}  // namespace bro::bronze_host
