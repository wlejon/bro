#include "bronze_host/host_solve.h"
#include "bronze_host/host_builder.h"

#include "check/layout_solver.h"
#include "check/solve_fn.h"

#include <climits>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

bronze::check::SolveOptions parseLayoutSolveOptions(Value optsVal) {
    bronze::check::SolveOptions opts;
    if (!ev::isObject(optsVal)) return opts;
    SolveJsFormatOpts dummyFmt;
    std::string dummyErr;
    parseSolveOptions(optsVal, opts, dummyFmt, dummyErr);
    return opts;
}

bronze::check::LayoutBoxSpec parseBoxSpecObject(const std::string& fallbackId, Value boxVal) {
    bronze::check::LayoutBoxSpec bs;
    bs.id = fallbackId;
    if (!ev::isObject(boxVal)) return bs;
    ev::Persistent bObj(boxVal);

    Value idV = ev::getProperty(bObj.get(), "id");
    if (idV.isString()) bs.id = ev::toUtf8(idV);

    Value is3DV = ev::getProperty(bObj.get(), "is3D");
    if (is3DV.isBool()) bs.is3D = is3DV.asBool();

    auto readFixedOrRange = [&](const char* fixedProp, const char* minProp, const char* maxProp,
                                int32_t& outMin, int32_t& outMax) {
        Value fixedV = ev::getProperty(bObj.get(), fixedProp);
        if (fixedV.isNumber()) {
            int32_t v = jsToInt32(fixedV.asNumber());
            outMin = v;
            outMax = v;
            return;
        }
        Value minV = ev::getProperty(bObj.get(), minProp);
        if (minV.isNumber()) outMin = jsToInt32(minV.asNumber());
        Value maxV = ev::getProperty(bObj.get(), maxProp);
        if (maxV.isNumber()) outMax = jsToInt32(maxV.asNumber());
    };

    readFixedOrRange("x", "minX", "maxX", bs.minX, bs.maxX);
    readFixedOrRange("y", "minY", "maxY", bs.minY, bs.maxY);
    readFixedOrRange("z", "minZ", "maxZ", bs.minZ, bs.maxZ);
    readFixedOrRange("w", "minW", "maxW", bs.minW, bs.maxW);
    readFixedOrRange("width", "minWidth", "maxWidth", bs.minW, bs.maxW);
    readFixedOrRange("h", "minH", "maxH", bs.minH, bs.maxH);
    readFixedOrRange("height", "minHeight", "maxHeight", bs.minH, bs.maxH);
    readFixedOrRange("d", "minD", "maxD", bs.minD, bs.maxD);
    if (!ev::getProperty(bObj.get(), "z").isUndefined() ||
        !ev::getProperty(bObj.get(), "d").isUndefined() ||
        !ev::getProperty(bObj.get(), "minZ").isUndefined() ||
        !ev::getProperty(bObj.get(), "minD").isUndefined()) {
        bs.is3D = true;
    }

    Value snapV = ev::getProperty(bObj.get(), "snapGrid");
    if (snapV.isUndefined()) snapV = ev::getProperty(bObj.get(), "grid");
    if (snapV.isNumber()) bs.snapGrid = jsToInt32(snapV.asNumber());

    Value arV = ev::getProperty(bObj.get(), "aspectRatio");
    if (ev::isObject(arV)) {
        ev::Persistent arObj(arV);
        Value nV = ev::getElement(arObj.get(), 0);
        bool hasN = nV.isNumber();
        int32_t numVal = hasN ? jsToInt32(nV.asNumber()) : 0;
        Value dV = ev::getElement(arObj.get(), 1);
        if (hasN && dV.isNumber()) {
            bs.aspectNum = numVal;
            bs.aspectDen = jsToInt32(dV.asNumber());
        }
    } else {
        Value nV = ev::getProperty(bObj.get(), "aspectNum");
        bool hasN = nV.isNumber();
        int32_t numVal = hasN ? jsToInt32(nV.asNumber()) : 0;
        Value dV = ev::getProperty(bObj.get(), "aspectDen");
        if (hasN && dV.isNumber()) {
            bs.aspectNum = numVal;
            bs.aspectDen = jsToInt32(dV.asNumber());
        }
    }
    return bs;
}

Value makeLayoutStringArray(const std::vector<std::string>& items) {
    return hostArrayOf(items.size(), [&](size_t i) -> Value {
        return ev::fromUtf8(items[i]);
    });
}

void populateSatLayoutFields(ObjectBuilder& out, const bronze::check::LayoutSolution& sol) {
    ObjectBuilder varsObj;
    for (const auto& [k, v] : sol.vars) {
        Value numV = ev::fromDouble(static_cast<double>(v));
        varsObj.set(k.c_str(), numV);
        if (k.find('.') == std::string::npos) {
            out.set(k.c_str(), numV);
        }
    }
    out.set("vars", varsObj.get());

    ObjectBuilder boxesObj;
    for (const auto& sb : sol.boxList) {
        ObjectBuilder b;
        ev::Persistent idStr(ev::fromUtf8(sb.id));
        b.set("id", idStr.get());
        b.set("x", ev::fromDouble(static_cast<double>(sb.x)));
        b.set("y", ev::fromDouble(static_cast<double>(sb.y)));
        b.set("w", ev::fromDouble(static_cast<double>(sb.w)));
        b.set("h", ev::fromDouble(static_cast<double>(sb.h)));
        b.set("width", ev::fromDouble(static_cast<double>(sb.w)));
        b.set("height", ev::fromDouble(static_cast<double>(sb.h)));
        b.set("right", ev::fromDouble(static_cast<double>(sb.x + sb.w)));
        b.set("bottom", ev::fromDouble(static_cast<double>(sb.y + sb.h)));
        if (sb.is3D) {
            b.set("z", ev::fromDouble(static_cast<double>(sb.z)));
            b.set("d", ev::fromDouble(static_cast<double>(sb.d)));
            b.set("depth", ev::fromDouble(static_cast<double>(sb.d)));
        }
        ev::Persistent boxVal(b.get());
        boxesObj.set(sb.id.c_str(), boxVal.get());
        out.set(sb.id.c_str(), boxVal.get());
    }
    out.set("boxes", boxesObj.get());

    if (sol.hasObjectiveValue) {
        out.set("objectiveValue", ev::fromDouble(static_cast<double>(sol.objectiveValue)));
        out.set("optimal", ev::fromBool(sol.optimal));
    }
    if (!sol.satisfiedSoft.empty() || !sol.violatedSoft.empty()) {
        out.set("softCost", ev::fromDouble(static_cast<double>(sol.softCost)));
        out.set("optimal", ev::fromBool(sol.optimal));
        ev::Persistent satArr(makeLayoutStringArray(sol.satisfiedSoft));
        out.set("satisfiedSoft", satArr.get());
        ev::Persistent vioArr(makeLayoutStringArray(sol.violatedSoft));
        out.set("violatedSoft", vioArr.get());
    }
}

bronze::check::LayoutSolution runParsedLayoutCall(const ParsedLayoutCall& call) {
    switch (call.mode) {
        case ParsedLayoutCall::Mode::PredicateOnly:
            return bronze::check::solveLayoutPredicate({}, call.predicateSrc, call.predOpts);
        case ParsedLayoutCall::Mode::VarListPredicate:
            return bronze::check::solveLayoutPredicate(call.varNames, call.predicateSrc, call.predOpts);
        case ParsedLayoutCall::Mode::Spec:
            return bronze::check::solveLayoutSpec(call.spec);
    }
    return {};
}

Value jsBroLayoutSolve(Value, std::span<const Value> args) {
    ParsedLayoutCall call;
    std::string err;
    if (!parseLayoutCallArgs(args, call, err)) {
        return ev::throwError(("bro.layout.solve: " + err).c_str());
    }
    auto sol = runParsedLayoutCall(call);
    if (sol.status == bronze::check::SolveStatus::Error) {
        return ev::throwError(("bro.layout.solve: " + sol.error).c_str());
    }
    return buildLayoutSolutionJsObject(sol);
}

Value jsBroLayoutSolveWithCert(Value, std::span<const Value> args) {
    ParsedLayoutCall call;
    std::string err;
    if (!parseLayoutCallArgs(args, call, err)) {
        return ev::throwError(("bro.layout.solveWithCert: " + err).c_str());
    }
    auto sol = runParsedLayoutCall(call);
    if (sol.status == bronze::check::SolveStatus::Error) {
        return ev::throwError(("bro.layout.solveWithCert: " + sol.error).c_str());
    }
    return buildLayoutCertJsObject(sol);
}

}  // namespace

bool parseLayoutCallArgs(std::span<const Value> args,
                         ParsedLayoutCall& outCall,
                         std::string& outErr) {
    if (!hasArg(args, 0)) {
        outErr = "missing layout specification or variable list";
        return false;
    }

    if (ev::isFunction(args[0]) || args[0].isString()) {
        outCall.mode = ParsedLayoutCall::Mode::PredicateOnly;
        if (!extractJsFunctionSource(args[0], outCall.predicateSrc, outErr)) {
            return false;
        }
        if (hasArg(args, 1)) {
            outCall.predOpts = parseLayoutSolveOptions(args[1]);
        }
        return true;
    }

    if (!ev::isObject(args[0])) {
        outErr = "first argument must be an array, object, or function";
        return false;
    }

    ev::Persistent firstArg(args[0]);
    Value lenV = ev::getProperty(firstArg.get(), "length");
    if (lenV.isNumber()) {
        outCall.mode = ParsedLayoutCall::Mode::VarListPredicate;
        uint32_t n = satCast<uint32_t>(lenV.asNumber());
        outCall.varNames.reserve(n);
        for (uint32_t i = 0; i < n && i < 64; ++i) {
            Value elem = ev::getElement(firstArg.get(), i);
            outCall.varNames.push_back(ev::toUtf8(elem));
        }
        if (!hasArg(args, 1)) {
            outErr = "bro.layout.solve(vars, constraintFn, opts): missing constraintFn";
            return false;
        }
        if (!extractJsFunctionSource(args[1], outCall.predicateSrc, outErr)) {
            return false;
        }
        if (hasArg(args, 2)) {
            outCall.predOpts = parseLayoutSolveOptions(args[2]);
        }
        return true;
    }

    outCall.mode = ParsedLayoutCall::Mode::Spec;
    auto& spec = outCall.spec;

    Value contV = ev::getProperty(firstArg.get(), "container");
    if (contV.isBool() && !contV.asBool()) {
        spec.hasContainer = false;
    } else if (ev::isObject(contV)) {
        ev::Persistent cObj(contV);
        Value wV = ev::getProperty(cObj.get(), "w");
        if (wV.isUndefined()) wV = ev::getProperty(cObj.get(), "width");
        if (wV.isNumber()) spec.containerW = jsToInt32(wV.asNumber());

        Value hV = ev::getProperty(cObj.get(), "h");
        if (hV.isUndefined()) hV = ev::getProperty(cObj.get(), "height");
        if (hV.isNumber()) spec.containerH = jsToInt32(hV.asNumber());

        Value dV = ev::getProperty(cObj.get(), "d");
        if (dV.isUndefined()) dV = ev::getProperty(cObj.get(), "depth");
        if (dV.isNumber()) spec.containerD = jsToInt32(dV.asNumber());
    }

    Value nonOverlapV = ev::getProperty(firstArg.get(), "nonOverlap");
    if (nonOverlapV.isBool()) spec.nonOverlap = nonOverlapV.asBool();

    Value gapV = ev::getProperty(firstArg.get(), "gap");
    if (gapV.isNumber()) spec.gap = jsToInt32(gapV.asNumber());

    Value snapV = ev::getProperty(firstArg.get(), "snapGrid");
    if (snapV.isUndefined()) snapV = ev::getProperty(firstArg.get(), "grid");
    if (snapV.isNumber()) spec.globalSnapGrid = jsToInt32(snapV.asNumber());

    Value minV = ev::getProperty(firstArg.get(), "minimize");
    if (minV.isString()) spec.minimizeExpr = ev::toUtf8(minV);

    Value maxV = ev::getProperty(firstArg.get(), "maximize");
    if (maxV.isString()) spec.maximizeExpr = ev::toUtf8(maxV);

    Value timeoutV = ev::getProperty(firstArg.get(), "timeoutMs");
    if (timeoutV.isNumber() && std::isfinite(timeoutV.asNumber()) && timeoutV.asNumber() >= 0.0) {
        spec.timeoutMs = static_cast<uint64_t>(timeoutV.asNumber());
    }

    Value maxConfV = ev::getProperty(firstArg.get(), "maxConflicts");
    if (maxConfV.isNumber() && maxConfV.asNumber() >= 1.0 && maxConfV.asNumber() <= 4294967295.0) {
        spec.maxConflicts = static_cast<uint32_t>(maxConfV.asNumber());
    }

    Value boxesV = ev::getProperty(firstArg.get(), "boxes");
    if (ev::isObject(boxesV)) {
        ev::Persistent boxesObj(boxesV);
        Value bLenV = ev::getProperty(boxesObj.get(), "length");
        if (bLenV.isNumber()) {
            uint32_t nb = satCast<uint32_t>(bLenV.asNumber());
            for (uint32_t i = 0; i < nb && i < 32; ++i) {
                Value item = ev::getElement(boxesObj.get(), i);
                spec.boxes.push_back(parseBoxSpecObject("box_" + std::to_string(i), item));
            }
        } else {
            for (const auto& k : getSolveObjectKeys(boxesObj.get())) {
                Value item = ev::getProperty(boxesObj.get(), k);
                spec.boxes.push_back(parseBoxSpecObject(k, item));
            }
        }
    } else {
        for (const auto& k : getSolveObjectKeys(firstArg.get())) {
            if (k == "container" || k == "nonOverlap" || k == "gap" ||
                k == "snapGrid" || k == "grid" || k == "constraints" ||
                k == "predicate" || k == "soft" || k == "minimize" ||
                k == "maximize" || k == "timeoutMs" || k == "maxConflicts") {
                continue;
            }
            Value item = ev::getProperty(firstArg.get(), k);
            if (ev::isObject(item)) {
                spec.boxes.push_back(parseBoxSpecObject(k, item));
            }
        }
    }

    Value cstrsV = ev::getProperty(firstArg.get(), "constraints");
    if (ev::isFunction(cstrsV)) {
        std::string psrc, perr;
        if (extractJsFunctionSource(cstrsV, psrc, perr)) spec.predicateFnSource = std::move(psrc);
    } else if (ev::isObject(cstrsV)) {
        ev::Persistent cArr(cstrsV);
        Value cLenV = ev::getProperty(cArr.get(), "length");
        uint32_t nc = cLenV.isNumber() ? satCast<uint32_t>(cLenV.asNumber()) : 0;
        for (uint32_t i = 0; i < nc && i < 128; ++i) {
            Value cItem = ev::getElement(cArr.get(), i);
            if (cItem.isString()) spec.constraints.push_back(ev::toUtf8(cItem));
        }
    }

    Value softV = ev::getProperty(firstArg.get(), "soft");
    if (ev::isObject(softV)) {
        ev::Persistent softArr(softV);
        Value sLenV = ev::getProperty(softArr.get(), "length");
        uint32_t ns = sLenV.isNumber() ? satCast<uint32_t>(sLenV.asNumber()) : 0;
        for (uint32_t i = 0; i < ns && i < 128; ++i) {
            Value sItem = ev::getElement(softArr.get(), i);
            bronze::check::LayoutSoftConstraint sc;
            if (sItem.isString()) {
                sc.expr = ev::toUtf8(sItem);
                sc.label = sc.expr;
                spec.softConstraints.push_back(std::move(sc));
            } else if (ev::isObject(sItem)) {
                ev::Persistent sObj(sItem);
                Value eV = ev::getProperty(sObj.get(), "expr");
                if (eV.isString()) {
                    sc.expr = ev::toUtf8(eV);
                    Value wV = ev::getProperty(sObj.get(), "weight");
                    if (wV.isNumber() && wV.asNumber() >= 1.0) {
                        sc.weight = static_cast<uint64_t>(wV.asNumber());
                    }
                    Value lV = ev::getProperty(sObj.get(), "label");
                    sc.label = lV.isString() ? ev::toUtf8(lV) : sc.expr;
                    spec.softConstraints.push_back(std::move(sc));
                }
            }
        }
    }

    if (hasArg(args, 1)) {
        std::string psrc, perr;
        if (extractJsFunctionSource(args[1], psrc, perr)) {
            spec.predicateFnSource = std::move(psrc);
        }
    }
    return true;
}

Value buildLayoutSolutionJsObject(const bronze::check::LayoutSolution& sol) {
    if (!sol.sat()) return ev::null();
    ObjectBuilder out;
    ev::Persistent stStr(ev::fromUtf8("sat"));
    out.set("status", stStr.get());
    out.set("sat", ev::fromBool(true));
    out.set("solveTimeMs", ev::fromDouble(sol.solveTimeMs));
    populateSatLayoutFields(out, sol);
    return out.get();
}

Value buildLayoutCertJsObject(const bronze::check::LayoutSolution& sol) {
    ObjectBuilder out;
    const char* st = sol.sat() ? "sat" : (sol.unsat() ? "unsat" : "unknown");
    ev::Persistent stStr(ev::fromUtf8(st));
    out.set("status", stStr.get());
    out.set("sat", ev::fromBool(sol.sat()));
    out.set("unsat", ev::fromBool(sol.unsat()));
    out.set("solveTimeMs", ev::fromDouble(sol.solveTimeMs));
    if (sol.sat()) {
        populateSatLayoutFields(out, sol);
    } else {
        out.set("boxes", ev::null());
        out.set("vars", ev::null());
        ev::Persistent coreArr(makeLayoutStringArray(sol.unsatCore));
        out.set("unsatCore", coreArr.get());
    }
    return out.get();
}

void attachBroLayoutApis(Value broObj) {
    if (!ev::isObject(broObj)) return;
    ObjectBuilder bro(broObj);
    ObjectBuilder layoutNs;
    layoutNs.set("available", ev::fromBool(true));
    layoutNs.def("solve", 3, jsBroLayoutSolve);
    layoutNs.def("solveWithCert", 3, jsBroLayoutSolveWithCert);
    attachBroLayoutAsyncApis(layoutNs.get());
    bro.set("layout", layoutNs.get());
}

}  // namespace bro::bronze_host
