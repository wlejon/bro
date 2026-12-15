#include "bronze_host/host_solve.h"
#include "bronze_host/host_runtime.h"

#include "bronze_host/host_builder.h"

#include "check/cegis_optimize.h"
#include "check/fuzz_fn.h"
#include "check/prove_fn.h"
#include "check/solve_fn.h"
#include "check/solve_fn_internal.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {
namespace {

// A counterexample's value: compared over floats, it is a double's bits. An
// object (the prover's token for one, as `return this` gives) is 'object'.
Value cexNumber(int64_t v, bool isFloat) {
    if ((static_cast<uint64_t>(v) >> 48) == 0x00B1u) return ev::fromUtf8("object");
    if (!isFloat) return ev::fromDouble(static_cast<double>(v));
    double d;
    std::memcpy(&d, &v, sizeof d);
    return ev::fromDouble(d);
}

// bro.optimize's counterexample (proposeCandidate's argument, the result's
// counterexampleHistory entries).
Value buildOptimizeCounterexampleJs(const bronze::check::CounterexampleInfo& c) {
    ObjectBuilder b;
    b.set("round", ev::fromDouble(c.round));
    ev::Persistent wa(hostArrayOf(c.args.size(), [&](size_t i) -> Value { return cexNumber(c.args[i], c.floatValues); }));
    b.set("args", wa.get());
    b.set("witnessArgs", wa.get());
    b.set("expectedOutput", cexNumber(c.expectedOutput, c.floatValues));
    b.set("actualOutput", cexNumber(c.actualOutput, c.floatValues));
    b.set("candidateOutput", cexNumber(c.actualOutput, c.floatValues));
    return b.get();
}

// ---------------------------------------------------------------------------
// #128: bro.solve / bro.solveWithCert / bro.solveAll / bro.solve.toSmt2
// ---------------------------------------------------------------------------

Value jsBroSolve(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return ev::throwError("bro.solve(fn, opts): missing function argument");
    }
    std::string fnSrc;
    std::string err;
    if (!extractJsFunctionSource(args[0], fnSrc, err)) {
        return ev::throwError(("bro.solve: " + err).c_str());
    }
    bronze::check::SolveOptions opts;
    SolveJsFormatOpts fmt;
    if (hasArg(args, 1) && !parseSolveOptions(args[1], opts, fmt, err)) {
        return ev::throwError(("bro.solve: " + err).c_str());
    }
    bronze::check::SolveResult res = bronze::check::solveJsFunction(fnSrc, opts);
    if (res.status == bronze::check::SolveStatus::Error) {
        return ev::throwError(("bro.solve: " + res.error).c_str());
    }
    return buildSolveResultJs(res, fmt);
}

Value jsBroSolveWithCert(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return ev::throwError("bro.solveWithCert(fn, opts): missing function argument");
    }
    std::string fnSrc;
    std::string err;
    if (!extractJsFunctionSource(args[0], fnSrc, err)) {
        return ev::throwError(("bro.solveWithCert: " + err).c_str());
    }
    bronze::check::SolveOptions opts;
    SolveJsFormatOpts fmt;
    if (hasArg(args, 1) && !parseSolveOptions(args[1], opts, fmt, err)) {
        return ev::throwError(("bro.solveWithCert: " + err).c_str());
    }
    bronze::check::SolveResult res = bronze::check::solveJsFunction(fnSrc, opts);
    if (res.status == bronze::check::SolveStatus::Error) {
        return ev::throwError(("bro.solveWithCert: " + res.error).c_str());
    }
    return buildSolveWithCertJs(res, fmt);
}

Value jsBroSolveAll(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return ev::throwError("bro.solveAll(fn, maxSolutions, opts): missing function argument");
    }
    std::string fnSrc;
    std::string err;
    if (!extractJsFunctionSource(args[0], fnSrc, err)) {
        return ev::throwError(("bro.solveAll: " + err).c_str());
    }

    size_t maxSolutions = 10;
    bronze::check::SolveOptions opts;
    SolveJsFormatOpts fmt;
    if (hasArg(args, 1)) {
        if (args[1].isNumber()) {
            int32_t m = jsToInt32(args[1].asNumber());
            maxSolutions = (m > 0) ? static_cast<size_t>(m) : 0;
            if (hasArg(args, 2) && !parseSolveOptions(args[2], opts, fmt, err)) {
                return ev::throwError(("bro.solveAll: " + err).c_str());
            }
        } else if (ev::isObject(args[1])) {
            if (!parseSolveOptions(args[1], opts, fmt, err)) {
                return ev::throwError(("bro.solveAll: " + err).c_str());
            }
            ev::Persistent optRoot(args[1]);
            Value maxSolV = ev::getProperty(optRoot.get(), "maxSolutions");
            if (maxSolV.isNumber()) {
                int32_t m = jsToInt32(maxSolV.asNumber());
                maxSolutions = (m > 0) ? static_cast<size_t>(m) : 0;
            }
        }
    }

    bronze::check::SolveAllResult all = bronze::check::solveAllJsFunction(fnSrc, maxSolutions, opts);
    if (all.stop == bronze::check::SolveStatus::Error) {
        return ev::throwError(("bro.solveAll: " + all.error).c_str());
    }
    return buildSolveAllJs(all, fmt);
}

Value jsBroSolveToSmt2(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return ev::throwError("bro.solve.toSmt2(fn, opts): missing function argument");
    }
    std::string fnSrc;
    std::string err;
    if (!extractJsFunctionSource(args[0], fnSrc, err)) {
        return ev::throwError(("bro.solve.toSmt2: " + err).c_str());
    }
    bronze::check::SolveOptions opts;
    SolveJsFormatOpts fmt;
    if (hasArg(args, 1) && !parseSolveOptions(args[1], opts, fmt, err)) {
        return ev::throwError(("bro.solve.toSmt2: " + err).c_str());
    }
    std::string smt2 = bronze::check::exportJsFunctionSmt2(fnSrc, opts, &err);
    if (smt2.empty() && !err.empty()) {
        return ev::throwError(("bro.solve.toSmt2: " + err).c_str());
    }
    return ev::fromUtf8(smt2);
}

// ---------------------------------------------------------------------------
// #129: bro.optimize(fn, opts) — CEGIS + SMT Equivalence + Live Callable
// ---------------------------------------------------------------------------

Value jsBroOptimize(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return ev::throwError("bro.optimize(fn, opts): missing function argument");
    }
    std::string refSrc;
    std::string err;
    if (!extractJsFunctionSource(args[0], refSrc, err)) {
        return ev::throwError(("bro.optimize: " + err).c_str());
    }
    auto origFnRoot = makeDeferredPersistent(args[0]);

    bronze::check::OptimizeOptions optOpts;
    std::shared_ptr<ev::Persistent> proposeCbRoot;

    if (hasArg(args, 1) && ev::isObject(args[1])) {
        ev::Persistent optsObj(args[1]);
        Value minV = ev::getProperty(optsObj.get(), "domainMin");
        if (minV.isUndefined()) minV = ev::getProperty(optsObj.get(), "min");
        if (minV.isNumber()) optOpts.domainMin = jsToInt32(minV.asNumber());

        Value maxV = ev::getProperty(optsObj.get(), "domainMax");
        if (maxV.isUndefined()) maxV = ev::getProperty(optsObj.get(), "max");
        if (maxV.isNumber()) optOpts.domainMax = jsToInt32(maxV.asNumber());

        Value roundsV = ev::getProperty(optsObj.get(), "maxRounds");
        if (roundsV.isNumber()) {
            int32_t r = jsToInt32(roundsV.asNumber());
            if (r > 0) optOpts.maxRounds = static_cast<uint32_t>(r);
        }

        Value patchV = ev::getProperty(optsObj.get(), "autoPatchCounterexamples");
        if (patchV.isBool()) optOpts.autoPatchCounterexamples = patchV.asBool();

        Value candsV = ev::getProperty(optsObj.get(), "candidates");
        if (ev::isObject(candsV)) {
            ev::Persistent candsArr(candsV);
            Value lenV = ev::getProperty(candsArr.get(), "length");
            uint32_t len = lenV.isNumber() ? satCast<uint32_t>(lenV.asNumber()) : 0;
            for (uint32_t i = 0; i < len && i < 64; ++i) {
                Value item = ev::getElement(candsArr.get(), i);
                std::string csrc, cerr;
                if (extractJsFunctionSource(item, csrc, cerr)) {
                    optOpts.candidates.push_back(std::move(csrc));
                }
            }
        }

        Value propV = ev::getProperty(optsObj.get(), "proposeCandidate");
        if (ev::isFunction(propV)) {
            proposeCbRoot = std::make_shared<ev::Persistent>(propV);
            optOpts.proposeCandidate = [proposeCbRoot](
                                           const std::string& failedCand,
                                           const bronze::check::CounterexampleInfo& cex) -> std::string {
                ev::Persistent prevStr(ev::fromUtf8(failedCand));
                ev::Persistent cexObj(buildOptimizeCounterexampleJs(cex));
                Value callArgs[2] = {prevStr.get(), cexObj.get()};
                ev::CallResult cr = ev::call(proposeCbRoot->get(), ev::undefined(),
                                             std::span<const Value>(callArgs, 2));
                if (cr.thrown || cr.value.isUndefined() || cr.value.isNull()) return {};
                std::string nextSrc, nextErr;
                if (extractJsFunctionSource(cr.value, nextSrc, nextErr)) return nextSrc;
                return {};
            };
        }
    }

    bronze::check::OptimizeResult optRes = bronze::check::optimizeJsFunction(refSrc, optOpts);
    std::string winningSource = optRes.optimizedSource;

    // The callable runs the optimized source only where it is proven: a
    // verified, different source, and arguments that are int32 numbers inside
    // the proof's domain, one per declared parameter (a missing one would be
    // undefined, which the domain does not hold). Anything else, and a source
    // the evaluator cannot run, goes to the original function.
    const bool useOptimized = optRes.verified && optRes.optimized;
    const int32_t domMin = optRes.domainMin;
    const int32_t domMax = optRes.domainMax;
    ev::Persistent callableFn(ev::makeFunction(
        [winningSource, origFnRoot, useOptimized, domMin, domMax](Value thisVal,
                                                                  std::span<const Value> callArgs) -> Value {
            std::vector<int64_t> intArgs;
            bool inDomain = useOptimized;
            for (size_t i = 0; inDomain && i < callArgs.size(); ++i) {
                if (!callArgs[i].isNumber()) { inDomain = false; break; }
                double d = callArgs[i].asNumber();
                // -0 is outside the int32 domain: a function can tell it from 0.
                if (std::trunc(d) != d || d < domMin || d > domMax || (d == 0 && std::signbit(d))) {
                    inDomain = false;
                    break;
                }
                intArgs.push_back(static_cast<int64_t>(d));
            }
            int64_t retVal = 0;
            bronze::check::ConcreteResultKind kind = bronze::check::ConcreteResultKind::Number;
            size_t paramCount = 0;
            if (inDomain &&
                bronze::check::evalConcreteJsFunction(winningSource, intArgs, &retVal, nullptr, "", &kind,
                                                      &paramCount) &&
                callArgs.size() >= paramCount) {
                if (kind == bronze::check::ConcreteResultKind::Boolean) return ev::fromBool(retVal != 0);
                if (kind == bronze::check::ConcreteResultKind::Number) {
                    return ev::fromDouble(static_cast<double>(retVal));
                }
                // undefined and null share one kind in the model: the original answers which.
            }
            if (ev::isFunction(origFnRoot->get())) {
                ev::CallResult cr = ev::call(origFnRoot->get(), thisVal, callArgs);
                if (cr.thrown) return ev::throwValue(cr.value);
                return cr.value;
            }
            return ev::undefined();
        },
        1, "optimizedFn"));

    callableFn.set(ev::setProperty(callableFn.get(), "verified", ev::fromBool(optRes.verified)));
    callableFn.set(ev::setProperty(callableFn.get(), "provenEquivalent", ev::fromBool(optRes.verified)));
    callableFn.set(ev::setProperty(callableFn.get(), "optimized", ev::fromBool(optRes.optimized)));
    callableFn.set(ev::setProperty(callableFn.get(), "roundsUsed", ev::fromDouble(optRes.roundsUsed)));
    callableFn.set(ev::setProperty(callableFn.get(), "iterations", ev::fromDouble(optRes.roundsUsed)));
    callableFn.set(ev::setProperty(callableFn.get(), "counterexamplesFixed",
                                   ev::fromDouble(static_cast<double>(optRes.counterexampleHistory.size()))));

    {
        ev::Persistent optSrcVal(ev::fromUtf8(optRes.optimizedSource));
        callableFn.set(ev::setProperty(callableFn.get(), "optimizedSource", optSrcVal.get()));
    }
    {
        ev::Persistent refSrcVal(ev::fromUtf8(optRes.referenceSource));
        callableFn.set(ev::setProperty(callableFn.get(), "referenceSource", refSrcVal.get()));
    }
    {
        ev::Persistent sumVal(ev::fromUtf8(optRes.summary));
        callableFn.set(ev::setProperty(callableFn.get(), "summary", sumVal.get()));
    }
    {
        ev::Persistent cexArr(hostArrayOf(optRes.counterexampleHistory.size(), [&](size_t i) -> Value {
            return buildOptimizeCounterexampleJs(optRes.counterexampleHistory[i]);
        }));
        callableFn.set(ev::setProperty(callableFn.get(), "counterexamples", cexArr.get()));
    }
    callableFn.set(ev::setProperty(callableFn.get(), "evalNative", callableFn.get()));
    callableFn.set(ev::setProperty(callableFn.get(), "fn", callableFn.get()));
    {
        ObjectBuilder certObj;
        certObj.set("verified", ev::fromBool(optRes.verified));
        certObj.set("provenEquivalent", ev::fromBool(optRes.verified));
        certObj.set("optimized", ev::fromBool(optRes.optimized));
        certObj.set("roundsUsed", ev::fromDouble(optRes.roundsUsed));
        ev::Persistent optSrcVal(ev::fromUtf8(optRes.optimizedSource));
        certObj.set("optimizedSource", optSrcVal.get());
        ev::Persistent sumVal(ev::fromUtf8(optRes.summary));
        certObj.set("summary", sumVal.get());
        callableFn.set(ev::setProperty(callableFn.get(), "certificate", certObj.get()));
    }

    return callableFn.get();
}

// ---------------------------------------------------------------------------
// #133: bro.fuzz(fn, opts) — White-Box Concolic Bug Hunter & Path Generator
// ---------------------------------------------------------------------------

Value jsBroFuzz(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return ev::throwError("bro.fuzz(fn, opts): missing function argument");
    }
    std::string fnSrc;
    std::string err;
    if (!extractJsFunctionSource(args[0], fnSrc, err)) {
        return ev::throwError(("bro.fuzz: " + err).c_str());
    }

    bronze::check::FuzzOptions opts;
    if (hasArg(args, 1) && ev::isObject(args[1])) {
        ev::Persistent optsObj(args[1]);
        Value maxP = ev::getProperty(optsObj.get(), "maxPaths");
        if (maxP.isNumber() && maxP.asNumber() > 0) {
            opts.maxPaths = satCast<uint32_t>(maxP.asNumber());
        }
    }

    bronze::check::FuzzAuditReport rep = bronze::check::fuzzJsFunction(fnSrc, opts);
    if (!rep.error.empty()) {
        return ev::throwError(("bro.fuzz: " + rep.error).c_str());
    }

    ObjectBuilder out;
    {
        ev::Persistent fnNameVal(ev::fromUtf8(rep.functionName));
        out.set("functionName", fnNameVal.get());
    }
    out.set("branchCoverage", ev::fromDouble(rep.branchCoverage));
    out.set("totalBranches", ev::fromDouble(rep.totalBranches));
    out.set("coveredBranches", ev::fromDouble(rep.coveredBranches));
    out.set("feasiblePaths", ev::fromDouble(static_cast<double>(rep.testVectors.size())));
    out.set("safe", ev::fromBool(rep.safe));

    {
        ev::Persistent tvArr(hostArrayOf(rep.testVectors.size(), [&](size_t i) -> Value {
            const auto& tv = rep.testVectors[i];
            ObjectBuilder b;
            ev::Persistent inArr(makeInt64JsArray(tv.args));
            b.set("args", inArr.get());
            b.set("input", inArr.get());
            b.set("output", ev::fromDouble(static_cast<double>(tv.returnValue)));
            b.set("returnValue", ev::fromDouble(static_cast<double>(tv.returnValue)));
            b.set("targetBlockId", ev::fromDouble(tv.targetBlockId));
            ev::Persistent pathStr(ev::fromUtf8(tv.pathDescription));
            b.set("branchPath", pathStr.get());
            b.set("path", pathStr.get());
            return b.get();
        }));
        out.set("testVectors", tvArr.get());
        out.set("tests", tvArr.get());
    }
    {
        ev::Persistent hzArr(hostArrayOf(rep.hazards.size(), [&](size_t i) -> Value {
            const auto& h = rep.hazards[i];
            ObjectBuilder b;
            ev::Persistent kindStr(ev::fromUtf8(h.kind));
            b.set("kind", kindStr.get());
            ev::Persistent descStr(ev::fromUtf8(h.description));
            b.set("message", descStr.get());
            b.set("description", descStr.get());
            b.set("line", ev::fromDouble(h.line));
            b.set("col", ev::fromDouble(h.col));
            ev::Persistent wArr(makeInt64JsArray(h.witnessArgs));
            b.set("witnessArgs", wArr.get());
            b.set("witness", wArr.get());
            return b.get();
        }));
        out.set("hazards", hzArr.get());
        out.set("bugs", hzArr.get());
    }
    {
        ev::Persistent jsonStr(ev::fromUtf8(rep.renderJson()));
        out.set("json", jsonStr.get());
    }
    return out.get();
}

// ---------------------------------------------------------------------------
// #135: bro.prove(fn, opts) — Unified Runtime Proof Certificate API
// ---------------------------------------------------------------------------

Value jsBroProve(Value, std::span<const Value> args) {
    if (!hasArg(args, 0)) {
        return ev::throwError("bro.prove(fn, opts): missing function argument");
    }
    std::string fnSrc;
    std::string err;
    if (!extractJsFunctionSource(args[0], fnSrc, err)) {
        return ev::throwError(("bro.prove: " + err).c_str());
    }

    bronze::check::ProveOptions opts;
    if (hasArg(args, 1) && ev::isObject(args[1])) {
        ev::Persistent optsObj(args[1]);
        Value methodV = ev::getProperty(optsObj.get(), "method");
        if (methodV.isString()) opts.method = ev::toUtf8(methodV);
        Value minV = ev::getProperty(optsObj.get(), "domainMin");
        if (minV.isUndefined()) minV = ev::getProperty(optsObj.get(), "min");
        if (minV.isNumber()) opts.domainMin = jsToInt32(minV.asNumber());

        Value maxV = ev::getProperty(optsObj.get(), "domainMax");
        if (maxV.isUndefined()) maxV = ev::getProperty(optsObj.get(), "max");
        if (maxV.isNumber()) opts.domainMax = jsToInt32(maxV.asNumber());

        Value eqV = ev::getProperty(optsObj.get(), "equivTo");
        if (eqV.isUndefined()) eqV = ev::getProperty(optsObj.get(), "equivalentTo");
        if (!eqV.isUndefined() && !eqV.isNull()) {
            std::string eqSrc, eqErr;
            if (extractJsFunctionSource(eqV, eqSrc, eqErr)) {
                // A class (with `method`) is taken whole.
                const size_t first = eqSrc.find_first_not_of(" \t\r\n(");
                const bool isClass = first != std::string::npos && eqSrc.compare(first, 5, "class") == 0;
                size_t fnPos = isClass ? std::string::npos : eqSrc.find("function");
                if (fnPos != std::string::npos) {
                    size_t parenPos = eqSrc.find('(', fnPos + 8);
                    if (parenPos != std::string::npos) {
                        eqSrc = eqSrc.substr(0, fnPos) + "function " + eqSrc.substr(parenPos);
                    }
                }
                opts.equivalentToSource = std::move(eqSrc);
            }
        }

        Value rtV = ev::getProperty(optsObj.get(), "roundTripWith");
        if (rtV.isUndefined()) rtV = ev::getProperty(optsObj.get(), "inverseFn");
        if (!rtV.isUndefined() && !rtV.isNull()) {
            std::string rtSrc, rtErr;
            if (extractJsFunctionSource(rtV, rtSrc, rtErr)) {
                opts.inverseFnSource = std::move(rtSrc);
            }
        }

        Value synthV = ev::getProperty(optsObj.get(), "synthesizeTests");
        if (synthV.isBool()) opts.synthesizeTests = synthV.asBool();
    }

    bronze::check::ProofCertificateReport rep = bronze::check::proveJsFunction(fnSrc, opts);
    if (!rep.error.empty()) {
        return ev::throwError(("bro.prove: " + rep.error).c_str());
    }

    ObjectBuilder out;
    {
        ev::Persistent statusStr(ev::fromUtf8(rep.verified ? "VERIFIED" : "UNVERIFIED"));
        out.set("status", statusStr.get());
    }
    out.set("verified", ev::fromBool(rep.verified));
    out.set("safe", ev::fromBool(rep.hazardFree));
    out.set("hazardFree", ev::fromBool(rep.hazardFree));
    out.set("deterministic", ev::fromBool(rep.deterministic));
    out.set("proofsValid", ev::fromBool(rep.proofsValid));
    out.set("equivalent", ev::fromBool(rep.equivalent));
    out.set("roundTripProven", ev::fromBool(rep.roundTripProven));
    {
        ev::Persistent eqDetail(ev::fromUtf8(rep.equivalenceDetail));
        out.set("equivalenceDetail", eqDetail.get());
        ev::Persistent rtDetail(ev::fromUtf8(rep.roundTripDetail));
        out.set("roundTripDetail", rtDetail.get());
    }

    if (rep.hasCounterexample || !rep.counterexampleArgs.empty()) {
        auto num = [&](int64_t v) { return cexNumber(v, rep.counterexampleFloats); };
        ObjectBuilder cex;
        // An argument the counterexample takes to be undefined or null is one.
        ev::Persistent cArgs(hostArrayOf(rep.counterexampleArgs.size(), [&](size_t i) -> Value {
            const uint8_t k = i < rep.counterexampleArgKinds.size() ? rep.counterexampleArgKinds[i] : 0;
            if (k == 2) return ev::undefined();
            if (k == 3) return ev::null();
            return num(rep.counterexampleArgs[i]);
        }));
        cex.set("args", cArgs.get());
        cex.set("witnessArgs", cArgs.get());
        if (!rep.counterexampleCallsDiffer.empty()) {
            // Told apart by their calls outside, not by what they return.
            ev::Persistent cd(ev::fromUtf8(rep.counterexampleCallsDiffer));
            cex.set("callsDiffer", cd.get());
        } else {
            cex.set("expectedOutput", num(rep.expectedOutput));
            cex.set("actualOutput", num(rep.actualOutput));
        }
        if (!rep.counterexampleParams.empty()) {
            ev::Persistent names(hostArrayOf(rep.counterexampleParams.size(), [&](size_t i) -> Value {
                return ev::fromUtf8(rep.counterexampleParams[i]);
            }));
            cex.set("params", names.get());
        }
        if (!rep.counterexampleSameObjectAs.empty()) {
            ev::Persistent same(hostArrayOf(rep.counterexampleSameObjectAs.size(), [&](size_t i) -> Value {
                const std::string& s = rep.counterexampleSameObjectAs[i];
                return s.empty() ? ev::null() : ev::fromUtf8(s);
            }));
            cex.set("sameObjectAs", same.get());
        }
        if (!rep.counterexampleSameObjects.empty()) {
            const auto& groups = rep.counterexampleSameObjects;
            ev::Persistent all(hostArrayOf(groups.size(), [&](size_t g) -> Value {
                return hostArrayOf(groups[g].size(), [&](size_t m) -> Value { return ev::fromUtf8(groups[g][m]); });
            }));
            cex.set("sameObjects", all.get());
        }
        out.set("counterexample", cex.get());
    } else {
        out.set("counterexample", ev::null());
    }

    {
        ev::Persistent hzArr(hostArrayOf(rep.hazards.size(), [&](size_t i) -> Value {
            return ev::fromUtf8(rep.hazards[i]);
        }));
        out.set("hazards", hzArr.get());
    }
    {
        ev::Persistent lhArr(hostArrayOf(rep.lockstepHazards.size(), [&](size_t i) -> Value {
            return ev::fromUtf8(rep.lockstepHazards[i]);
        }));
        out.set("lockstepHazards", lhArr.get());
    }
    {
        ev::Persistent stArr(hostArrayOf(rep.synthesizedTests.size(), [&](size_t i) -> Value {
            const auto& tc = rep.synthesizedTests[i];
            ObjectBuilder b;
            ev::Persistent aArr(makeInt64JsArray(tc.args));
            b.set("args", aArr.get());
            b.set("expectedReturn", ev::fromDouble(static_cast<double>(tc.expectedReturn)));
            ev::Persistent kindStr(ev::fromUtf8(bronze::check::synthTestKindTag(tc.kind)));
            b.set("kind", kindStr.get());
            ev::Persistent pathStr(ev::fromUtf8(tc.pathDescription));
            b.set("pathDescription", pathStr.get());
            return b.get();
        }));
        out.set("synthesizedTests", stArr.get());
    }
    {
        ev::Persistent shaVal(ev::fromUtf8(rep.sha256));
        out.set("sha256", shaVal.get());
        out.set("proofHash", shaVal.get());
    }
    {
        ev::Persistent certVal(ev::fromUtf8(rep.certificateJson));
        out.set("certificateJson", certVal.get());
    }
    return out.get();
}

}  // namespace

void attachBroSolveApis(Value broObj) {
    if (!ev::isObject(broObj)) return;
    ObjectBuilder bro(broObj);
    ev::Persistent solveFn(ev::makeFunction(jsBroSolve, 2, "solve"));
    ev::Persistent toSmt2Fn(ev::makeFunction(jsBroSolveToSmt2, 2, "toSmt2"));
    solveFn.set(ev::setProperty(solveFn.get(), "toSmt2", toSmt2Fn.get()));
    bro.set("solve", solveFn.get());
    bro.def("solveWithCert", 2, jsBroSolveWithCert);
    bro.def("solveAll", 3, jsBroSolveAll);
    bro.def("optimize", 2, jsBroOptimize);
    bro.def("fuzz", 2, jsBroFuzz);
    bro.def("prove", 2, jsBroProve);

    attachBroSolveAsyncApis(bro.get());
    attachBroSolverSessionApi(bro.get());
    attachBroLayoutApis(bro.get());
    attachBroRewriteApis(bro.get());
}

bool lowerJsFunctionToBvCallback(std::string_view jsSource,
                                 std::vector<std::string>& ioFieldNames,
                                 bool& outPositional,
                                 BvConstraintBuilderFn& outBuilder,
                                 std::string& outErr) {
    using namespace brass::verify;

    std::string trimmed(jsSource);
    auto isWs = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!trimmed.empty() && isWs(static_cast<unsigned char>(trimmed.front()))) trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && isWs(static_cast<unsigned char>(trimmed.back()))) trimmed.pop_back();
    if (trimmed.empty() || trimmed.find("[native code]") != std::string::npos) {
        outErr = "empty or native JS source";
        return false;
    }

    // Parse parameter names from arrow or function(...) declaration.
    std::vector<std::string> params;
    size_t bodyStart = 0;
    size_t arrow = trimmed.find("=>");
    if (trimmed.rfind("function", 0) == 0) {
        size_t lp = trimmed.find('(');
        size_t rp = (lp != std::string::npos) ? trimmed.find(')', lp) : std::string::npos;
        if (lp == std::string::npos || rp == std::string::npos) { outErr = "malformed function header"; return false; }
        std::string head = trimmed.substr(lp + 1, rp - lp - 1);
        bodyStart = rp + 1;
        size_t pos = 0;
        while (pos < head.size()) {
            size_t comma = head.find(',', pos);
            std::string p = head.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
            while (!p.empty() && isWs(static_cast<unsigned char>(p.front()))) p.erase(p.begin());
            while (!p.empty() && isWs(static_cast<unsigned char>(p.back()))) p.pop_back();
            if (!p.empty()) params.push_back(std::move(p));
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    } else if (arrow != std::string::npos) {
        std::string head = trimmed.substr(0, arrow);
        bodyStart = arrow + 2;
        while (!head.empty() && isWs(static_cast<unsigned char>(head.front()))) head.erase(head.begin());
        while (!head.empty() && isWs(static_cast<unsigned char>(head.back()))) head.pop_back();
        if (!head.empty() && head.front() == '(' && head.back() == ')') {
            head = head.substr(1, head.size() - 2);
        }
        size_t pos = 0;
        while (pos < head.size()) {
            size_t comma = head.find(',', pos);
            std::string p = head.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
            while (!p.empty() && isWs(static_cast<unsigned char>(p.front()))) p.erase(p.begin());
            while (!p.empty() && isWs(static_cast<unsigned char>(p.back()))) p.pop_back();
            if (!p.empty()) params.push_back(std::move(p));
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    } else {
        outErr = "not a JS function expression";
        return false;
    }

    const std::string body = trimmed.substr(bodyStart);
    bronze::check::SolveOptions opts;
    opts.bitWidth = 32;

    std::unordered_set<std::string> existingFields(ioFieldNames.begin(), ioFieldNames.end());
    std::unordered_map<std::string, std::vector<std::string>> paramProps;
    std::unordered_map<std::string, int> propFreq;

    auto isIdent = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$';
    };

    for (const auto& p : params) {
        std::string prefix = p + ".";
        size_t pos = 0;
        std::unordered_set<std::string> seenProps;
        while ((pos = body.find(prefix, pos)) != std::string::npos) {
            if (pos > 0 && isIdent(body[pos - 1])) { pos += prefix.size(); continue; }
            pos += prefix.size();
            size_t end = pos;
            while (end < body.size() && isIdent(body[end])) ++end;
            if (end > pos) {
                std::string prop = body.substr(pos, end - pos);
                if (seenProps.insert(prop).second) {
                    paramProps[p].push_back(prop);
                    propFreq[prop] += 1;
                }
            }
            pos = end;
        }
        if (!paramProps[p].empty()) {
            opts.objectParamFields[p] = paramProps[p];
        }
    }

    outPositional = opts.objectParamFields.empty() && !params.empty();
    auto prep = std::make_shared<bronze::check::PreparedSolverContext>();
    if (!bronze::check::prepareSolverContext(jsSource, opts, *prep, outErr)) {
        return false;
    }

    const BVNodeId rootGoal = bronze::check::effectiveGoalWithLoopGuard(*prep, prep->goalCond);
    if (rootGoal >= prep->ctx.nodes().size()) {
        outErr = "prepared solver context produced invalid goal node";
        return false;
    }

    // Map each prep->ctx variable index to a validator field name.
    auto varIdxToField = std::make_shared<std::unordered_map<uint32_t, std::string>>();
    for (uint32_t pi = 0; pi < prep->numParams; ++pi) {
        const std::string& pname = prep->paramNames[pi];
        auto oit = prep->objectVarIndices.find(pname);
        if (oit != prep->objectVarIndices.end()) {
            for (const auto& [prop, varIdx] : oit->second) {
                std::string prefixed = pname + "_" + prop;
                std::string fname;
                if (existingFields.count(prefixed)) {
                    fname = prefixed;
                } else if (existingFields.count(prop) && propFreq[prop] == 1) {
                    fname = prop;
                } else if (propFreq[prop] > 1) {
                    fname = prefixed;
                } else {
                    fname = prop;
                }
                if (existingFields.insert(fname).second) ioFieldNames.push_back(fname);
                (*varIdxToField)[varIdx] = fname;
            }
        } else if (pi < prep->scalarVarIdx.size() && prep->scalarVarIdx[pi] != UINT32_MAX) {
            if (existingFields.insert(pname).second) ioFieldNames.push_back(pname);
            (*varIdxToField)[prep->scalarVarIdx[pi]] = pname;
        }
    }

    outBuilder = [prep, rootGoal, varIdxToField](
                     BVContext& dstCtx,
                     const std::unordered_map<std::string, BVNodeId>& fieldVars) -> BVNodeId {
        const auto& srcNodes = prep->ctx.nodes();
        std::vector<BVNodeId> mapped(srcNodes.size(), UINT32_MAX);

        auto adaptWidth = [&](BVNodeId id, uint32_t targetW) -> BVNodeId {
            const uint32_t curW = dstCtx.width(id);
            if (curW == targetW) return id;
            if (curW < targetW) return dstCtx.make_sext(id, targetW - curW);
            return dstCtx.make_extract(id, targetW - 1, 0);
        };

        for (size_t i = 0; i <= rootGoal && i < srcNodes.size(); ++i) {
            const BVNode& n = srcNodes[i];
            switch (n.op) {
                case BVOp::Const:
                    mapped[i] = dstCtx.make_const(n.imm, n.width);
                    break;
                case BVOp::Var: {
                    auto fit = varIdxToField->find(static_cast<uint32_t>(n.imm));
                    if (fit != varIdxToField->end()) {
                        auto vit = fieldVars.find(fit->second);
                        if (vit != fieldVars.end()) {
                            mapped[i] = adaptWidth(vit->second, n.width);
                            break;
                        }
                    }
                    std::string vname = (n.imm < prep->ctx.vars().size())
                                            ? prep->ctx.vars()[n.imm].name
                                            : ("_sym_" + std::to_string(n.imm));
                    mapped[i] = dstCtx.make_var(vname, n.width);
                    break;
                }
                case BVOp::Extract:
                    mapped[i] = dstCtx.make_extract(mapped[n.a], static_cast<uint32_t>(n.imm), n.extra);
                    break;
                case BVOp::Concat:
                    mapped[i] = dstCtx.make_concat(mapped[n.a], mapped[n.b]);
                    break;
                case BVOp::ZExt:
                    mapped[i] = dstCtx.make_zext(mapped[n.a], n.extra);
                    break;
                case BVOp::SExt:
                    mapped[i] = dstCtx.make_sext(mapped[n.a], n.extra);
                    break;
                case BVOp::Ite:
                    mapped[i] = dstCtx.make_ite(mapped[n.a], mapped[n.b], mapped[n.c]);
                    break;
                case BVOp::Not:
                case BVOp::Neg:
                case BVOp::Clz:
                case BVOp::Ctz:
                case BVOp::Popcnt:
                    mapped[i] = dstCtx.make_unary(n.op, mapped[n.a], n.width);
                    break;
                default:
                    if (n.c != 0) {
                        mapped[i] = dstCtx.make_ternary(n.op, mapped[n.a], mapped[n.b], mapped[n.c], n.width);
                    } else {
                        mapped[i] = dstCtx.make_binary(n.op, mapped[n.a], mapped[n.b], n.width);
                    }
                    break;
            }
        }
        return mapped[rootGoal];
    };
    return true;
}

}  // namespace bro::bronze_host
