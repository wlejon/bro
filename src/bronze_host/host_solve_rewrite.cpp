#include "bronze_host/host_solve.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "check/aot_roundtrip.h"
#include "check/cegis_superopt.h"
#include "check/js_source_rewriter.h"

#include <sstream>

namespace bro::bronze_host {
namespace {

int32_t jsNumToInt32(double d) {
    if (!std::isfinite(d)) return 0;
    if (d <= static_cast<double>(INT32_MIN)) return INT32_MIN;
    if (d >= static_cast<double>(INT32_MAX)) return INT32_MAX;
    return static_cast<int32_t>(std::trunc(d));
}

bool extractFnOrString(Value val, std::string& outSrc, std::string& outErr) {
    if (val.isString()) {
        outSrc = ev::toUtf8(val);
        return !outSrc.empty();
    }
    if (!ev::isFunction(val) && !ev::isObject(val)) {
        outErr = "expected a JavaScript function or source string";
        return false;
    }
    ev::Persistent fnObj(val);
    Value toStringFn = ev::getProperty(fnObj.get(), "toString");
    if (!ev::isFunction(toStringFn)) {
        outErr = "target does not provide Function.prototype.toString()";
        return false;
    }
    ev::Persistent toStrRoot(toStringFn);
    auto cr = ev::call(toStrRoot.get(), fnObj.get(), {});
    if (cr.thrown || !cr.value.isString()) {
        outErr = "failed to extract function source via toString()";
        return false;
    }
    outSrc = methodSourceAsFunction(ev::toUtf8(cr.value));
    if (outSrc.find("[native code]") != std::string::npos) {
        outErr = "cannot rewrite native C++ function without JS source";
        return false;
    }
    return true;
}

Value buildSuperoptStatsJsObject(const bronze::check::CegisSuperoptStats& st) {
    ObjectBuilder obj;
    obj.set("candidatesGenerated", ev::fromDouble(static_cast<double>(st.candidatesGenerated)));
    obj.set("candidatesTested", ev::fromDouble(static_cast<double>(st.candidatesTested)));
    obj.set("concretePruned", ev::fromDouble(static_cast<double>(st.concretePruned)));
    obj.set("smtQueries", ev::fromDouble(static_cast<double>(st.smtQueries)));
    obj.set("counterexamplesFound", ev::fromDouble(static_cast<double>(st.counterexamplesFound)));
    obj.set("seedVectorCount", ev::fromDouble(static_cast<double>(st.seedVectorCount)));
    obj.set("finalVectorCount", ev::fromDouble(static_cast<double>(st.finalVectorCount)));
    obj.set("costBefore", ev::fromDouble(static_cast<double>(st.costBefore)));
    obj.set("costAfter", ev::fromDouble(static_cast<double>(st.costAfter)));
    obj.set("elapsedMs", ev::fromDouble(st.elapsedMs));
    return obj.get();
}

// #142: bro.superoptimize(fnOrSource, opts)
Value jsBroSuperoptimize(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return ev::throwError("bro.superoptimize(fn, opts): missing function or source string");
    }
    std::string src, err;
    if (!extractFnOrString(args[0], src, err)) {
        return ev::throwError(("bro.superoptimize: " + err).c_str());
    }

    bronze::check::CegisSuperoptOptions opts;
    if (hasArg(args, 1) && ev::isObject(args[1])) {
        ev::Persistent oRoot(args[1]);
        Value dMinV = ev::getProperty(oRoot.get(), "domainMin");
        if (dMinV.isNumber()) opts.domainMin = jsNumToInt32(dMinV.asNumber());
        Value dMaxV = ev::getProperty(oRoot.get(), "domainMax");
        if (dMaxV.isNumber()) opts.domainMax = jsNumToInt32(dMaxV.asNumber());
        Value maxC = ev::getProperty(oRoot.get(), "maxCandidates");
        if (maxC.isNumber() && maxC.asNumber() > 0) {
            opts.maxCandidates = satCast<uint32_t>(maxC.asNumber());
        }
    }

    auto res = bronze::check::superoptimizeJsFunction(src, opts);

    ObjectBuilder out;
    out.set("verified", ev::fromBool(res.verified));
    out.set("optimized", ev::fromBool(res.optimized));
    ev::Persistent fnStr(ev::fromUtf8(res.functionName));
    out.set("functionName", fnStr.get());
    ev::Persistent origStr(ev::fromUtf8(res.originalSource));
    out.set("originalSource", origStr.get());
    ev::Persistent exprStr(ev::fromUtf8(res.synthesizedExpression));
    out.set("synthesizedExpression", exprStr.get());
    ev::Persistent optStr(ev::fromUtf8(res.optimizedSource));
    out.set("optimizedSource", optStr.get());
    ev::Persistent ruleStr(ev::fromUtf8(res.ruleDescription));
    out.set("ruleDescription", ruleStr.get());
    ev::Persistent certStr(ev::fromUtf8(res.certificateHash));
    out.set("certificateHash", certStr.get());
    ev::Persistent sumStr(ev::fromUtf8(res.summary));
    out.set("summary", sumStr.get());
    out.set("stats", buildSuperoptStatsJsObject(res.stats));
    return out.get();
}

// #143: bro.rewriteSource(fnOrSource, opts)
Value jsBroRewriteSource(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return ev::throwError("bro.rewriteSource(source, opts): missing source or function");
    }
    std::string src, err;
    if (!extractFnOrString(args[0], src, err)) {
        return ev::throwError(("bro.rewriteSource: " + err).c_str());
    }

    bronze::check::JsRewriteOptions opts;
    if (hasArg(args, 1) && ev::isObject(args[1])) {
        ev::Persistent oRoot(args[1]);
        Value dMinV = ev::getProperty(oRoot.get(), "domainMin");
        if (dMinV.isNumber()) opts.domainMin = jsNumToInt32(dMinV.asNumber());
        Value dMaxV = ev::getProperty(oRoot.get(), "domainMax");
        if (dMaxV.isNumber()) opts.domainMax = jsNumToInt32(dMaxV.asNumber());
        Value reqProof = ev::getProperty(oRoot.get(), "requireFormalProof");
        if (reqProof.isBool()) opts.requireFormalProof = reqProof.asBool();
        Value egV = ev::getProperty(oRoot.get(), "enableEGraph");
        if (egV.isBool()) opts.enableEGraph = egV.asBool();
        Value aotV = ev::getProperty(oRoot.get(), "enableAotRoundtrip");
        if (aotV.isBool()) opts.enableAotRoundtrip = aotV.asBool();
        Value gaV = ev::getProperty(oRoot.get(), "enableGuardAbduction");
        if (gaV.isBool()) opts.enableGuardAbduction = gaV.asBool();
    }

    auto rep = bronze::check::rewriteJsSource(src, opts);

    ObjectBuilder out;
    ev::Persistent origStr(ev::fromUtf8(rep.originalSource));
    out.set("originalSource", origStr.get());
    ev::Persistent rewStr(ev::fromUtf8(rep.rewrittenSource));
    out.set("rewrittenSource", rewStr.get());
    ev::Persistent diffStr(ev::fromUtf8(rep.unifiedDiff));
    out.set("unifiedDiff", diffStr.get());
    out.set("bytesBefore", ev::fromDouble(static_cast<double>(rep.bytesBefore)));
    out.set("bytesAfter", ev::fromDouble(static_cast<double>(rep.bytesAfter)));
    out.set("estimatedOpsBefore", ev::fromDouble(static_cast<double>(rep.estimatedOpsBefore)));
    out.set("estimatedOpsAfter", ev::fromDouble(static_cast<double>(rep.estimatedOpsAfter)));
    out.set("allProvenEquivalent", ev::fromBool(rep.allProvenEquivalent));
    ev::Persistent certStr(ev::fromUtf8(rep.certificateHash));
    out.set("certificateHash", certStr.get());
    ev::Persistent sumStr(ev::fromUtf8(rep.summary));
    out.set("summary", sumStr.get());
    out.set("cegisStats", buildSuperoptStatsJsObject(rep.cegisStats));

    Value rewritesArr = hostArrayOf(rep.rewrites.size(), [&](size_t i) -> Value {
        const auto& h = rep.rewrites[i];
        ObjectBuilder item;
        ev::Persistent fnV(ev::fromUtf8(h.functionName));
        item.set("functionName", fnV.get());
        ev::Persistent rnV(ev::fromUtf8(h.ruleName));
        item.set("ruleName", rnV.get());
        ev::Persistent descV(ev::fromUtf8(h.description));
        item.set("description", descV.get());
        ev::Persistent befV(ev::fromUtf8(h.beforeSnippet));
        item.set("beforeSnippet", befV.get());
        ev::Persistent aftV(ev::fromUtf8(h.afterSnippet));
        item.set("afterSnippet", aftV.get());
        item.set("provenEquivalent", ev::fromBool(h.provenEquivalent));
        ev::Persistent chV(ev::fromUtf8(h.certificateHash));
        item.set("certificateHash", chV.get());
        return item.get();
    });
    out.set("rewrites", rewritesArr);
    return out.get();
}

void parseSelfOptimizeOptions(Value optArg, bronze::check::AotRoundtripOptions& opts) {
    if (!ev::isObject(optArg)) return;
    ev::Persistent oRoot(optArg);
    Value dMinV = ev::getProperty(oRoot.get(), "domainMin");
    if (dMinV.isUndefined()) dMinV = ev::getProperty(oRoot.get(), "min");
    if (dMinV.isNumber()) opts.domainMin = jsNumToInt32(dMinV.asNumber());

    Value dMaxV = ev::getProperty(oRoot.get(), "domainMax");
    if (dMaxV.isUndefined()) dMaxV = ev::getProperty(oRoot.get(), "max");
    if (dMaxV.isNumber()) opts.domainMax = jsNumToInt32(dMaxV.asNumber());

    Value aotV = ev::getProperty(oRoot.get(), "enableAotIlPass");
    if (aotV.isBool()) opts.enableAotIlPass = aotV.asBool();
    Value egV = ev::getProperty(oRoot.get(), "enableEGraph");
    if (egV.isBool()) opts.enableEGraph = egV.asBool();
    Value cegisV = ev::getProperty(oRoot.get(), "enableCegis");
    if (cegisV.isBool()) opts.enableCegis = cegisV.asBool();
    Value gaV = ev::getProperty(oRoot.get(), "enableGuardAbduction");
    if (gaV.isBool()) opts.enableGuardAbduction = gaV.asBool();
    Value reqProof = ev::getProperty(oRoot.get(), "requireFormalProof");
    if (reqProof.isBool()) opts.requireFormalProof = reqProof.asBool();
}

Value buildSelfOptimizedCallable(const bronze::check::AotRoundtripResult& res,
                                 Value origFnVal,
                                 int32_t domMin,
                                 int32_t domMax) {
    ev::Persistent callable;
    if (res.verified && res.optimized && !res.optimizedSource.empty()) {
        auto ctor = ev::globalValue("Function");
        if (ctor.found && ev::isFunction(ctor.value)) {
            std::ostringstream js;
            js << "const __opt = (" << res.optimizedSource << ");\n";
            js << "return function " << (res.functionName.empty() ? "selfOptimizedFn" : res.functionName) << "() {\n";
            js << "  if (arguments.length >= " << res.paramNames.size();
            for (size_t i = 0; i < res.paramNames.size(); ++i) {
                js << " && typeof arguments[" << i << "] === 'number'"
                   << " && (arguments[" << i << "] | 0) === arguments[" << i << "]"
                   << " && !Object.is(arguments[" << i << "], -0)"
                   << " && arguments[" << i << "] >= " << domMin
                   << " && arguments[" << i << "] <= " << domMax;
            }
            js << ") {\n    return __opt.apply(this, arguments);\n  }\n";
            js << "  return __fallback ? __fallback.apply(this, arguments) : __opt.apply(this, arguments);\n";
            js << "};\n";

            ev::Persistent pParam(ev::fromUtf8("__fallback"));
            ev::Persistent pBody(ev::fromUtf8(js.str()));
            Value ctorArgs[2] = {pParam.get(), pBody.get()};
            ev::CallResult factoryCr = ev::construct(ctor.value, std::span<const Value>(ctorArgs, 2));
            if (!factoryCr.thrown && ev::isFunction(factoryCr.value)) {
                ev::Persistent factoryFn(factoryCr.value);
                Value fbArg[1] = {ev::isFunction(origFnVal) ? origFnVal : ev::null()};
                ev::CallResult invokeCr = ev::call(factoryFn.get(), ev::undefined(),
                                                   std::span<const Value>(fbArg, 1));
                if (!invokeCr.thrown && ev::isFunction(invokeCr.value)) {
                    callable.set(invokeCr.value);
                }
            }
        }
    }
    if (!ev::isFunction(callable.get())) {
        auto origHolder = makeDeferredPersistent(origFnVal);
        callable.set(ev::makeFunction(
            [origHolder](Value thisVal, std::span<const Value> callArgs) -> Value {
                if (ev::isFunction(origHolder->get())) {
                    ev::CallResult cr = ev::call(origHolder->get(), thisVal, callArgs);
                    if (cr.thrown) return ev::throwValue(cr.value);
                    return cr.value;
                }
                return ev::undefined();
            },
            1, "selfOptimizedFn"));
    }

    callable.set(ev::setProperty(callable.get(), "verified", ev::fromBool(res.verified)));
    callable.set(ev::setProperty(callable.get(), "provenEquivalent", ev::fromBool(res.verified)));
    callable.set(ev::setProperty(callable.get(), "optimized", ev::fromBool(res.optimized)));
    callable.set(ev::setProperty(callable.get(), "guarded", ev::fromBool(res.guarded)));
    callable.set(ev::setProperty(callable.get(), "opsBefore", ev::fromDouble(static_cast<double>(res.opsBefore))));
    callable.set(ev::setProperty(callable.get(), "opsAfter", ev::fromDouble(static_cast<double>(res.opsAfter))));
    auto setStr = [&](const char* k, const std::string& v) {
        ev::Persistent sv(ev::fromUtf8(v));
        callable.set(ev::setProperty(callable.get(), k, sv.get()));
    };
    setStr("functionName", res.functionName);
    setStr("guardExpression", res.guardExpression);
    setStr("fastSource", res.fastSource);
    setStr("guardedSource", res.guardedSource);
    setStr("originalSource", res.originalSource);
    setStr("optimizedSource", res.optimizedSource);
    setStr("ruleName", res.ruleName);
    setStr("certificateHash", res.certificateHash);
    setStr("summary", res.summary);
    return callable.get();
}

Value jsBroSelfOptimize(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return ev::throwError("bro.selfOptimize(fn, opts): missing function or source");
    }
    std::string src, err;
    if (!extractFnOrString(args[0], src, err)) {
        return ev::throwError(("bro.selfOptimize: " + err).c_str());
    }
    bronze::check::AotRoundtripOptions opts;
    if (hasArg(args, 1)) parseSelfOptimizeOptions(args[1], opts);

    auto res = bronze::check::aotRoundtripOptimize(src, opts);
    return buildSelfOptimizedCallable(res, args[0], opts.domainMin, opts.domainMax);
}

Value jsBroSelfOptimizeAsync(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        ev::Persistent p(ev::createPromise());
        ev::Persistent e(ev::fromUtf8("bro.selfOptimizeAsync(fn, opts): missing function or source"));
        ev::rejectPromise(p.get(), e.get());
        return p.get();
    }
    std::string src, err;
    if (!extractFnOrString(args[0], src, err)) {
        ev::Persistent p(ev::createPromise());
        ev::Persistent e(ev::fromUtf8("bro.selfOptimizeAsync: " + err));
        ev::rejectPromise(p.get(), e.get());
        return p.get();
    }
    bronze::check::AotRoundtripOptions opts;
    if (hasArg(args, 1)) parseSelfOptimizeOptions(args[1], opts);
    auto origFnRoot = std::make_shared<ev::Persistent>(args[0]);

    return launchCustomSolveAsync([src = std::move(src), opts, origFnRoot]() -> AsyncResultBuilder {
        auto res = bronze::check::aotRoundtripOptimize(src, opts);
        return [res = std::move(res), origFnRoot, opts](std::string&) -> Value {
            return buildSelfOptimizedCallable(res, origFnRoot->get(), opts.domainMin, opts.domainMax);
        };
    });
}

}  // namespace

void attachBroRewriteApis(Value broObj) {
    if (!ev::isObject(broObj)) return;
    ev::Persistent broRoot(broObj);
    ObjectBuilder bro(broRoot.get());
    bro.def("superoptimize", 2, jsBroSuperoptimize);
    bro.def("rewriteSource", 2, jsBroRewriteSource);
    bro.def("selfOptimize", 2, jsBroSelfOptimize);
    bro.def("selfOptimizeAsync", 2, jsBroSelfOptimizeAsync);
}

}  // namespace bro::bronze_host
