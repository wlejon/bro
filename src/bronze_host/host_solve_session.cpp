#include "bronze_host/host_solve.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_values.h"

#include <brass/verify/bv_incremental.hpp>
#include <verify/bv_solver.hpp>

#include "check/prove_equiv.h"
#include "check/prove_equiv_heap.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {
namespace {

using brass::verify::BVContext;
using brass::verify::BVIncrementalSolver;
using brass::verify::BVNodeId;
using brass::verify::BVOp;
using brass::verify::IncrementalSolveResult;
using brass::verify::SolveOutcome;

struct TrackedAssertionMeta {
    uint32_t tag = 0;
    uint32_t scopeDepth = 0;
    std::string label;
    BVNodeId cond = 0;
};

struct SolverSession {
    std::mutex mtx;
    BVContext ctx;
    BVIncrementalSolver inc{ctx};
    std::vector<std::string> varNames;
    std::vector<uint32_t> varIndices;
    std::vector<BVNodeId> argNodes;
    std::unordered_map<std::string, uint32_t> varIdxByName;
    std::vector<TrackedAssertionMeta> tracked;
    std::vector<BVNodeId> assertedConds;
    uint32_t scopeDepth = 0;
    uint32_t nextTag = 1;
    uint32_t maxConflicts = 10000;
    uint64_t timeoutMs = 0;
    std::vector<uint64_t> lastModel;
    bool hasLastModel = false;
    bool disposed = false;

    uint32_t ensureVar(const std::string& name) {
        auto it = varIdxByName.find(name);
        if (it != varIdxByName.end()) return it->second;
        BVNodeId raw32 = ctx.make_var(name, 32);
        uint32_t vIdx = static_cast<uint32_t>(ctx.vars().size() - 1);
        BVNodeId sext = ctx.make_sext(raw32, 32);
        uint32_t pos = static_cast<uint32_t>(varNames.size());
        varIdxByName[name] = pos;
        varNames.push_back(name);
        varIndices.push_back(vIdx);
        argNodes.push_back(sext);
        return pos;
    }

    bool lowerPredicate(std::string_view fnOrExpr, BVNodeId& outNode, std::string& outErr) {
        std::string src(fnOrExpr);
        auto isFunc = [&](const std::string& s) {
            return s.find("=>") != std::string::npos || s.rfind("function", 0) == 0;
        };
        std::string wrapped;
        if (isFunc(src)) {
            wrapped = "const __sess_pred = " + src + ";\n";
        } else {
            std::ostringstream os;
            os << "const __sess_pred = (";
            for (size_t i = 0; i < varNames.size(); ++i) {
                if (i > 0) os << ", ";
                os << varNames[i];
            }
            os << ") => (" << src << ");\n";
            wrapped = os.str();
        }

        bronze::il::Module mod;
        if (!bronze::check::lowerSingleSourceForEquiv(wrapped, "session_pred.js", mod, &outErr)) {
            return false;
        }
        if (std::string fv = bronze::check::freeVariableReason(mod); !fv.empty()) {
            outErr = fv;
            return false;
        }
        const bronze::il::Function* fn = nullptr;
        for (const auto& f : mod.functions) {
            if (f.isExternal || f.isEntryPoint || f.name == "main") continue;
            if (f.name == "__sess_pred" || f.displayName == "__sess_pred") { fn = &f; break; }
            if (!fn) fn = &f;
        }
        if (!fn) {
            outErr = "no predicate function found";
            return false;
        }

        uint32_t firstSrc = static_cast<uint32_t>(fn->firstSourceParam());
        std::vector<BVNodeId> callArgs;
        for (size_t i = firstSrc; i < fn->params.size(); ++i) {
            std::string pname = fn->params[i].name;
            if (pname.empty()) pname = "arg_" + std::to_string(i - firstSrc);
            uint32_t pos = ensureVar(pname);
            callArgs.push_back(argNodes[pos]);
        }

        bronze::check::SymbolicHeapTable heapTable(ctx, false);
        heapTable.setNumericParams(true);
        BVNodeId ret = 0;
        if (!bronze::check::evalIlFunctionSymbolic(ctx, mod, *fn, callArgs, true,
                                                   &ret, &outErr, &heapTable)) {
            return false;
        }
        outNode = ret;
        return true;
    }

    IncrementalSolveResult runSolve(std::vector<std::string>& outCoreLabels) {
        outCoreLabels.clear();
        std::vector<uint32_t> activeTags;
        std::unordered_map<uint32_t, std::string> tagToLabel;
        for (const auto& t : tracked) {
            if (t.scopeDepth <= scopeDepth) {
                activeTags.push_back(t.tag);
                tagToLabel[t.tag] = t.label;
            }
        }
        IncrementalSolveResult res = activeTags.empty()
            ? inc.solve({}, maxConflicts, timeoutMs)
            : inc.solve_tracked(activeTags, maxConflicts, timeoutMs);
        if (res.status == SolveOutcome::Sat) {
            lastModel = res.model;
            hasLastModel = true;
        } else if (res.status == SolveOutcome::Unsat) {
            for (uint32_t t : res.unsat_core_tags) {
                auto it = tagToLabel.find(t);
                if (it != tagToLabel.end()) outCoreLabels.push_back(it->second);
            }
        }
        return res;
    }
};

Value buildSessionModelObj(const SolverSession& sess, const std::vector<uint64_t>& model) {
    ObjectBuilder m;
    for (size_t i = 0; i < sess.varNames.size(); ++i) {
        uint32_t vi = sess.varIndices[i];
        int32_t sv = (vi < model.size())
            ? static_cast<int32_t>(static_cast<uint32_t>(model[vi]))
            : 0;
        m.set(sess.varNames[i].c_str(), ev::fromDouble(static_cast<double>(sv)));
    }
    return m.get();
}

Value buildSessionCertObj(const SolverSession& sess,
                          const IncrementalSolveResult& res,
                          const std::vector<std::string>& coreLabels,
                          double elapsedMs) {
    ObjectBuilder out;
    const char* tag = (res.status == SolveOutcome::Sat) ? "sat"
                    : (res.status == SolveOutcome::Unsat) ? "unsat" : "unknown";
    ev::Persistent stStr(ev::fromUtf8(tag));
    out.set("status", stStr.get());
    out.set("sat", ev::fromBool(res.status == SolveOutcome::Sat));
    out.set("unsat", ev::fromBool(res.status == SolveOutcome::Unsat));
    out.set("solveTimeMs", ev::fromDouble(elapsedMs));
    out.set("conflicts", ev::fromDouble(static_cast<double>(res.conflicts)));
    if (res.status == SolveOutcome::Sat) {
        out.set("model", buildSessionModelObj(sess, res.model));
    } else {
        out.set("model", ev::null());
        if (!coreLabels.empty()) {
            Value arr = hostArrayOf(coreLabels.size(), [&](size_t i) -> Value {
                return ev::fromUtf8(coreLabels[i]);
            });
            out.set("unsatCore", arr);
        }
    }
    return out.get();
}

Value jsCreateSolverSession(Value, std::span<const Value> args) {
    auto sess = std::make_shared<SolverSession>();
    if (hasArg(args, 0) && ev::isObject(args[0])) {
        ev::Persistent opts(args[0]);
        Value mc = ev::getProperty(opts.get(), "maxConflicts");
        if (mc.isNumber() && mc.asNumber() >= 1.0 && mc.asNumber() <= 4294967295.0) {
            sess->maxConflicts = static_cast<uint32_t>(mc.asNumber());
        }
        Value tm = ev::getProperty(opts.get(), "timeoutMs");
        if (tm.isNumber() && std::isfinite(tm.asNumber()) && tm.asNumber() >= 0.0) {
            sess->timeoutMs = static_cast<uint64_t>(tm.asNumber());
        }
    }

    ObjectBuilder obj;

    obj.def("var", 3, [sess](Value, std::span<const Value> callArgs) -> Value {
        std::lock_guard<std::mutex> lk(sess->mtx);
        if (sess->disposed) return ev::throwError("bro.solver: session disposed");
        if (!hasArg(callArgs, 0) || !callArgs[0].isString()) {
            return ev::throwError("bro.solver.var(name, lo?, hi?): name must be a string");
        }
        std::string name = ev::toUtf8(callArgs[0]);
        uint32_t pos = sess->ensureVar(name);
        BVNodeId node = sess->argNodes[pos];
        if (hasArg(callArgs, 1) && callArgs[1].isNumber()) {
            int64_t lo = static_cast<int64_t>(callArgs[1].asNumber());
            BVNodeId c = sess->ctx.make_binary(BVOp::Sge, node,
                sess->ctx.make_const(static_cast<uint64_t>(lo), 64), 1);
            sess->assertedConds.push_back(c);
            sess->inc.assert_true(c);
        }
        if (hasArg(callArgs, 2) && callArgs[2].isNumber()) {
            int64_t hi = static_cast<int64_t>(callArgs[2].asNumber());
            BVNodeId c = sess->ctx.make_binary(BVOp::Sle, node,
                sess->ctx.make_const(static_cast<uint64_t>(hi), 64), 1);
            sess->assertedConds.push_back(c);
            sess->inc.assert_true(c);
        }
        return ev::fromUtf8(name);
    });

    obj.def("assert", 2, [sess](Value thisVal, std::span<const Value> callArgs) -> Value {
        std::lock_guard<std::mutex> lk(sess->mtx);
        if (sess->disposed) return ev::throwError("bro.solver: session disposed");
        if (!hasArg(callArgs, 0)) {
            return ev::throwError("bro.solver.assert(fnOrExpr, label?): missing constraint");
        }
        std::string src, err;
        if (!extractJsFunctionSource(callArgs[0], src, err)) {
            return ev::throwError(("bro.solver.assert: " + err).c_str());
        }
        BVNodeId ret = 0;
        if (!sess->lowerPredicate(src, ret, err)) {
            return ev::throwError(("bro.solver.assert: " + err).c_str());
        }
        BVNodeId cond = (sess->ctx.width(ret) == 1)
            ? ret
            : sess->ctx.make_binary(BVOp::Ne, ret, sess->ctx.make_const(0, sess->ctx.width(ret)), 1);
        sess->assertedConds.push_back(cond);

        if (hasArg(callArgs, 1) && callArgs[1].isString()) {
            std::string label = ev::toUtf8(callArgs[1]);
            uint32_t tag = sess->nextTag++;
            sess->tracked.push_back({tag, sess->scopeDepth, std::move(label), cond});
            sess->inc.add_tracked_assertion(cond, tag);
        } else {
            sess->inc.assert_true(cond);
        }
        return thisVal;
    });

    obj.def("push", 0, [sess](Value thisVal, std::span<const Value>) -> Value {
        std::lock_guard<std::mutex> lk(sess->mtx);
        if (sess->disposed) return ev::throwError("bro.solver: session disposed");
        sess->inc.push();
        ++sess->scopeDepth;
        return thisVal;
    });

    obj.def("pop", 0, [sess](Value thisVal, std::span<const Value>) -> Value {
        std::lock_guard<std::mutex> lk(sess->mtx);
        if (sess->disposed) return ev::throwError("bro.solver: session disposed");
        if (sess->scopeDepth > 0) {
            sess->inc.pop();
            --sess->scopeDepth;
            while (!sess->tracked.empty() && sess->tracked.back().scopeDepth > sess->scopeDepth) {
                sess->tracked.pop_back();
            }
        }
        return thisVal;
    });

    obj.def("blockModel", 0, [sess](Value thisVal, std::span<const Value>) -> Value {
        std::lock_guard<std::mutex> lk(sess->mtx);
        if (sess->disposed) return ev::throwError("bro.solver: session disposed");
        if (sess->hasLastModel) {
            sess->inc.block_model(sess->varIndices, sess->lastModel);
        }
        return thisVal;
    });

    obj.def("solve", 0, [sess](Value, std::span<const Value>) -> Value {
        std::lock_guard<std::mutex> lk(sess->mtx);
        if (sess->disposed) return ev::throwError("bro.solver: session disposed");
        std::vector<std::string> core;
        IncrementalSolveResult res = sess->runSolve(core);
        if (res.status != SolveOutcome::Sat) return ev::null();
        return buildSessionModelObj(*sess, res.model);
    });

    obj.def("solveWithCert", 0, [sess](Value, std::span<const Value>) -> Value {
        std::lock_guard<std::mutex> lk(sess->mtx);
        if (sess->disposed) return ev::throwError("bro.solver: session disposed");
        auto t0 = std::chrono::steady_clock::now();
        std::vector<std::string> core;
        IncrementalSolveResult res = sess->runSolve(core);
        double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0).count();
        return buildSessionCertObj(*sess, res, core, ms);
    });

    obj.def("solveAsync", 0, [sess](Value, std::span<const Value>) -> Value {
        return launchCustomSolveAsync([sess]() -> AsyncResultBuilder {
            std::lock_guard<std::mutex> lk(sess->mtx);
            if (sess->disposed) {
                return [](std::string& err) -> Value {
                    err = "bro.solver.solveAsync: session disposed";
                    return ev::undefined();
                };
            }
            auto t0 = std::chrono::steady_clock::now();
            std::vector<std::string> core;
            IncrementalSolveResult res = sess->runSolve(core);
            double ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();
            return [sess, res = std::move(res), core = std::move(core), ms](std::string&) mutable -> Value {
                std::lock_guard<std::mutex> glk(sess->mtx);
                return buildSessionCertObj(*sess, res, core, ms);
            };
        });
    });

    auto handleOptimize = [sess](std::span<const Value> callArgs, bool minimize) -> Value {
        std::lock_guard<std::mutex> lk(sess->mtx);
        if (sess->disposed) return ev::throwError("bro.solver: session disposed");
        if (!hasArg(callArgs, 0)) {
            return ev::throwError("bro.solver.minimize/maximize: missing objective");
        }
        std::string src, err;
        if (!extractJsFunctionSource(callArgs[0], src, err)) {
            return ev::throwError(("bro.solver: " + err).c_str());
        }
        BVNodeId objNode = 0;
        if (!sess->lowerPredicate(src, objNode, err)) {
            return ev::throwError(("bro.solver: " + err).c_str());
        }
        auto t0 = std::chrono::steady_clock::now();
        int64_t optVal = 0;
        sess->inc.push();
        for (const auto& t : sess->tracked) {
            if (t.scopeDepth <= sess->scopeDepth) {
                sess->inc.assert_true(t.cond);
            }
        }
        IncrementalSolveResult res = sess->inc.optimize(
            objNode, minimize, true, sess->maxConflicts, sess->timeoutMs, &optVal);
        sess->inc.pop();
        double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0).count();
        if (res.status == SolveOutcome::Sat) {
            sess->lastModel = res.model;
            sess->hasLastModel = true;
        }
        ev::Persistent certV(buildSessionCertObj(*sess, res, {}, ms));
        ObjectBuilder objOut(certV.get());
        if (res.status == SolveOutcome::Sat) {
            objOut.set("optimal", ev::fromBool(res.optimal));
            objOut.set("objectiveValue", ev::fromDouble(static_cast<double>(optVal)));
        }
        return objOut.get();
    };

    obj.def("minimize", 1, [handleOptimize](Value, std::span<const Value> a) -> Value {
        return handleOptimize(a, true);
    });
    obj.def("maximize", 1, [handleOptimize](Value, std::span<const Value> a) -> Value {
        return handleOptimize(a, false);
    });

    obj.def("toSmt2", 0, [sess](Value, std::span<const Value>) -> Value {
        std::lock_guard<std::mutex> lk(sess->mtx);
        if (sess->disposed) return ev::throwError("bro.solver: session disposed");
        BVNodeId conj = sess->ctx.make_const(1, 1);
        for (BVNodeId c : sess->assertedConds) {
            conj = sess->ctx.make_binary(BVOp::And, conj, c, 1);
        }
        std::string smt = sess->ctx.export_smt2(conj, "bro.solver session");
        return ev::fromUtf8(smt);
    });

    obj.def("dispose", 0, [sess](Value, std::span<const Value>) -> Value {
        std::lock_guard<std::mutex> lk(sess->mtx);
        sess->disposed = true;
        sess->tracked.clear();
        sess->assertedConds.clear();
        return ev::undefined();
    });

    return obj.get();
}

}  // namespace

void attachBroSolverSessionApi(Value broObj) {
    if (!ev::isObject(broObj)) return;
    ObjectBuilder bro(broObj);
    bro.def("solver", 1, jsCreateSolverSession);
}

}  // namespace bro::bronze_host
