#include "bronze_host/host_verify.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_solve.h"
#include "bronze_host/host_values.h"
#include "bronze_host/native_scene_internal.h"
#include "embed/embed_options.h"
#include "engine/control.h"
#include "engine/engine.h"
#include "scene/scene_graph.h"
#include "util/json_out.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace bro::bronze_host {

namespace {

uint32_t readArrayLength(Value arr) {
    if (!ev::isObject(arr)) return 0;
    Value lv = ev::getProperty(arr, "length");
    if (!ev::isNumber(lv)) return 0;
    const double d = ev::toDouble(lv);
    return (std::isfinite(d) && d > 0.0) ? static_cast<uint32_t>(std::min(d, 65536.0)) : 0;
}

bool readOptBool(const ev::Options& o, const char* key, bool& out) {
    Value v = o.get(key);
    if (ev::isBool(v)) { out = ev::toBool(v); return true; }
    return false;
}

bool readOptNum(const ev::Options& o, const char* key, double& out) {
    Value v = o.get(key);
    if (ev::isNumber(v) && std::isfinite(ev::toDouble(v))) { out = ev::toDouble(v); return true; }
    return false;
}

bool readOptInt(const ev::Options& o, const char* key, int& out) {
    double d = 0.0;
    if (readOptNum(o, key, d)) { out = static_cast<int>(d); return true; }
    return false;
}

bool readStr(Value v, std::string& out) {
    if (ev::isString(v)) { out = ev::toUtf8(v); return true; }
    return false;
}

bool readOptStr(const ev::Options& o, const char* key, std::string& out) { return readStr(o.get(key), out); }

std::vector<std::string> readStringArray(Value arr) {
    std::vector<std::string> out;
    if (!ev::isObject(arr)) return out;
    ev::Persistent p(arr);
    const uint32_t n = readArrayLength(p.get());
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        Value el = ev::getElement(p.get(), i);
        if (ev::isString(el) || ev::isNumber(el) || ev::isBool(el)) {
            out.push_back(ev::toUtf8(el));
        }
    }
    return out;
}

bool parseOneFormalSpec(Value v, VerifyFormalSpec& out, std::string& err) {
    if (ev::isFunction(v) || ev::isString(v)) {
        out.name = "invariant";
        return extractJsFunctionSource(v, out.fnSource, err);
    }
    if (!ev::isObject(v)) {
        err = "formal spec must be a function or object";
        return false;
    }
    const ev::Options obj(v, "bro.verify formal spec",
                          {"name", "fn", "equivTo", "roundTripWith", "domainMin", "domainMax", "maxPaths", "bounds",
                           "controls", "submit"});
    readOptStr(obj, "name", out.name);
    if (out.name.empty()) out.name = "formal_spec";

    if (!extractJsFunctionSource(obj.get("fn"), out.fnSource, err)) return false;

    Value eqV = obj.get("equivTo");
    if (!ev::isUndefined(eqV) && !ev::isNull(eqV) && !extractJsFunctionSource(eqV, out.equivToSource, err)) return false;
    Value rtV = obj.get("roundTripWith");
    if (!ev::isUndefined(rtV) && !ev::isNull(rtV) && !extractJsFunctionSource(rtV, out.roundTripSource, err)) return false;

    int dmin = out.domainMin, dmax = out.domainMax;
    if (readOptInt(obj, "domainMin", dmin)) out.domainMin = dmin;
    if (readOptInt(obj, "domainMax", dmax)) out.domainMax = dmax;
    int maxP = static_cast<int>(out.maxPaths);
    if (readOptInt(obj, "maxPaths", maxP) && maxP > 0) out.maxPaths = static_cast<uint32_t>(maxP);

    Value boundsV = obj.get("bounds");
    if (ev::isObject(boundsV)) {
        ev::Persistent bo(boundsV);
        for (const std::string& k : getSolveObjectKeys(bo.get())) {
            Value pairV = ev::getProperty(bo.get(), k);
            if (!ev::isObject(pairV)) continue;
            ev::Persistent po(pairV);
            if (readArrayLength(po.get()) >= 2) {
                Value loV = ev::getElement(po.get(), 0);
                Value hiV = ev::getElement(po.get(), 1);
                if (ev::isNumber(loV) && ev::isNumber(hiV)) {
                    out.bounds[k] = {static_cast<int64_t>(ev::toDouble(loV)), static_cast<int64_t>(ev::toDouble(hiV))};
                }
            }
        }
    }

    Value ctrlsV = obj.get("controls");
    if (ev::isObject(ctrlsV)) out.controls = readStringArray(ctrlsV);
    readOptStr(obj, "submit", out.submitControl);
    return true;
}

void parseThemePairs(Value themeVal, double defaultMinRatio, std::vector<VerifyThemePair>& out) {
    if (!ev::isObject(themeVal)) return;
    ev::Persistent th(themeVal);
    std::string bg;
    readStr(ev::getProperty(th.get(), "background"), bg);
    Value uiV = ev::getProperty(th.get(), "ui");
    if (bg.empty() && ev::isObject(uiV)) {
        ev::Persistent ui(uiV);
        readStr(ev::getProperty(ui.get(), "background"), bg);
    }
    if (bg.empty()) return;

    auto addIfStr = [&](const std::string& name, Value v, double minR) {
        if (ev::isString(v)) {
            out.push_back(VerifyThemePair{name, ev::toUtf8(v), bg, minR});
        }
    };
    addIfStr("foreground", ev::getProperty(th.get(), "foreground"), defaultMinRatio);
    if (ev::isObject(uiV)) {
        ev::Persistent ui(uiV);
        addIfStr("ui.foreground", ev::getProperty(ui.get(), "foreground"), defaultMinRatio);
        addIfStr("ui.accent", ev::getProperty(ui.get(), "accent"), 3.0);
    }
    Value ansiV = ev::getProperty(th.get(), "ansi");
    if (ev::isObject(ansiV)) {
        ev::Persistent ansi(ansiV);
        const uint32_t n = std::min<uint32_t>(readArrayLength(ansi.get()), 16);
        for (uint32_t i = 0; i < n; ++i) {
            addIfStr("ansi[" + std::to_string(i) + "]", ev::getElement(ansi.get(), i), 3.0);
        }
    }
}

void parseAudioClip(Value clipVal, VerifyCallbacks& cb) {
    if (!ev::isObject(clipVal)) return;
    const ev::Options cv(clipVal, "bro.verify audioClip", {"samples", "sampleRate", "channels"});
    Value samplesV = cv.get("samples");
    if (ev::isUndefined(samplesV)) samplesV = cv.value();
    const auto ta = ev::typedArrayInfo(samplesV);
    if (!ta.data || ta.elementCount == 0) return;
    cb.explicitAudioSamples.resize(ta.elementCount);
    if (ta.elementKind == ev::elements::Float32) {
        std::memcpy(cb.explicitAudioSamples.data(), ta.data, ta.elementCount * sizeof(float));
    } else if (ta.elementKind == ev::elements::Float64) {
        const auto* p = reinterpret_cast<const double*>(ta.data);
        for (size_t i = 0; i < ta.elementCount; ++i) cb.explicitAudioSamples[i] = static_cast<float>(p[i]);
    } else {
        cb.explicitAudioSamples.clear();
        return;
    }
    cb.hasExplicitAudio = true;
    int sr = 48000, ch = 1;
    if (readOptInt(cv,"sampleRate", sr) && sr > 0) cb.explicitAudioRate = sr;
    if (readOptInt(cv,"channels", ch) && ch > 0) cb.explicitAudioChannels = ch;
}

void parseVerifyOptions(Value optsVal,
                        const char* fn,
                        VerifyConfig& cfg,
                        std::vector<VerifyFormalSpec>& formalSpecs,
                        VerifyCallbacks& cb) {
    if (!ev::isObject(optsVal)) return;
    const ev::Options o(
        optsVal, fn,
        {"strategy", "maxSteps", "maxStates", "mctsIterations", "rolloutDepth", "cPuct", "seed", "stepMs",
         "maxSettleFrames", "budgetMs", "stopOnFirstError", "shrink", "maxShrinkTrials", "restoreInitialOnExit",
         "eye", "a11y", "themes", "ear", "runtime", "scene", "minContrast", "minApca", "minUiContrast",
         "minHitTarget", "maxPeakDb", "maxLufs", "maxSones", "maxSharpnessAcum", "maxDcOffset",
         "maxLimiterReductionDb", "maxRingScore", "expectAudio", "selector", "sheetPath", "audioSpectrogramPath",
         "maxCapturedFailures", "reset", "snapshot", "restore", "extractState", "invariants", "actions", "inputs",
         "formal", "theme", "audioClip"});

    readOptStr(o,"strategy", cfg.strategy);
    readOptInt(o,"maxSteps", cfg.maxSteps);
    readOptInt(o,"maxStates", cfg.maxStates);
    readOptInt(o,"mctsIterations", cfg.mctsIterations);
    readOptInt(o,"rolloutDepth", cfg.rolloutDepth);
    double cp = cfg.cPuct;
    if (readOptNum(o,"cPuct", cp)) cfg.cPuct = static_cast<float>(cp);
    double seedD = 0.0;
    if (readOptNum(o,"seed", seedD)) cfg.seed = static_cast<uint64_t>(std::llround(seedD));
    readOptNum(o,"stepMs", cfg.stepMs);
    readOptInt(o,"maxSettleFrames", cfg.maxSettleFrames);
    readOptNum(o,"budgetMs", cfg.budgetMs);
    readOptBool(o,"stopOnFirstError", cfg.stopOnFirstError);
    readOptBool(o,"shrink", cfg.shrink);
    readOptInt(o,"maxShrinkTrials", cfg.maxShrinkTrials);
    readOptBool(o,"restoreInitialOnExit", cfg.restoreInitialOnExit);

    readOptBool(o,"eye", cfg.checkEye);
    readOptBool(o,"a11y", cfg.checkA11y);
    readOptBool(o,"themes", cfg.checkThemes);
    readOptBool(o,"ear", cfg.checkEar);
    readOptBool(o,"runtime", cfg.checkRuntime);

    Value sceneV = o.get("scene");
    if (ev::isBool(sceneV)) {
        cfg.checkScene = ev::toBool(sceneV);
    } else if (ev::isObject(sceneV)) {
        if (void* raw = ev::handleData(sceneV)) {
            auto* cell = static_cast<HostSceneGraphCell*>(raw);
            if (cell->tag == kHostSceneGraphTag) cb.explicitScene = cell->graph();
        }
    }

    readOptNum(o,"minContrast", cfg.minContrast);
    readOptNum(o,"minApca", cfg.minApca);
    readOptNum(o,"minUiContrast", cfg.minUiContrast);
    readOptNum(o,"minHitTarget", cfg.minHitTarget);
    readOptNum(o,"maxPeakDb", cfg.maxPeakDb);
    readOptNum(o,"maxLufs", cfg.maxLufs);
    readOptNum(o,"maxSones", cfg.maxSones);
    readOptNum(o,"maxSharpnessAcum", cfg.maxSharpnessAcum);
    readOptNum(o,"maxDcOffset", cfg.maxDcOffset);
    readOptNum(o,"maxLimiterReductionDb", cfg.maxLimiterReductionDb);
    readOptNum(o,"maxRingScore", cfg.maxRingScore);
    readOptBool(o,"expectAudio", cfg.expectAudio);

    readOptStr(o,"selector", cfg.selector);
    readOptStr(o,"sheetPath", cfg.sheetPath);
    readOptStr(o,"audioSpectrogramPath", cfg.audioSpectrogramPath);
    readOptInt(o,"maxCapturedFailures", cfg.maxCapturedFailures);

    Value resetV = o.get("reset");
    if (ev::isFunction(resetV)) cb.resetFn.set(resetV);
    Value snapV = o.get("snapshot");
    if (ev::isFunction(snapV)) cb.snapshotFn.set(snapV);
    Value restV = o.get("restore");
    if (ev::isFunction(restV)) cb.restoreFn.set(restV);
    Value extV = o.get("extractState");
    if (ev::isFunction(extV)) cb.extractStateFn.set(extV);

    Value invsV = o.get("invariants");
    if (ev::isObject(invsV)) {
        ev::Persistent arr(invsV);
        const uint32_t n = readArrayLength(arr.get());
        for (uint32_t i = 0; i < n; ++i) {
            Value item = ev::getElement(arr.get(), i);
            VerifyCallbacks::ConcreteInvariant ci;
            if (ev::isFunction(item)) {
                ci.name = "invariant_" + std::to_string(i);
                ci.fn.set(item);
                cb.invariants.push_back(std::move(ci));
            } else if (ev::isObject(item)) {
                const ev::Options io(item, o.fn() + " invariants[" + std::to_string(i) + "]", {"name", "check", "severity"});
                readOptStr(io, "name", ci.name);
                if (ci.name.empty()) ci.name = "invariant_" + std::to_string(i);
                readOptStr(io, "severity", ci.severity);
                Value fnV = io.get("check");
                if (!ev::isFunction(fnV)) ev::throwTypeError(io.fn() + ": check must be a function");
                ci.fn.set(fnV);
                cb.invariants.push_back(std::move(ci));
            } else {
                ev::throwTypeError(o.fn() + " invariants[" + std::to_string(i) + "]: must be a function or {name, check}");
            }
        }
    }

    Value actsV = o.get("actions");
    if (ev::isObject(actsV)) {
        ev::Persistent arr(actsV);
        const uint32_t n = readArrayLength(arr.get());
        for (uint32_t i = 0; i < n; ++i) {
            Value item = ev::getElement(arr.get(), i);
            const ev::Options ao(item, o.fn() + " actions[" + std::to_string(i) + "]", {"name", "canRun", "run"});
            VerifyCallbacks::CustomAction ca;
            readOptStr(ao, "name", ca.name);
            if (ca.name.empty()) ca.name = "action_" + std::to_string(i);
            Value canV = ao.get("canRun");
            if (ev::isFunction(canV)) ca.canRunFn.set(canV);
            Value runV = ao.get("run");
            if (!ev::isFunction(runV)) ev::throwTypeError(ao.fn() + ": run must be a function");
            ca.runFn.set(runV);
            cb.customActions.push_back(std::move(ca));
        }
    }

    Value inputsV = o.get("inputs");
    if (ev::isObject(inputsV)) {
        ev::Persistent io(inputsV);
        for (const std::string& k : getSolveObjectKeys(io.get())) {
            Value arrV = ev::getProperty(io.get(), k);
            auto list = readStringArray(arrV);
            if (!list.empty()) cb.inputCorpus[k] = std::move(list);
        }
    }

    Value formalV = o.get("formal");
    if (ev::isObject(formalV)) {
        ev::Persistent fv(formalV);
        auto add = [&](Value spec) {
            VerifyFormalSpec sp;
            std::string err;
            if (!parseOneFormalSpec(spec, sp, err)) ev::throwTypeError(o.fn() + " formal: " + err);
            formalSpecs.push_back(std::move(sp));
        };
        if (ev::isArray(fv.get())) {
            const uint32_t n = readArrayLength(fv.get());
            for (uint32_t i = 0; i < n; ++i) add(ev::getElement(fv.get(), i));
        } else {
            add(fv.get());
        }
    }

    Value themeV = o.get("theme");
    if (ev::isObject(themeV)) parseThemePairs(themeV, cfg.minContrast, cb.themePairs);

    Value audioClipV = o.get("audioClip");
    if (ev::isObject(audioClipV)) parseAudioClip(audioClipV, cb);
}

Value makeStringArrayJs(const std::vector<std::string>& v) {
    return hostArrayOf(v.size(), [&](size_t i) -> Value { return ev::fromUtf8(v[i]); });
}

Value verifyIssueToJs(const VerifyIssue& iss) {
    ObjectBuilder b;
    auto setS = [&](const char* k, const std::string& v) {
        ev::Persistent s(ev::fromUtf8(v));
        b.set(k, s.get());
    };
    setS("id", iss.id);
    setS("category", iss.category);
    setS("kind", iss.kind);
    setS("severity", iss.severity);
    setS("message", iss.message);
    setS("selector", iss.selector);
    setS("handle", iss.handle);
    setS("stateHash", iss.stateHash);
    b.set("stepIndex", ev::fromDouble(iss.stepIndex));
    {
        ev::Persistent tr(makeStringArrayJs(iss.trace));
        b.set("trace", tr.get());
        ev::Persistent mt(makeStringArrayJs(iss.minimalTrace.empty() ? iss.trace : iss.minimalTrace));
        b.set("minimalTrace", mt.get());
    }
    if (!iss.reproducerCtl.empty() || !iss.reproducerJs.empty()) {
        ObjectBuilder rep;
        ev::Persistent ctlS(ev::fromUtf8(iss.reproducerCtl));
        ev::Persistent jsS(ev::fromUtf8(iss.reproducerJs));
        rep.set("ctlBatch", ctlS.get());
        rep.set("headlessJs", jsS.get());
        b.set("reproducer", rep.get());
    }
    if (iss.reproduced) b.set("reproduced", ev::fromBool(*iss.reproduced));
    if (iss.hasRect) {
        b.set("rect", makeHostRectValue(iss.rect.x, iss.rect.y, iss.rect.w, iss.rect.h));
    }
    if (iss.hasContrast) {
        b.set("wcag", ev::fromDouble(iss.wcag));
        b.set("apca", ev::fromDouble(iss.apca));
        setS("fgHex", iss.fgHex);
        setS("bgHex", iss.bgHex);
        if (!iss.suggestedHex.empty()) setS("suggestedHex", iss.suggestedHex);
    }
    if (iss.hasAudio) {
        b.set("audioPeakDb", ev::fromDouble(iss.audioPeakDb));
        b.set("audioLufs", ev::fromDouble(iss.audioLufs));
        b.set("audioSones", ev::fromDouble(iss.audioSones));
        b.set("audioSharpnessAcum", ev::fromDouble(iss.audioSharpnessAcum));
        b.set("audioDcOffset", ev::fromDouble(iss.audioDcOffset));
        b.set("audioLimiterReductionDb", ev::fromDouble(iss.audioLimiterReductionDb));
        b.set("audioClippedFrames", ev::fromDouble(iss.audioClippedFrames));
    }
    if (!iss.witnessArgs.empty()) {
        ev::Persistent wa(makeInt64JsArray(iss.witnessArgs));
        b.set("witnessArgs", wa.get());
    }
    return b.get();
}

Value verifyProofToJs(const VerifyFormalProof& fp) {
    ObjectBuilder b;
    {
        ev::Persistent nm(ev::fromUtf8(fp.name));
        ev::Persistent st(ev::fromUtf8(fp.status));
        ev::Persistent er(ev::fromUtf8(fp.error));
        b.set("name", nm.get());
        b.set("status", st.get());
        if (!fp.error.empty()) b.set("error", er.get());
    }
    b.set("proven", ev::fromBool(fp.proven));
    b.set("safe", ev::fromBool(fp.safe));
    b.set("smtCertified", ev::fromBool(fp.smtCertified));
    if (!fp.certKind.empty()) {
        ev::Persistent ck(ev::fromUtf8(fp.certKind));
        b.set("certKind", ck.get());
    }
    b.set("proofStepsChecked", ev::fromDouble(static_cast<double>(fp.proofStepsChecked)));
    b.set("injectedIntoUi", ev::fromBool(fp.injectedIntoUi));
    b.set("uiConfirmed", ev::fromBool(fp.uiConfirmed));
    b.set("elapsedMs", ev::fromDouble(fp.elapsedMs));
    {
        ev::Persistent pn(makeStringArrayJs(fp.paramNames));
        b.set("paramNames", pn.get());
    }
    if (!fp.witnessArgs.empty()) {
        ev::Persistent wa(makeInt64JsArray(fp.witnessArgs));
        b.set("witnessArgs", wa.get());
        ObjectBuilder wo;
        std::ostringstream sum;
        sum << "(";
        for (size_t i = 0; i < fp.witnessArgs.size(); ++i) {
            const std::string k = i < fp.paramNames.size() ? fp.paramNames[i] : ("arg" + std::to_string(i));
            wo.set(k.c_str(), ev::fromDouble(static_cast<double>(fp.witnessArgs[i])));
            if (i > 0) sum << ", ";
            sum << k << "=" << fp.witnessArgs[i];
        }
        sum << ")";
        b.set("witnessObject", wo.get());
        if (fp.status == "COUNTEREXAMPLE" || fp.status == "HAZARD") {
            ObjectBuilder cex;
            ev::Persistent cexArgs(makeInt64JsArray(fp.witnessArgs));
            ObjectBuilder cexBindings;
            for (size_t i = 0; i < fp.witnessArgs.size(); ++i) {
                const std::string k = i < fp.paramNames.size() ? fp.paramNames[i] : ("arg" + std::to_string(i));
                cexBindings.set(k.c_str(), ev::fromDouble(static_cast<double>(fp.witnessArgs[i])));
            }
            ev::Persistent sm(ev::fromUtf8(sum.str()));
            cex.set("args", cexArgs.get());
            cex.set("bindings", cexBindings.get());
            cex.set("summary", sm.get());
            b.set("counterexample", cex.get());
        }
    }
    {
        ev::Persistent hz(hostArrayOf(fp.hazards.size(), [&](size_t i) -> Value {
            ObjectBuilder hb;
            ev::Persistent k(ev::fromUtf8(fp.hazards[i].kind));
            ev::Persistent m(ev::fromUtf8(fp.hazards[i].message));
            ev::Persistent w(makeInt64JsArray(fp.hazards[i].witnessArgs));
            hb.set("kind", k.get());
            hb.set("message", m.get());
            hb.set("witnessArgs", w.get());
            return hb.get();
        }));
        b.set("hazards", hz.get());
    }
    {
        ev::Persistent si(hostArrayOf(fp.synthesizedInputs.size(), [&](size_t i) -> Value {
            return makeInt64JsArray(fp.synthesizedInputs[i]);
        }));
        b.set("synthesizedInputs", si.get());
    }
    return b.get();
}

Value catStatsToJs(const VerifyCategoryStats& cs) {
    ObjectBuilder b;
    b.set("ok", ev::fromBool(cs.ok()));
    b.set("errors", ev::fromDouble(cs.errors));
    b.set("warnings", ev::fromDouble(cs.warnings));
    return b.get();
}

Value verifyReportToJs(const VerifyReport& rep) {
    ObjectBuilder o;
    o.set("ok", ev::fromBool(rep.ok));
    o.set("score", ev::fromDouble(rep.score));
    {
        ev::Persistent st(ev::fromUtf8(rep.strategy));
        o.set("strategy", st.get());
    }
    o.set("statesVisited", ev::fromDouble(rep.statesVisited));
    o.set("transitionsRun", ev::fromDouble(rep.transitionsRun));
    o.set("controlsDiscovered", ev::fromDouble(rep.controlsDiscovered));
    o.set("controlsCovered", ev::fromDouble(rep.controlsCovered));
    o.set("controlCoverage", ev::fromDouble(rep.controlCoverage));
    o.set("errorCount", ev::fromDouble(rep.errorCount));
    o.set("warningCount", ev::fromDouble(rep.warningCount));
    o.set("elapsedMs", ev::fromDouble(rep.elapsedMs));

    {
        ObjectBuilder cats;
        cats.set("eye", catStatsToJs(rep.catEye));
        cats.set("a11y", catStatsToJs(rep.catA11y));
        cats.set("themes", catStatsToJs(rep.catThemes));
        cats.set("ear", catStatsToJs(rep.catEar));
        cats.set("runtime", catStatsToJs(rep.catRuntime));
        cats.set("formal", catStatsToJs(rep.catFormal));
        o.set("categories", cats.get());
    }

    {
        ev::Persistent fps(hostArrayOf(rep.formalProofs.size(), [&](size_t i) -> Value {
            return verifyProofToJs(rep.formalProofs[i]);
        }));
        o.set("formalProofs", fps.get());
    }
    {
        ev::Persistent isArr(hostArrayOf(rep.issues.size(), [&](size_t i) -> Value {
            return verifyIssueToJs(rep.issues[i]);
        }));
        o.set("issues", isArr.get());
    }
    {
        ObjectBuilder sg;
        ev::Persistent nodes(hostArrayOf(rep.states.size(), [&](size_t i) -> Value {
            return buildVerifyStateJs(rep.states[i]);
        }));
        ev::Persistent edges(hostArrayOf(rep.edges.size(), [&](size_t i) -> Value {
            ObjectBuilder eb;
            ev::Persistent fh(ev::fromUtf8(rep.edges[i].fromHash));
            ev::Persistent th(ev::fromUtf8(rep.edges[i].toHash));
            ev::Persistent as(ev::fromUtf8(rep.edges[i].actionSig));
            ev::Persistent al(ev::fromUtf8(rep.edges[i].actionLabel));
            eb.set("from", fh.get());
            eb.set("to", th.get());
            eb.set("actionSig", as.get());
            eb.set("action", al.get());
            eb.set("visits", ev::fromDouble(rep.edges[i].visits));
            eb.set("newIssues", ev::fromDouble(rep.edges[i].newIssues));
            return eb.get();
        }));
        sg.set("nodes", nodes.get());
        sg.set("edges", edges.get());
        o.set("stateGraph", sg.get());
    }
    if (!rep.sheetPath.empty()) {
        ev::Persistent sp(ev::fromUtf8(rep.sheetPath));
        o.set("sheetPath", sp.get());
    }
    if (!rep.audioSpectrogramPath.empty()) {
        ev::Persistent ap(ev::fromUtf8(rep.audioSpectrogramPath));
        o.set("audioSpectrogramPath", ap.get());
    }
    return o.get();
}

Value jsVerifyState(Value, std::span<const Value> args) {
    engine::Engine* eng = hostEngine();
    if (!eng) return ev::throwError("bro.verify.state requires main-realm Engine access");
    VerifyConfig cfg;
    std::vector<VerifyFormalSpec> formalSpecs;
    VerifyCallbacks cb;
    if (!args.empty()) parseVerifyOptions(args[0], "bro.verify.state", cfg, formalSpecs, cb);

    VerifierErrorCaptureScope faultScope;
    engine::DocumentView docView;
    StateAuditOutput aud = auditCurrentState(*eng, docView, cfg, cb, nullptr, nullptr,
                                             faultScope.drain(), nullptr, "", 0);
    int errs = 0, warns = 0;
    for (const auto& iss : aud.issues) {
        if (iss.severity == "error") ++errs;
        else ++warns;
    }
    ObjectBuilder o;
    o.set("ok", ev::fromBool(errs == 0));
    o.set("score", ev::fromDouble(std::clamp(100.0 - errs * 15.0 - warns * 4.0, 0.0, 100.0)));
    o.set("errorCount", ev::fromDouble(errs));
    o.set("warningCount", ev::fromDouble(warns));
    o.set("state", buildVerifyStateJs(aud.state));
    o.set("view", buildVerifyViewJs(aud.state));
    {
        ev::Persistent isArr(hostArrayOf(aud.issues.size(), [&](size_t i) -> Value {
            return verifyIssueToJs(aud.issues[i]);
        }));
        o.set("issues", isArr.get());
    }
    return o.get();
}

Value jsVerifyFormal(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.verify.formal(specOrSpecs, opts?) requires a spec");
    std::vector<VerifyFormalSpec> specs;
    if (ev::isObject(args[0]) && !ev::isFunction(args[0])) {
        ev::Persistent p(args[0]);
        const uint32_t n = readArrayLength(p.get());
        if (n > 0) {
            for (uint32_t i = 0; i < n; ++i) {
                VerifyFormalSpec sp;
                std::string err;
                if (!parseOneFormalSpec(ev::getElement(p.get(), i), sp, err))
                    return ev::throwError(("bro.verify.formal: " + err).c_str());
                specs.push_back(std::move(sp));
            }
        } else {
            VerifyFormalSpec sp;
            std::string err;
            if (!parseOneFormalSpec(p.get(), sp, err))
                return ev::throwError(("bro.verify.formal: " + err).c_str());
            specs.push_back(std::move(sp));
        }
    } else {
        VerifyFormalSpec sp;
        std::string err;
        if (!parseOneFormalSpec(args[0], sp, err))
            return ev::throwError(("bro.verify.formal: " + err).c_str());
        if (args.size() > 1 && ev::isObject(args[1])) {
            const ev::Options op(args[1], "bro.verify.formal", {"name", "domainMin", "domainMax"});
            readOptStr(op, "name", sp.name);
            int dmin = sp.domainMin, dmax = sp.domainMax;
            if (readOptInt(op, "domainMin", dmin)) sp.domainMin = dmin;
            if (readOptInt(op, "domainMax", dmax)) sp.domainMax = dmax;
        }
        specs.push_back(std::move(sp));
    }

    std::vector<VerifyFormalProof> proofs;
    std::vector<VerifyIssue> issues;
    std::vector<VerifyAction> witnesses;
    runVerifyFormal(specs, proofs, issues, witnesses);

    bool allOk = true;
    for (const auto& p : proofs) {
        if (!p.proven || !p.safe) allOk = false;
    }
    ObjectBuilder o;
    o.set("ok", ev::fromBool(allOk));
    o.set("proofs", hostArrayOf(proofs.size(), [&](size_t i) -> Value { return verifyProofToJs(proofs[i]); }));
    o.set("issues", hostArrayOf(issues.size(), [&](size_t i) -> Value { return verifyIssueToJs(issues[i]); }));
    return o.get();
}

Value jsVerifySynthesizeInputs(Value, std::span<const Value> args) {
    if (args.empty()) return ev::throwTypeError("bro.verify.synthesizeInputs(fn, opts?) requires a function");
    std::string fnSrc, err;
    if (!extractJsFunctionSource(args[0], fnSrc, err)) {
        return ev::throwError(("bro.verify.synthesizeInputs: " + err).c_str());
    }
    int32_t dmin = -10000, dmax = 10000;
    uint32_t maxP = 32;
    if (args.size() > 1 && ev::isObject(args[1])) {
        const ev::Options op(args[1], "bro.verify.synthesizeInputs", {"domainMin", "domainMax", "maxPaths"});
        int lo = dmin, hi = dmax, mp = static_cast<int>(maxP);
        if (readOptInt(op, "domainMin", lo)) dmin = lo;
        if (readOptInt(op, "domainMax", hi)) dmax = hi;
        if (readOptInt(op, "maxPaths", mp) && mp > 0) maxP = static_cast<uint32_t>(mp);
    }
    FormalSynthesisResult res = synthesizeInputsForFunction(fnSrc, dmin, dmax, maxP);
    ObjectBuilder o;
    o.set("ok", ev::fromBool(res.error.empty()));
    if (!res.error.empty()) {
        ev::Persistent e(ev::fromUtf8(res.error));
        o.set("error", e.get());
    }
    {
        ev::Persistent pn(makeStringArrayJs(res.paramNames));
        o.set("paramNames", pn.get());
        ev::Persistent ins(hostArrayOf(res.inputs.size(), [&](size_t i) -> Value {
            return makeInt64JsArray(res.inputs[i]);
        }));
        o.set("inputs", ins.get());
        ev::Persistent hz(hostArrayOf(res.hazards.size(), [&](size_t i) -> Value {
            ObjectBuilder hb;
            ev::Persistent k(ev::fromUtf8(res.hazards[i].kind));
            ev::Persistent m(ev::fromUtf8(res.hazards[i].message));
            ev::Persistent w(makeInt64JsArray(res.hazards[i].witnessArgs));
            hb.set("kind", k.get());
            hb.set("message", m.get());
            hb.set("witnessArgs", w.get());
            return hb.get();
        }));
        o.set("hazards", hz.get());
    }
    return o.get();
}

Value jsVerifyRun(Value, std::span<const Value> args) {
    engine::Engine* eng = hostEngine();
    if (!eng) return ev::throwError("bro.verify.run requires main-realm Engine access");
    VerifyConfig cfg;
    std::vector<VerifyFormalSpec> formalSpecs;
    VerifyCallbacks cb;
    if (!args.empty()) parseVerifyOptions(args[0], "bro.verify.run", cfg, formalSpecs, cb);
    VerifyReport rep = runVerifyApp(*eng, cfg, formalSpecs, cb);
    return verifyReportToJs(rep);
}

}  // namespace

std::string verifyReportToJson(const VerifyReport& rep) {
    util::JsonOut j;
    j.beginObject()
        .key("ok").boolean(rep.ok)
        .key("score").number(rep.score, 2)
        .key("strategy").string(rep.strategy)
        .key("statesVisited").integer(rep.statesVisited)
        .key("transitionsRun").integer(rep.transitionsRun)
        .key("controlsDiscovered").integer(rep.controlsDiscovered)
        .key("controlsCovered").integer(rep.controlsCovered)
        .key("controlCoverage").number(rep.controlCoverage, 4)
        .key("errorCount").integer(rep.errorCount)
        .key("warningCount").integer(rep.warningCount)
        .key("elapsedMs").number(rep.elapsedMs, 1);

    auto writeCat = [&](const char* name, const VerifyCategoryStats& cs) {
        j.key(name).beginObject()
            .key("ok").boolean(cs.ok())
            .key("errors").integer(cs.errors)
            .key("warnings").integer(cs.warnings)
            .endObject();
    };
    j.key("categories").beginObject();
    writeCat("eye", rep.catEye);
    writeCat("a11y", rep.catA11y);
    writeCat("themes", rep.catThemes);
    writeCat("ear", rep.catEar);
    writeCat("runtime", rep.catRuntime);
    writeCat("formal", rep.catFormal);
    j.endObject();

    j.key("issues").beginArray();
    for (const auto& iss : rep.issues) {
        j.beginObject()
            .key("id").string(iss.id)
            .key("category").string(iss.category)
            .key("kind").string(iss.kind)
            .key("severity").string(iss.severity)
            .key("selector").string(iss.selector)
            .key("message").string(iss.message)
            .key("stepIndex").integer(iss.stepIndex);
        if (iss.hasContrast && !iss.suggestedHex.empty()) {
            j.key("suggestedHex").string(iss.suggestedHex);
        }
        j.key("minimalTrace").beginArray();
        const auto& tr = iss.minimalTrace.empty() ? iss.trace : iss.minimalTrace;
        for (const auto& step : tr) j.string(step);
        j.endArray();
        j.endObject();
    }
    j.endArray();
    j.key("formalProofs").beginArray();
    for (const auto& fp : rep.formalProofs) {
        j.beginObject()
            .key("name").string(fp.name)
            .key("status").string(fp.status)
            .key("proven").boolean(fp.proven)
            .key("safe").boolean(fp.safe)
            .key("smtCertified").boolean(fp.smtCertified)
            .key("certKind").string(fp.certKind)
            .key("proofStepsChecked").integer(static_cast<int64_t>(fp.proofStepsChecked))
            .key("elapsedMs").number(fp.elapsedMs, 2);
        if (!fp.paramNames.empty()) {
            j.key("paramNames").beginArray();
            for (const auto& pn : fp.paramNames) j.string(pn);
            j.endArray();
        }
        if (!fp.witnessArgs.empty()) {
            j.key("witnessArgs").beginArray();
            for (int64_t v : fp.witnessArgs) j.integer(v);
            j.endArray();
            if (fp.status == "COUNTEREXAMPLE" || fp.status == "HAZARD") {
                std::ostringstream sum;
                sum << "(";
                j.key("counterexample").beginObject();
                j.key("args").beginArray();
                for (int64_t v : fp.witnessArgs) j.integer(v);
                j.endArray();
                j.key("bindings").beginObject();
                for (size_t i = 0; i < fp.witnessArgs.size(); ++i) {
                    const std::string k =
                        i < fp.paramNames.size() ? fp.paramNames[i] : ("arg" + std::to_string(i));
                    j.key(k.c_str()).integer(fp.witnessArgs[i]);
                    if (i > 0) sum << ", ";
                    sum << k << "=" << fp.witnessArgs[i];
                }
                sum << ")";
                j.endObject();
                j.key("summary").string(sum.str());
                j.endObject();
            }
        }
        j.endObject();
    }
    j.endArray();
    if (!rep.sheetPath.empty()) j.key("sheetPath").string(rep.sheetPath);
    if (!rep.audioSpectrogramPath.empty()) j.key("audioSpectrogramPath").string(rep.audioSpectrogramPath);
    j.endObject();
    return j.take();
}

std::string formatVerifyTextSummary(const VerifyReport& rep) {
    std::ostringstream oss;
    oss << (rep.ok ? "PASS" : "FAIL") << " verify (score=" << static_cast<int>(std::lround(rep.score))
        << ", strategy=" << rep.strategy
        << ", states=" << rep.statesVisited
        << ", transitions=" << rep.transitionsRun
        << ", coverage=" << static_cast<int>(std::lround(rep.controlCoverage * 100.0)) << "%"
        << ", errors=" << rep.errorCount
        << ", warnings=" << rep.warningCount
        << ", " << static_cast<int>(std::lround(rep.elapsedMs)) << "ms)\n";
    for (const auto& iss : rep.issues) {
        oss << "  [" << iss.severity << "/" << iss.category << ":" << iss.kind << "] " << iss.message;
        if (!iss.suggestedHex.empty()) oss << " (suggest " << iss.suggestedHex << ")";
        oss << "\n";
        const auto& tr = iss.minimalTrace.empty() ? iss.trace : iss.minimalTrace;
        if (!tr.empty()) {
            oss << "    repro: ";
            for (size_t i = 0; i < tr.size(); ++i) {
                if (i > 0) oss << " -> ";
                oss << tr[i];
            }
            oss << "\n";
        }
    }
    return oss.str();
}

Value makeBroVerifyValue() {
    ObjectBuilder o;
    o.set("available", ev::fromBool(true));
    o.def("state", 1, jsVerifyState);
    o.def("auditState", 1, jsVerifyState);
    o.def("formal", 2, jsVerifyFormal);
    o.def("checkFormal", 2, jsVerifyFormal);
    o.def("synthesizeInputs", 2, jsVerifySynthesizeInputs);
    o.def("run", 1, jsVerifyRun);
    o.def("app", 1, jsVerifyRun);
    o.def("proveLayout", 1, jsVerifyProveLayout);
    o.def("repairLayout", 1, jsVerifyRepairLayout);
    o.def("verifyLowering", 2, jsVerifyLowering);
    o.def("verifyKernel", 2, jsVerifyKernel);
    o.def("verifyBundle", 2, jsVerifyBundle);
    o.def("verifyFrameGraph", 2, jsVerifyFrameGraph);
    return o.get();
}

void registerVerifyControlCommand(engine::Engine& engine) {
    engine.control().registerCommand(
        "verify",
        "[--steps=24] [--strategy=mcts|bfs|coverage|random] [--min-contrast=4.5] [--min-apca=45] "
        "[--min-ui-contrast=3.0] [--no-scene] [--no-audio] [--json] [--sheet=PATH]  "
        "autonomous perceptual + formal app verifier",
        [&engine](const engine::ControlCallPtr& call) {
            VerifyConfig cfg;
            cfg.maxSteps = static_cast<int>(call->number("steps", 24));
            const std::string strat = call->option("strategy", "mcts");
            if (!strat.empty()) cfg.strategy = strat;
            cfg.minContrast = call->number("min-contrast", 4.5);
            cfg.minApca = call->number("min-apca", 45.0);
            cfg.minUiContrast = call->number("min-ui-contrast", 3.0);
            if (call->flag("no-scene")) cfg.checkScene = false;
            if (call->flag("no-audio")) cfg.checkEar = false;
            cfg.sheetPath = call->option("sheet");
            if (cfg.sheetPath == "true") return call->fail("verify: --sheet=<file>");
            const bool wantJson = call->flag("json");

            std::vector<VerifyFormalSpec> specs;
            VerifyCallbacks cb;
            VerifyReport rep = runVerifyApp(engine, cfg, specs, cb);
            call->ok(wantJson ? verifyReportToJson(rep) : formatVerifyTextSummary(rep));
        });
}

}  // namespace bro::bronze_host
