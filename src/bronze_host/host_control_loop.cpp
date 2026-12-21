// Closed-loop agent verification & time-travel control commands
// (docs/agent-control.md):
//   - prove-layout   : formal CSS layout proof (`bro.verify.proveLayout`)
//   - repair-layout  : heuristic or CEGIS live CSS repair (`bro.verify.repairLayout`)
//   - snapshot       : checkpoint DOM + tracked dynamics/scene/table state via `bro.timeline`
//   - timeline-track : attach a live dynamics world, scene, table, or DOM root to the timeline
//   - branch         : list or create/checkout a timeline branch
//   - restore        : restore a commit hash or branch and flush layout
//   - diff           : structural diff between two timeline commits/branches
//   - check-app      : single-command production gate (proveLayout + verify.state + viewport)

#include "bronze_host/host_control.h"
#include "bronze_host/eval_jit.h"

#include "engine/control.h"
#include "engine/engine.h"
#include "util/json_out.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <string>

namespace bro::bronze_host {

namespace {

namespace ev = bronze::embed;
using Value = bronze::Value;

std::string jsQuote(const std::string& s) {
    util::JsonOut j;
    j.string(s);
    return j.take();
}

std::string fmtNum(double d) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.12g", d);
    return buf;
}

void evalJsonCommand(engine::Engine& engine, const engine::ControlCallPtr& call, const std::string& jsCode) {
    auto res = evalScriptJitResult(engine, jsCode, "<bro-ctl loop>");
    if (res.thrown) {
        std::string msg = ev::toUtf8(res.value);
        if (ev::isObject(res.value)) {
            Value mv = ev::getProperty(res.value, "message");
            if (ev::isString(mv)) msg = ev::toUtf8(mv);
        }
        call->fail(msg);
        return;
    }
    call->ok(ev::toUtf8(res.value));
}

bool readFiniteOpt(const engine::ControlCallPtr& call, const char* key, double fallback,
                   double& out, std::string& err) {
    const double v = call->number(key, fallback);
    if (!std::isfinite(v)) {
        err = std::string("invalid non-finite value for --") + key;
        return false;
    }
    out = v;
    return true;
}

bool buildLayoutOptsJs(const engine::ControlCallPtr& call, bool includeRepair,
                       bool readMinApcaFlag, std::string& out, std::string& err) {
    double wMin = 320.0, wMax = 1440.0, fMin = 1.0, fMax = 1.0;
    double minItem = 0.0, minWcag = 0.0, minApca = 0.0;
    if (!readFiniteOpt(call, "min-width", 320.0, wMin, err) ||
        !readFiniteOpt(call, "max-width", 1440.0, wMax, err) ||
        !readFiniteOpt(call, "min-font-scale", 1.0, fMin, err) ||
        !readFiniteOpt(call, "max-font-scale", 1.0, fMax, err) ||
        !readFiniteOpt(call, "min-item-width", 0.0, minItem, err) ||
        !readFiniteOpt(call, "min-wcag", 0.0, minWcag, err) ||
        !readFiniteOpt(call, readMinApcaFlag ? "min-apca" : "layout-min-apca", 0.0, minApca, err)) {
        return false;
    }
    const bool checkMedia = !call->flag("no-media");
    const bool recursive = !call->flag("no-recursive");

    std::ostringstream oss;
    oss << "{ widthRange: [" << fmtNum(wMin) << ", " << fmtNum(wMax) << "]"
        << ", fontScaleRange: [" << fmtNum(fMin) << ", " << fmtNum(fMax) << "]"
        << ", minItemWidth: " << fmtNum(minItem)
        << ", minWcag: " << fmtNum(minWcag)
        << ", minApca: " << fmtNum(minApca)
        << ", checkMedia: " << (checkMedia ? "true" : "false")
        << ", recursive: " << (recursive ? "true" : "false");
    if (includeRepair) {
        std::string mode = call->option("mode", call->flag("cegis") ? "cegis" : "heuristic");
        double fidelity = 0.05, maxItersD = 6.0;
        if (!readFiniteOpt(call, "fidelity", 0.05, fidelity, err) ||
            !readFiniteOpt(call, "max-iters", 6.0, maxItersD, err)) {
            return false;
        }
        const int maxIters = std::clamp(static_cast<int>(maxItersD), 1, 16);
        oss << ", mode: " << jsQuote(mode)
            << ", fidelityWeight: " << fmtNum(fidelity)
            << ", maxIters: " << maxIters;
    }
    oss << " }";
    out = oss.str();
    return true;
}

constexpr const char* kEnsureTimelinePrelude = R"JS(
  if (!globalThis.__broCtlTimeline) {
    if (!globalThis.bro || !bro.timeline || typeof bro.timeline.create !== 'function') {
      throw new Error('bro.timeline is not available in this realm');
    }
    var __tl = bro.timeline.create();
    var __domRoot = (typeof document !== 'undefined') ? (document.querySelector(__domSel) || document.body) : null;
    if (__domRoot) __tl.trackDom('dom', __domRoot);
    globalThis.__broCtlTimeline = { tl: __tl, tracks: __domRoot ? ['dom'] : [], domSel: __domSel };
  }
  var __ctlTl = globalThis.__broCtlTimeline;
)JS";

void cmdProveLayout(engine::Engine& engine, const engine::ControlCallPtr& call) {
    const std::string sel = call->arg(0, "body");
    std::string opts, err;
    if (!buildLayoutOptsJs(call, false, true, opts, err)) return call->fail(err);
    std::ostringstream js;
    js << "(() => {\n"
       << "  const el = document.querySelector(" << jsQuote(sel) << ");\n"
       << "  if (!el) throw new Error('nothing matches ' + " << jsQuote(sel) << ");\n"
       << "  return JSON.stringify(bro.verify.proveLayout(el, " << opts << "), null, 2);\n"
       << "})()";
    evalJsonCommand(engine, call, js.str());
}

void cmdRepairLayout(engine::Engine& engine, const engine::ControlCallPtr& call) {
    const std::string sel = call->arg(0, "body");
    std::string opts, err;
    if (!buildLayoutOptsJs(call, true, true, opts, err)) return call->fail(err);
    std::ostringstream js;
    js << "(() => {\n"
       << "  const el = document.querySelector(" << jsQuote(sel) << ");\n"
       << "  if (!el) throw new Error('nothing matches ' + " << jsQuote(sel) << ");\n"
       << "  return JSON.stringify(bro.verify.repairLayout(el, " << opts << "), null, 2);\n"
       << "})()";
    evalJsonCommand(engine, call, js.str());
}

void cmdTimelineTrack(engine::Engine& engine, const engine::ControlCallPtr& call) {
    const std::string kind = call->arg(0);
    const std::string expr = call->arg(1);
    if (kind.empty() || expr.empty()) {
        return call->fail("usage: timeline-track <dom|dynamics|scene|table> <jsExpr> [--name=KEY] [--bodies=EXPR]");
    }
    const std::string name = call->option("name", kind);
    const std::string bodiesExpr = call->option("bodies", "[]");
    const std::string domSel = call->option("dom", "body");

    std::ostringstream js;
    js << "(() => {\n"
       << "  var __domSel = " << jsQuote(domSel) << ";\n"
       << kEnsureTimelinePrelude
       << "  var __target = (" << expr << ");\n"
       << "  var __name = " << jsQuote(name) << ";\n"
       << "  var __kind = " << jsQuote(kind) << ";\n"
       << "  if (__kind === 'dom') {\n"
       << "    var __el = (typeof __target === 'string') ? document.querySelector(__target) : __target;\n"
       << "    if (!__el) throw new Error('timeline-track dom: element not found');\n"
       << "    __ctlTl.tl.trackDom(__name, __el);\n"
       << "  } else if (__kind === 'dynamics') {\n"
       << "    var __bodies = (" << bodiesExpr << ");\n"
       << "    __ctlTl.tl.trackDynamics(__name, __target, __bodies);\n"
       << "  } else if (__kind === 'scene') {\n"
       << "    __ctlTl.tl.trackScene(__name, __target);\n"
       << "  } else if (__kind === 'table') {\n"
       << "    __ctlTl.tl.trackTable(__name, __target);\n"
       << "  } else {\n"
       << "    throw new Error('timeline-track: unknown kind ' + __kind + ' (expected dom|dynamics|scene|table)');\n"
       << "  }\n"
       << "  if (__ctlTl.tracks.indexOf(__name) < 0) __ctlTl.tracks.push(__name);\n"
       << "  return JSON.stringify({ tracked: __name, kind: __kind, tracks: __ctlTl.tracks }, null, 2);\n"
       << "})()";
    evalJsonCommand(engine, call, js.str());
}

void cmdSnapshot(engine::Engine& engine, const engine::ControlCallPtr& call) {
    const std::string label = call->arg(0, "snapshot");
    const std::string domSel = call->option("dom", "body");
    std::ostringstream js;
    js << "(() => {\n"
       << "  var __domSel = " << jsQuote(domSel) << ";\n"
       << kEnsureTimelinePrelude
       << "  var __hash = __ctlTl.tl.checkpoint(" << jsQuote(label) << ");\n"
       << "  var __hd = __ctlTl.tl.head();\n"
       << "  return JSON.stringify({ hash: __hash, branch: __hd.branch, seq: __hd.seq, label: " << jsQuote(label)
       << ", tracks: __ctlTl.tracks }, null, 2);\n"
       << "})()";
    evalJsonCommand(engine, call, js.str());
}

void cmdBranch(engine::Engine& engine, const engine::ControlCallPtr& call) {
    const std::string name = call->arg(0);
    const std::string fromRef = call->option("from");
    const bool doCheckout = call->flag("checkout") || call->flag("switch");
    const std::string domSel = call->option("dom", "body");
    std::ostringstream js;
    js << "(() => {\n"
       << "  var __domSel = " << jsQuote(domSel) << ";\n"
       << kEnsureTimelinePrelude;
    if (name.empty()) {
        js << "  var __hd = __ctlTl.tl.head();\n"
           << "  return JSON.stringify({ current: __hd.branch, head: __hd.hash, branches: __ctlTl.tl.branches() }, null, 2);\n";
    } else {
        js << "  var __h = " << (fromRef.empty()
                                     ? ("__ctlTl.tl.branch(" + jsQuote(name) + ")")
                                     : ("__ctlTl.tl.branch(" + jsQuote(name) + ", " + jsQuote(fromRef) + ")"))
           << ";\n";
        if (doCheckout) {
            js << "  var __co = __ctlTl.tl.checkout(" << jsQuote(name) << ");\n"
               << "  return JSON.stringify({ branch: __co.branch, hash: __co.hash, checkedOut: true, restoredTracks: __co.restoredTracks }, null, 2);\n";
        } else {
            js << "  var __hd = __ctlTl.tl.head();\n"
               << "  return JSON.stringify({ branch: " << jsQuote(name)
               << ", hash: __h, checkedOut: false, current: __hd.branch }, null, 2);\n";
        }
    }
    js << "})()";
    evalJsonCommand(engine, call, js.str());
    if (doCheckout) {
        if (dom::Document* doc = engine.document()) engine.flushLayoutForRead(doc);
    }
}

void cmdRestore(engine::Engine& engine, const engine::ControlCallPtr& call) {
    const std::string ref = call->arg(0);
    if (ref.empty()) return call->fail("usage: restore <commitHash|branchName>");
    std::ostringstream js;
    js << "(() => {\n"
       << "  if (!globalThis.__broCtlTimeline) throw new Error('no timeline snapshots yet (run snapshot first)');\n"
       << "  var __r = globalThis.__broCtlTimeline.tl.restore(" << jsQuote(ref) << ");\n"
       << "  return JSON.stringify(__r, null, 2);\n"
       << "})()";
    evalJsonCommand(engine, call, js.str());
    if (dom::Document* doc = engine.document()) engine.flushLayoutForRead(doc);
}

void cmdDiff(engine::Engine& engine, const engine::ControlCallPtr& call) {
    const std::string refA = call->arg(0);
    const std::string refB = call->arg(1);
    if (refA.empty()) return call->fail("usage: diff <refA> [refB]");
    std::ostringstream js;
    js << "(() => {\n"
       << "  if (!globalThis.__broCtlTimeline) throw new Error('no timeline snapshots yet (run snapshot first)');\n"
       << "  var __tl = globalThis.__broCtlTimeline.tl;\n"
       << "  var __b = " << (refB.empty() ? std::string("__tl.head().hash") : jsQuote(refB)) << ";\n"
       << "  if (!__b) throw new Error('no target commit for diff');\n"
       << "  return JSON.stringify(__tl.diff(" << jsQuote(refA) << ", __b), null, 2);\n"
       << "})()";
    evalJsonCommand(engine, call, js.str());
}

void cmdCheckApp(engine::Engine& engine, const engine::ControlCallPtr& call) {
    const std::string sel = call->arg(0, "body");
    std::string layoutOpts, err;
    if (!buildLayoutOptsJs(call, false, false, layoutOpts, err)) return call->fail(err);
    double minContrast = 4.5, minApca = 45.0;
    if (!readFiniteOpt(call, "min-contrast", 4.5, minContrast, err) ||
        !readFiniteOpt(call, "min-apca", 45.0, minApca, err)) {
        return call->fail(err);
    }
    const int vpW = engine.viewportWidth();
    const int vpH = engine.viewportHeight();

    std::ostringstream js;
    js << "(() => {\n"
       << "  const el = document.querySelector(" << jsQuote(sel) << ");\n"
       << "  if (!el) throw new Error('nothing matches ' + " << jsQuote(sel) << ");\n"
       << "  const layout = bro.verify.proveLayout(el, " << layoutOpts << ");\n"
       << "  const audit = bro.verify.state({ minContrast: " << fmtNum(minContrast)
       << ", minApca: " << fmtNum(minApca) << " });\n"
       << "  const ok = (layout.proven === true) && (audit.errorCount === 0);\n"
       << "  const dpr = (typeof window !== 'undefined' && typeof window.devicePixelRatio === 'number') ? window.devicePixelRatio : 1;\n"
       << "  return JSON.stringify({\n"
       << "    ok,\n"
       << "    viewport: { width: " << vpW << ", height: " << vpH << ", deviceScale: dpr },\n"
       << "    layout,\n"
       << "    audit: {\n"
       << "      ok: audit.ok,\n"
       << "      score: audit.score,\n"
       << "      errorCount: audit.errorCount,\n"
       << "      warningCount: audit.warningCount,\n"
       << "      issues: audit.issues || [],\n"
       << "    },\n"
       << "  }, null, 2);\n"
       << "})()";
    evalJsonCommand(engine, call, js.str());
}

}  // namespace

void registerControlLoopCommands(engine::Engine& engine) {
    engine::ControlServer& s = engine.control();
    s.registerCommand(
        "prove-layout",
        "[selector=body] [--min-width=320] [--max-width=1440] [--min-font-scale=1] [--max-font-scale=1] "
        "[--min-item-width=0] [--min-wcag=0] [--min-apca=0] [--no-media] [--no-recursive]  "
        "formal CSS layout proof (JSON)",
        [&engine](const engine::ControlCallPtr& c) { cmdProveLayout(engine, c); });

    s.registerCommand(
        "repair-layout",
        "[selector=body] [--cegis | --mode=cegis|heuristic] [--fidelity=0.05] [--max-iters=6] "
        "[--min-width=320] [--max-width=1440] [--min-item-width=0] [--no-media] [--no-recursive]  "
        "live CSS layout repair + re-proof (JSON)",
        [&engine](const engine::ControlCallPtr& c) { cmdRepairLayout(engine, c); });

    s.registerCommand(
        "timeline-track",
        "<dom|dynamics|scene|table> <jsExpr> [--name=KEY] [--bodies=EXPR]  "
        "attach a live subsystem to the bro-ctl timeline",
        [&engine](const engine::ControlCallPtr& c) { cmdTimelineTrack(engine, c); });

    s.registerCommand(
        "snapshot",
        "[label] [--dom=body]  checkpoint DOM and tracked subsystems onto bro.timeline (JSON)",
        [&engine](const engine::ControlCallPtr& c) { cmdSnapshot(engine, c); });

    s.registerCommand(
        "branch",
        "[name] [--from=REF] [--checkout]  list branches or create/checkout a timeline branch (JSON)",
        [&engine](const engine::ControlCallPtr& c) { cmdBranch(engine, c); });

    s.registerCommand(
        "restore",
        "<commitHash|branchName>  restore a timeline snapshot and flush layout (JSON)",
        [&engine](const engine::ControlCallPtr& c) { cmdRestore(engine, c); });

    s.registerCommand(
        "diff",
        "<refA> [refB=HEAD]  structural diff between two timeline commits/branches (JSON)",
        [&engine](const engine::ControlCallPtr& c) { cmdDiff(engine, c); });

    s.registerCommand(
        "check-app",
        "[selector=body] [--min-width=320] [--max-width=1440] [--min-item-width=0] [--no-media] "
        "[--min-contrast=4.5] [--min-apca=45]  combined layout proof + visual audit gate (JSON)",
        [&engine](const engine::ControlCallPtr& c) { cmdCheckApp(engine, c); });
}

}  // namespace bro::bronze_host
