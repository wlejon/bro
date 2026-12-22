#include "bronze_host/host_verify.h"

#include "bronze_host/host_solve.h"
#include "check/certified_solve_helper.h"
#include "check/fuzz_fn.h"
#include "check/prove_fn.h"
#include "check/solve_fn.h"
#include "util/time.h"

#include <verify/bv_solver.hpp>

#include <algorithm>
#include <cstdint>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

std::string tupleKey(const std::vector<int64_t>& vals) {
    std::string out;
    for (size_t i = 0; i < vals.size(); ++i) {
        if (i > 0) out.push_back(',');
        out += std::to_string(vals[i]);
    }
    return out;
}

std::string formatWitnessSummary(const std::vector<std::string>& names,
                                 const std::vector<int64_t>& vals) {
    std::ostringstream oss;
    oss << "(";
    const size_t n = std::max(names.size(), vals.size());
    for (size_t i = 0; i < n; ++i) {
        if (i > 0) oss << ", ";
        if (i < names.size()) oss << names[i] << "=";
        if (i < vals.size()) oss << vals[i];
        else oss << "?";
    }
    oss << ")";
    return oss.str();
}

VerifyAction buildWitnessAction(const VerifyFormalSpec& spec,
                                const std::vector<int64_t>& vals,
                                bool isCounterexample,
                                size_t variantIndex) {
    VerifyAction act;
    act.kind = VerifyAction::Kind::FormalWitness;
    act.formalSpecName = spec.name;
    act.formalSubmitTarget = spec.submitControl;
    act.isFormalCounterexample = isCounterexample;
    const size_t n = std::min(spec.controls.size(), vals.size());
    std::ostringstream label;
    label << (isCounterexample ? "formal-witness[" : "formal-vector[") << spec.name << "]: ";
    std::ostringstream sig;
    sig << "FormalWitness:" << spec.name << ":" << (isCounterexample ? "cex:" : "vec:") << variantIndex << ":";
    std::ostringstream ctl;
    for (size_t i = 0; i < n; ++i) {
        const std::string vs = std::to_string(vals[i]);
        act.formalAssignments.emplace_back(spec.controls[i], vs);
        if (i > 0) {
            label << ", ";
            sig << ",";
            ctl << "\n";
        }
        label << spec.controls[i] << "=" << vs;
        sig << vs;
        ctl << "# set " << spec.controls[i] << " = " << vs;
    }
    if (!spec.submitControl.empty()) {
        label << " -> " << spec.submitControl;
        ctl << "\n# click " << spec.submitControl;
    }
    act.signature = sig.str();
    act.label = label.str();
    act.ctlCmd = ctl.str();
    return act;
}

// Solve for a concrete assignment inside [domainMin, domainMax] (or per-param bounds)
// where `wantTrue ? (inv != 0) : (inv == 0)`.
bronze::check::CertifiedSolveSummary solvePredicateWithBounds(
    const BvConstraintBuilderFn& builder,
    const std::vector<std::string>& paramNames,
    int32_t domainMin,
    int32_t domainMax,
    const std::unordered_map<std::string, std::pair<int64_t, int64_t>>& bounds,
    bool wantTrue,
    std::vector<int64_t>& outModel) {
    using namespace brass::verify;
    BVContext ctx;
    std::unordered_map<std::string, BVNodeId> fieldVars;
    std::vector<uint32_t> varIndices;
    varIndices.reserve(paramNames.size());

    BVNodeId domCond = ctx.make_const(1, 1);
    for (const std::string& p : paramNames) {
        const uint32_t idx = static_cast<uint32_t>(ctx.vars().size());
        const BVNodeId v = ctx.make_var(p, 32);
        fieldVars[p] = v;
        varIndices.push_back(idx);

        int64_t lo = domainMin;
        int64_t hi = domainMax;
        auto bit = bounds.find(p);
        if (bit != bounds.end()) {
            lo = bit->second.first;
            hi = bit->second.second;
        }
        lo = std::clamp<int64_t>(lo, INT32_MIN, INT32_MAX);
        hi = std::clamp<int64_t>(hi, INT32_MIN, INT32_MAX);
        if (lo > hi) std::swap(lo, hi);

        const BVNodeId loNode = ctx.make_const(static_cast<uint64_t>(static_cast<uint32_t>(static_cast<int32_t>(lo))), 32);
        const BVNodeId hiNode = ctx.make_const(static_cast<uint64_t>(static_cast<uint32_t>(static_cast<int32_t>(hi))), 32);
        const BVNodeId geLo = ctx.make_binary(BVOp::Sge, v, loNode, 1);
        const BVNodeId leHi = ctx.make_binary(BVOp::Sle, v, hiNode, 1);
        domCond = ctx.make_binary(BVOp::And, domCond, ctx.make_binary(BVOp::And, geLo, leHi, 1), 1);
    }

    const BVNodeId pred = builder(ctx, fieldVars);
    const uint32_t pw = ctx.width(pred);
    const BVNodeId zero = ctx.make_const(0, pw);
    const BVNodeId cond = wantTrue
                              ? ctx.make_binary(BVOp::Ne, pred, zero, 1)
                              : ctx.make_binary(BVOp::Eq, pred, zero, 1);
    const BVNodeId goal = ctx.make_binary(BVOp::And, domCond, cond, 1);

    bronze::check::CertifiedSolveSummary res = bronze::check::solveNonzeroCertifiedFirst(ctx, goal, 50000);
    outModel.clear();
    if (res.outcome.status == SolveOutcome::Sat) {
        outModel.reserve(varIndices.size());
        for (uint32_t idx : varIndices) {
            const uint64_t raw = idx < res.outcome.model.size() ? res.outcome.model[idx] : 0;
            outModel.push_back(sign_extend_bits(raw, 32));
        }
    }
    return res;
}

}  // namespace

FormalSynthesisResult synthesizeInputsForFunction(const std::string& fnSource,
                                                  int32_t domainMin,
                                                  int32_t domainMax,
                                                  uint32_t maxPaths) {
    FormalSynthesisResult out;
    std::set<std::string> seen;

    auto pushTuple = [&](const std::vector<int64_t>& args) {
        if (args.empty()) return;
        for (int64_t v : args) {
            if (v < domainMin || v > domainMax) return;
        }
        const std::string k = tupleKey(args);
        if (seen.insert(k).second) out.inputs.push_back(args);
    };

    // 1. Concolic path-covering vectors & arithmetic hazards via bronze::check::fuzzJsFunction
    bronze::check::FuzzOptions fopts;
    fopts.maxPaths = std::max<uint32_t>(1, maxPaths);
    bronze::check::FuzzAuditReport frep = bronze::check::fuzzJsFunction(fnSource, fopts);
    if (!frep.error.empty()) {
        out.error = frep.error;
    } else {
        for (const auto& h : frep.hazards) {
            VerifyFormalHazard fh;
            fh.kind = h.kind;
            fh.message = h.description;
            fh.witnessArgs = h.witnessArgs;
            out.hazards.push_back(std::move(fh));
            if (!h.witnessArgs.empty()) {
                const std::string k = tupleKey(h.witnessArgs);
                if (seen.insert(k).second) out.inputs.push_back(h.witnessArgs);
            }
        }
        for (const auto& tv : frep.testVectors) {
            pushTuple(tv.args);
        }
    }

    // 2. SMT boundary solving for both falsy (0) and truthy (!= 0) witnesses
    std::vector<std::string> params;
    bool isPositional = false;
    BvConstraintBuilderFn builder;
    std::string lowerErr;
    if (lowerJsFunctionToBvCallback(fnSource, params, isPositional, builder, lowerErr)) {
        out.paramNames = params;
        const std::unordered_map<std::string, std::pair<int64_t, int64_t>> noBounds;
        std::vector<int64_t> modelFalse, modelTrue;
        if (solvePredicateWithBounds(builder, params, domainMin, domainMax, noBounds, false, modelFalse).outcome.status ==
            brass::verify::SolveOutcome::Sat) {
            pushTuple(modelFalse);
        }
        if (solvePredicateWithBounds(builder, params, domainMin, domainMax, noBounds, true, modelTrue).outcome.status ==
            brass::verify::SolveOutcome::Sat) {
            pushTuple(modelTrue);
        }
    } else if (out.error.empty() && out.inputs.empty()) {
        out.error = lowerErr;
    }

    return out;
}

void runVerifyFormal(const std::vector<VerifyFormalSpec>& specs,
                     std::vector<VerifyFormalProof>& outProofs,
                     std::vector<VerifyIssue>& outIssues,
                     std::vector<VerifyAction>& outWitnessActions) {
    outProofs.clear();
    outProofs.reserve(specs.size());

    for (const VerifyFormalSpec& spec : specs) {
        const double t0 = util::currentTimeMs();
        VerifyFormalProof proof;
        proof.name = spec.name.empty() ? "formal_spec" : spec.name;

        // Step A: Concolic fuzzing for arithmetic/safety hazards + path-covering input vectors
        bronze::check::FuzzOptions fopts;
        fopts.maxPaths = std::max<uint32_t>(4, spec.maxPaths);
        bronze::check::FuzzAuditReport frep = bronze::check::fuzzJsFunction(spec.fnSource, fopts);
        std::set<std::string> seenInputs;
        if (frep.error.empty()) {
            for (const auto& h : frep.hazards) {
                VerifyFormalHazard fh;
                fh.kind = h.kind;
                fh.message = h.description;
                fh.witnessArgs = h.witnessArgs;
                proof.hazards.push_back(fh);
                proof.safe = false;
                if (!h.witnessArgs.empty()) {
                    seenInputs.insert(tupleKey(h.witnessArgs));
                    proof.synthesizedInputs.push_back(h.witnessArgs);
                }

                VerifyIssue iss;
                iss.category = "formal";
                iss.kind = "formal-hazard";
                iss.severity = "error";
                iss.selector = "formal:" + proof.name;
                iss.id = "formal:formal-hazard:" + proof.name + ":" + h.kind;
                iss.witnessArgs = h.witnessArgs;
                iss.message = "Formal hazard (" + h.kind + ") in '" + proof.name + "': " + h.description +
                              (h.witnessArgs.empty() ? "" : (" witness " + formatWitnessSummary({}, h.witnessArgs)));
                outIssues.push_back(std::move(iss));
            }
            for (const auto& tv : frep.testVectors) {
                if (!tv.args.empty() && seenInputs.insert(tupleKey(tv.args)).second) {
                    proof.synthesizedInputs.push_back(tv.args);
                }
            }
        }

        // Step B: Equivalence / round-trip proof when equivTo or roundTripWith is supplied
        if (!spec.equivToSource.empty() || !spec.roundTripSource.empty()) {
            bronze::check::ProveOptions popts;
            popts.domainMin = spec.domainMin;
            popts.domainMax = spec.domainMax;
            popts.equivalentToSource = spec.equivToSource;
            popts.inverseFnSource = spec.roundTripSource;
            bronze::check::ProofCertificateReport prep = bronze::check::proveJsFunction(spec.fnSource, popts);
            if (!prep.error.empty()) {
                proof.status = "ERROR";
                proof.error = prep.error;
                proof.proven = false;
            } else {
                const bool eqOk = spec.equivToSource.empty() || prep.equivalent;
                const bool rtOk = spec.roundTripSource.empty() || prep.roundTripProven;
                const bool staticOk = prep.hazardFree && prep.deterministic && prep.proofsValid;
                if (!staticOk) proof.safe = false;
                proof.proven = eqOk && rtOk && staticOk && proof.safe;
                proof.smtCertified = proof.proven && prep.smtProofCertified;
                proof.certKind = proof.smtCertified ? prep.smtProofCertKind : "unverified";
                proof.status = proof.proven ? "PROVEN"
                                            : (!prep.counterexampleArgs.empty() ? "COUNTEREXAMPLE"
                                               : (!staticOk ? "HAZARD" : "UNVERIFIED"));
                proof.witnessArgs = prep.counterexampleArgs;
                if (!proof.proven) {
                    VerifyIssue iss;
                    iss.category = "formal";
                    iss.kind = "formal-counterexample";
                    iss.severity = "error";
                    iss.selector = "formal:" + proof.name;
                    iss.id = "formal:formal-counterexample:" + proof.name;
                    iss.witnessArgs = prep.counterexampleArgs;
                    iss.message = "Formal equivalence/round-trip proof failed for '" + proof.name + "'" +
                                  (prep.equivalenceDetail.empty() ? "" : (": " + prep.equivalenceDetail));
                    outIssues.push_back(std::move(iss));
                }
            }
        } else {
            // Step C: Universal Bitvector-SMT Invariant Proof (solve for NOT invariant in domain)
            std::vector<std::string> params;
            bool isPositional = false;
            BvConstraintBuilderFn builder;
            std::string lowerErr;
            if (!lowerJsFunctionToBvCallback(spec.fnSource, params, isPositional, builder, lowerErr)) {
                proof.status = "ERROR";
                proof.error = lowerErr;
                proof.proven = false;
                VerifyIssue iss;
                iss.category = "formal";
                iss.kind = "formal-lower-error";
                iss.severity = "warning";
                iss.selector = "formal:" + proof.name;
                iss.id = "formal:formal-lower-error:" + proof.name;
                iss.message = "Could not symbolically lower '" + proof.name + "': " + lowerErr;
                outIssues.push_back(std::move(iss));
            } else {
                proof.paramNames = params;
                std::vector<int64_t> model;
                const auto certRes = solvePredicateWithBounds(
                    builder, params, spec.domainMin, spec.domainMax, spec.bounds, /*wantTrue=*/false, model);
                proof.proofStepsChecked = certRes.proofStepsChecked;
                if (certRes.outcome.status == brass::verify::SolveOutcome::Unsat) {
                    proof.proven = proof.safe;
                    proof.smtCertified = proof.proven && certRes.certified;
                    proof.certKind = proof.smtCertified ? bronze::check::certKindTag(certRes.certKind) : "unverified";
                    proof.status = proof.safe ? "PROVEN" : "HAZARD";
                    if (!proof.safe && proof.witnessArgs.empty()) {
                        for (const auto& h : proof.hazards) {
                            if (!h.witnessArgs.empty()) {
                                proof.witnessArgs = h.witnessArgs;
                                break;
                            }
                        }
                    }
                } else if (certRes.outcome.status == brass::verify::SolveOutcome::Sat) {
                    proof.proven = false;
                    proof.smtCertified = false;
                    proof.certKind = bronze::check::certKindTag(certRes.certKind);
                    proof.status = "COUNTEREXAMPLE";
                    proof.witnessArgs = model;
                    if (!model.empty() && seenInputs.insert(tupleKey(model)).second) {
                        proof.synthesizedInputs.insert(proof.synthesizedInputs.begin(), model);
                    }
                    VerifyIssue iss;
                    iss.category = "formal";
                    iss.kind = "formal-counterexample";
                    iss.severity = "error";
                    iss.selector = "formal:" + proof.name;
                    iss.id = "formal:formal-counterexample:" + proof.name;
                    iss.witnessArgs = model;
                    iss.message = "Bitvector SMT counterexample for '" + proof.name + "' at " +
                                  formatWitnessSummary(params, model);
                    outIssues.push_back(std::move(iss));
                } else {
                    proof.proven = false;
                    proof.status = "UNVERIFIED";
                }
            }
        }

        // Step D: Compile UI macro-actions from SMT counterexamples, hazard witnesses, & boundary vectors
        if (!spec.controls.empty()) {
            std::set<std::string> queuedKeys;
            size_t variantIdx = 0;
            auto enqueueAction = [&](const std::vector<int64_t>& vals, bool isCex) {
                if (vals.size() < spec.controls.size()) return;
                std::vector<int64_t> trimmed(vals.begin(), vals.begin() + static_cast<ptrdiff_t>(spec.controls.size()));
                if (!queuedKeys.insert(tupleKey(trimmed)).second) return;
                outWitnessActions.push_back(buildWitnessAction(spec, trimmed, isCex, variantIdx++));
            };
            if (!proof.witnessArgs.empty()) enqueueAction(proof.witnessArgs, true);
            for (const auto& h : proof.hazards) {
                if (!h.witnessArgs.empty()) enqueueAction(h.witnessArgs, true);
            }
            size_t extra = 0;
            for (const auto& vec : proof.synthesizedInputs) {
                if (extra >= 4) break;
                enqueueAction(vec, false);
                ++extra;
            }
        }

        proof.elapsedMs = util::currentTimeMs() - t0;
        outProofs.push_back(std::move(proof));
    }
}

}  // namespace bro::bronze_host
