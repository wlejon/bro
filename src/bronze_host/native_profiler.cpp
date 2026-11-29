// `bro.profiler` (docs/profiler-api.js): bronze's sampling profiler
// (bronze/src/embed/embed_profiler.h) started and stopped from script. Also
// the thread registrations that decide what a profile can see: the main thread
// as the realm is built, each Worker's thread for its lifetime
// (ProfilerThreadScope).

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_natives.h"
#include "embed/embed_bind.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_profiler.h"

#include <string>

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
    if (!ev::profilerStop(o, r, &err)) {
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
    return ev::profilerRunning();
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
        .rawFn("profile", 2, &profilerProfileFn);
}

void registerProfilerMainThread() { ev::profilerRegisterThread(rt::kProfilerThreadMain, "main"); }

ProfilerThreadScope::ProfilerThreadScope(const std::string& name) {
    ev::profilerRegisterThread(rt::kProfilerThreadWorker, name);
}

ProfilerThreadScope::~ProfilerThreadScope() { ev::profilerUnregisterThread(); }

}  // namespace bro::bronze_host
