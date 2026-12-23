// Agent-facing certified compiler-lowering verification API:
// `bro.verify.verifyLowering(sourceOrFn, opts?)`.

#include "bronze_host/host_verify.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_solve.h"
#include "bronze_host/host_verify_bundle_export.h"
#include "check/prove_equiv.h"
#include "check/prove_il_mir_equiv.h"
#include "check/prove_js_il_equiv.h"
#include "check/prove_typed_array.h"
#include "check/solve_fn.h"
#include "codegen-brass/il2mir/il_translator.h"
#include "codegen-brass/il_to_brass_ast.h"
#include "embed/embed_options.h"
#include "il/verifier.h"
#include "opt/pipeline/pipeline.h"
#include "support/diagnostics.h"
#include "util/time.h"

#include <brass/mir/module.hpp>
#include <brass/verify/smt_equiv.hpp>

#include <climits>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {

namespace {

using namespace verify_bundle_detail;

double runtimeValueToDouble(const brass::RuntimeValue& rv) noexcept {
    switch (rv.kind()) {
        case brass::RuntimeValueKind::I32: return static_cast<double>(rv.as_i32());
        case brass::RuntimeValueKind::I64: return static_cast<double>(rv.as_i64());
        case brass::RuntimeValueKind::F32: return static_cast<double>(rv.as_f32());
        case brass::RuntimeValueKind::F64: return rv.as_f64();
        default:                           return static_cast<double>(rv.raw_bits());
    }
}

const bronze::il::Function* findIlFnByName(const bronze::il::Module& mod, std::string_view name) {
    for (const auto& f : mod.functions) {
        if (!f.isExternal && !f.isEntryPoint && f.name == name) return &f;
    }
    for (const auto& f : mod.functions) {
        if (!f.isExternal && !f.isEntryPoint && f.displayName == name) return &f;
    }
    return nullptr;
}

const brass::Function* findMirFnForIl(const brass::Module& mod, const bronze::il::Function& ilFn) {
    if (const brass::Function* f = mod.get_function(ilFn.name)) return f;
    if (!ilFn.displayName.empty()) {
        if (const brass::Function* f = mod.get_function(ilFn.displayName)) return f;
    }
    return nullptr;
}

struct LoweringCex {
    bool present = false;
    std::string stage;
    std::vector<std::string> paramNames;
    std::vector<double> args;
    std::string summary;
};

struct LoweringFnRecord {
    std::string name;
    bool ok = false;
    bool checkJsAst = false;
    brass::verify::EquivStatus jsIlStatus = brass::verify::EquivStatus::Unknown;
    brass::verify::ProofCertificateKind jsIlCert = brass::verify::ProofCertificateKind::None;
    bool jsIlRechecked = false;
    uint64_t jsIlSteps = 0;
    brass::verify::EquivStatus ilPassStatus = brass::verify::EquivStatus::Unknown;
    brass::verify::ProofCertificateKind ilPassCert = brass::verify::ProofCertificateKind::None;
    bool ilPassRechecked = false;
    uint64_t ilPassSteps = 0;
    brass::verify::EquivStatus ilMirStatus = brass::verify::EquivStatus::Unknown;
    brass::verify::ProofCertificateKind ilMirCert = brass::verify::ProofCertificateKind::None;
    bool ilMirRechecked = false;
    uint64_t ilMirSteps = 0;
    std::string diagnostic;
    LoweringCex counterexample;
};

LoweringCex buildLoweringCex(const std::string& stage,
                             const bronze::il::Function& fn,
                             const brass::verify::EquivResult& equiv) {
    LoweringCex out;
    if (equiv.status != brass::verify::EquivStatus::Counterexample) return out;
    out.present = true;
    out.stage = stage;
    const size_t firstSrc = fn.firstSourceParam();
    out.args.reserve(equiv.counterexample.size());
    out.paramNames.reserve(equiv.counterexample.size());
    if (!equiv.counterexample.empty()) {
        std::ostringstream oss;
        oss << "(";
        for (size_t i = 0; i < equiv.counterexample.size(); ++i) {
            const double v = runtimeValueToDouble(equiv.counterexample[i]);
            out.args.push_back(v);
            std::string pname = "arg" + std::to_string(i);
            const size_t pi = firstSrc + i;
            if (pi < fn.params.size() && !fn.params[pi].name.empty()) pname = fn.params[pi].name;
            out.paramNames.push_back(pname);
            if (i > 0) oss << ", ";
            oss << pname << "=" << v;
        }
        oss << ")";
        out.summary = equiv.diagnostic.empty() ? oss.str() : (oss.str() + " -- " + equiv.diagnostic);
    } else {
        out.summary = equiv.diagnostic.empty() ? "counterexample found" : equiv.diagnostic;
    }
    return out;
}

}  // namespace

Value jsVerifyLowering(Value, std::span<const Value> args) {
    if (args.empty()) {
        return ev::throwTypeError("bro.verify.verifyLowering(sourceOrFn, opts?) requires a function or JS source string");
    }

    std::string source;
    if (ev::isString(args[0])) {
        source = ev::toUtf8(args[0]);
        if (source.empty()) {
            return ev::throwTypeError("bro.verify.verifyLowering: source string must be non-empty");
        }
    } else if (ev::isFunction(args[0])) {
        std::string err;
        if (!extractJsFunctionSource(args[0], source, err)) {
            return ev::throwError(("bro.verify.verifyLowering: " + err).c_str());
        }
        source = bronze::check::normalizeJsFunctionSource(source, nullptr, "__verify_fn");
    } else {
        return ev::throwTypeError("bro.verify.verifyLowering: first argument must be a function or JS source string");
    }

    std::string fnFilter;
    std::string emitBundleDir;
    bool verifyJsAst = false;
    bool mirOpts = false;
    bool rawNoRewrite = false;
    bool requireLrat = false;
    int32_t domainMin = INT32_MIN;
    int32_t domainMax = INT32_MAX;
    uint32_t loopUnrollBound = 8;
    struct RawTaSpec {
        std::string key;
        bronze::check::CertifiedTypedArrayKind kind = bronze::check::CertifiedTypedArrayKind::Int32;
        uint32_t length = 0;
    };
    std::vector<RawTaSpec> rawTypedArrays;

    if (args.size() > 1 && !ev::isUndefined(args[1]) && !ev::isNull(args[1])) {
        if (!isPlainJsObject(args[1])) {
            return ev::throwTypeError("bro.verify.verifyLowering: opts must be a plain object");
        }
        const ev::Options op(args[1], "bro.verify.verifyLowering",
                             {"fn", "verifyJsAst", "mirOpts", "rawNoRewrite", "domainMin", "domainMax",
                              "loopUnrollBound", "typedArrays", "emitBundleDir", "requireLrat"});
        auto reqBool = [&](const char* k, bool& dst) {
            Value v = op.get(k);
            if (!ev::isUndefined(v)) {
                if (!ev::isBool(v)) {
                    ev::throwTypeError(std::string("bro.verify.verifyLowering: opts.") + k + " must be a boolean");
                }
                dst = ev::toBool(v);
            }
        };
        auto reqNonEmptyStr = [&](const char* k, std::string& dst) {
            Value v = op.get(k);
            if (!ev::isUndefined(v)) {
                if (!ev::isString(v)) {
                    ev::throwTypeError(std::string("bro.verify.verifyLowering: opts.") + k + " must be a non-empty string");
                }
                dst = ev::toUtf8(v);
                if (dst.empty()) {
                    ev::throwTypeError(std::string("bro.verify.verifyLowering: opts.") + k + " must be a non-empty string");
                }
            }
        };
        auto reqI32 = [&](const char* k, int32_t& dst) {
            Value v = op.get(k);
            if (!ev::isUndefined(v)) {
                if (!ev::isNumber(v)) {
                    ev::throwTypeError(std::string("bro.verify.verifyLowering: opts.") + k + " must be a 32-bit integer");
                }
                const double d = ev::toDouble(v);
                if (!std::isfinite(d) || d < static_cast<double>(INT32_MIN) ||
                    d > static_cast<double>(INT32_MAX) || std::trunc(d) != d) {
                    ev::throwTypeError(std::string("bro.verify.verifyLowering: opts.") + k + " must be a 32-bit integer");
                }
                dst = static_cast<int32_t>(d);
            }
        };
        reqNonEmptyStr("fn", fnFilter);
        reqNonEmptyStr("emitBundleDir", emitBundleDir);
        reqBool("verifyJsAst", verifyJsAst);
        reqBool("mirOpts", mirOpts);
        reqBool("rawNoRewrite", rawNoRewrite);
        reqBool("requireLrat", requireLrat);
        reqI32("domainMin", domainMin);
        reqI32("domainMax", domainMax);
        if (domainMin > domainMax) {
            return ev::throwTypeError("bro.verify.verifyLowering: domainMin must be <= domainMax");
        }
        int32_t loopBoundI32 = static_cast<int32_t>(loopUnrollBound);
        reqI32("loopUnrollBound", loopBoundI32);
        if (loopBoundI32 < 1 || loopBoundI32 > 64) {
            return ev::throwTypeError("bro.verify.verifyLowering: opts.loopUnrollBound must be an integer in [1, 64]");
        }
        loopUnrollBound = static_cast<uint32_t>(loopBoundI32);

        Value taV = op.get("typedArrays");
        if (!ev::isUndefined(taV) && !ev::isNull(taV)) {
            if (!isPlainJsObject(taV)) {
                return ev::throwTypeError("bro.verify.verifyLowering: opts.typedArrays must be a plain object");
            }
            ev::Persistent taObj(taV);
            // Enumerate own enumerable string keys via native C++ runtime inspection
            // (immune to user-code Object.keys / Object.prototype overrides).
            std::vector<std::string> ownKeys;
            std::vector<std::string_view> seenViews;
            while (auto nextKey = ev::firstKeyNotIn(taObj.get(), seenViews)) {
                if (ownKeys.size() >= bronze::check::kMaxCertifiedTypedArrayLength) {
                    return ev::throwTypeError("bro.verify.verifyLowering: opts.typedArrays exceeds maximum entry count");
                }
                ownKeys.push_back(std::move(*nextKey));
                seenViews.clear();
                seenViews.reserve(ownKeys.size());
                for (const auto& s : ownKeys) seenViews.push_back(s);
            }
            for (const std::string& key : ownKeys) {
                Value specV = ev::getProperty(taObj.get(), key);
                if (!isPlainJsObject(specV)) {
                    return ev::throwTypeError("bro.verify.verifyLowering: opts.typedArrays['" + key + "'] must be a plain object");
                }
                const ev::Options sp(specV, "bro.verify.verifyLowering.typedArrays", {"kind", "length"});
                const std::string_view onlyLength[] = {"length"};
                const std::string_view onlyKind[] = {"kind"};
                const auto hasOwnKind = ev::firstKeyNotIn(specV, onlyLength);
                const auto hasOwnLen = ev::firstKeyNotIn(specV, onlyKind);
                if (!hasOwnKind || *hasOwnKind != "kind" || !hasOwnLen || *hasOwnLen != "length") {
                    return ev::throwTypeError(
                        "bro.verify.verifyLowering: typedArrays['" + key +
                        "'] must define own 'kind' and 'length' properties on a plain object");
                }
                Value kv = sp.get("kind");
                Value lv = sp.get("length");
                if (!ev::isString(kv)) {
                    return ev::throwTypeError("bro.verify.verifyLowering: typedArrays['" + key + "'].kind must be a string");
                }
                const std::string kindStr = ev::toUtf8(kv);
                bronze::check::CertifiedTypedArrayKind kind{};
                if (kindStr == "Int32Array") kind = bronze::check::CertifiedTypedArrayKind::Int32;
                else if (kindStr == "Uint32Array") kind = bronze::check::CertifiedTypedArrayKind::Uint32;
                else if (kindStr == "Float32Array") kind = bronze::check::CertifiedTypedArrayKind::Float32;
                else if (kindStr == "Uint8Array") kind = bronze::check::CertifiedTypedArrayKind::Uint8;
                else {
                    return ev::throwTypeError("bro.verify.verifyLowering: unsupported TypedArray kind '" + kindStr + "'");
                }
                if (!ev::isNumber(lv)) {
                    return ev::throwTypeError("bro.verify.verifyLowering: typedArrays['" + key + "'].length must be an integer");
                }
                const double ld = ev::toDouble(lv);
                if (!std::isfinite(ld) || std::trunc(ld) != ld || ld < 1.0 ||
                    ld > static_cast<double>(bronze::check::kMaxCertifiedTypedArrayLength)) {
                    return ev::throwTypeError("bro.verify.verifyLowering: typedArrays['" + key + "'].length must be in [1, 32]");
                }
                rawTypedArrays.push_back(RawTaSpec{key, kind, static_cast<uint32_t>(ld)});
            }
        }
    }

    if (!emitBundleDir.empty()) {
        const std::filesystem::path manifestPath = utf8Path(emitBundleDir) / utf8Path("manifest.json");
        requirePathAccess(emitBundleDir, /*write=*/true);
        requirePathAccess(pathToUtf8(manifestPath), /*write=*/true);
    }

    const double t0 = util::currentTimeMs();

    auto buildResultJs = [&](bool ok,
                             const std::string& topErr,
                             const std::vector<LoweringFnRecord>& records,
                             size_t bundleEntries,
                             const std::string& bundleErr) -> Value {
        size_t certifiedCount = 0;
        uint64_t totalSteps = 0;
        for (const auto& r : records) {
            if (r.ok) ++certifiedCount;
            totalSteps += r.jsIlSteps + r.ilPassSteps + r.ilMirSteps;
        }
        ObjectBuilder o;
        o.set("ok", ev::fromBool(ok));
        o.set("verifyJsAst", ev::fromBool(verifyJsAst));
        o.set("mirOpts", ev::fromBool(mirOpts));
        o.set("rawNoRewrite", ev::fromBool(rawNoRewrite));
        o.set("functionsChecked", ev::fromDouble(static_cast<double>(records.size())));
        o.set("functionsCertified", ev::fromDouble(static_cast<double>(certifiedCount)));
        o.set("totalProofSteps", ev::fromDouble(static_cast<double>(totalSteps)));
        o.set("elapsedMs", ev::fromDouble(util::currentTimeMs() - t0));
        if (!topErr.empty()) {
            ev::Persistent er(ev::fromUtf8(topErr));
            o.set("error", er.get());
        }
        if (!emitBundleDir.empty()) {
            ev::Persistent bd(ev::fromUtf8(emitBundleDir));
            o.set("bundleDir", bd.get());
            o.set("bundleEntries", ev::fromDouble(static_cast<double>(bundleEntries)));
            if (!bundleErr.empty()) {
                ev::Persistent be(ev::fromUtf8(bundleErr));
                o.set("bundleError", be.get());
            }
        }
        {
            ev::Persistent arr(hostArrayOf(records.size(), [&](size_t i) -> Value {
                const auto& r = records[i];
                ObjectBuilder fb;
                ev::Persistent nm(ev::fromUtf8(r.name));
                ev::Persistent ps(ev::fromUtf8(equivStatusName(r.ilPassStatus)));
                ev::Persistent pc(ev::fromUtf8(certKindName(r.ilPassCert)));
                ev::Persistent ms(ev::fromUtf8(equivStatusName(r.ilMirStatus)));
                ev::Persistent mc(ev::fromUtf8(certKindName(r.ilMirCert)));
                fb.set("name", nm.get());
                fb.set("ok", ev::fromBool(r.ok));
                if (r.checkJsAst) {
                    ev::Persistent js(ev::fromUtf8(equivStatusName(r.jsIlStatus)));
                    ev::Persistent jc(ev::fromUtf8(certKindName(r.jsIlCert)));
                    fb.set("jsToIlStatus", js.get());
                    fb.set("jsToIlCert", jc.get());
                    fb.set("jsToIlRechecked", ev::fromBool(r.jsIlRechecked));
                    fb.set("jsToIlSteps", ev::fromDouble(static_cast<double>(r.jsIlSteps)));
                }
                fb.set("ilPassStatus", ps.get());
                fb.set("ilPassCert", pc.get());
                fb.set("ilPassRechecked", ev::fromBool(r.ilPassRechecked));
                fb.set("ilPassSteps", ev::fromDouble(static_cast<double>(r.ilPassSteps)));
                fb.set("ilMirStatus", ms.get());
                fb.set("ilMirCert", mc.get());
                fb.set("ilMirRechecked", ev::fromBool(r.ilMirRechecked));
                fb.set("ilMirSteps", ev::fromDouble(static_cast<double>(r.ilMirSteps)));
                if (!r.diagnostic.empty()) {
                    ev::Persistent dg(ev::fromUtf8(r.diagnostic));
                    fb.set("diagnostic", dg.get());
                }
                if (r.counterexample.present) {
                    ObjectBuilder cb;
                    ev::Persistent st(ev::fromUtf8(r.counterexample.stage));
                    ev::Persistent sm(ev::fromUtf8(r.counterexample.summary));
                    cb.set("stage", st.get());
                    cb.set("summary", sm.get());
                    if (!r.counterexample.args.empty()) {
                        ev::Persistent ar(hostArrayOf(r.counterexample.args.size(), [&](size_t j) -> Value {
                            return ev::fromDouble(r.counterexample.args[j]);
                        }));
                        ObjectBuilder bd;
                        for (size_t j = 0; j < r.counterexample.args.size(); ++j) {
                            bd.set(r.counterexample.paramNames[j].c_str(), ev::fromDouble(r.counterexample.args[j]));
                        }
                        cb.set("args", ar.get());
                        cb.set("bindings", bd.get());
                    }
                    fb.set("counterexample", cb.get());
                }
                return fb.get();
            }));
            o.set("functions", arr.get());
        }
        return o.get();
    };

    if (!emitBundleDir.empty()) {
        std::string clearErr;
        if (!clearExistingBundleManifestNoFollow(emitBundleDir, clearErr)) {
            return buildResultJs(false, clearErr, {}, 0, clearErr);
        }
    }

    struct StagedCertTuple {
        std::string fnName;
        bool hasJsIl = false;
        brass::verify::CertifiedMirEquivResult jsIlCert;
        brass::verify::CertifiedMirEquivResult passCert;
        brass::verify::CertifiedMirEquivResult mirCert;
    };

    std::vector<LoweringFnRecord> records;
    std::vector<StagedCertTuple> staged;
    try {
        bronze::il::Module preMod;
        std::string lowerErr;
        if (!bronze::check::lowerSingleSourceForEquiv(source, "<bro.verify.verifyLowering>", preMod, &lowerErr)) {
            return buildResultJs(false, "IL lowering failed: " + lowerErr, {}, 0, "");
        }
        {
            bronze::DiagnosticSink diags;
            if (!bronze::il::verify(preMod, diags)) {
                return buildResultJs(false, "pre-opt Bronze IL failed verification", {}, 0, "");
            }
        }

        bronze::il::Module postMod = preMod;
        {
            bronze::DiagnosticSink diags;
            bronze::opt::OptimizeOptions optOpts;
            optOpts.verify = true;
            optOpts.diags = &diags;
            optOpts.hoistLoops = true;
            optOpts.maxRounds = 3;
            if (!bronze::opt::optimizeModule(postMod, nullptr, optOpts).ok) {
                return buildResultJs(false, "Bronze IL optimization pipeline failed", {}, 0, "");
            }
        }

        std::vector<std::string> uniqueNames;
        uniqueNames.reserve(postMod.functions.size());
        for (size_t i = 0; i < postMod.functions.size(); ++i) {
            const auto& f = postMod.functions[i];
            uniqueNames.push_back(f.name.empty() ? ("fn_" + std::to_string(i)) : f.name);
        }
        ::il2mir::BronzeModuleAST ast = bronze::codegen::lowerToBrassAst(postMod, uniqueNames);
        ::il2mir::TranslatorOptions topts;
        topts.enable_optimizations = mirOpts;
        topts.verify_lowered_module = true;
        topts.pin_tls_register = true;
        topts.per_thread_module_data = false;
        topts.key_constants = postMod.keyConstants;
        topts.ic_site_count = postMod.icSiteCount;
        brass::DiagnosticReporter brassDiag;
        ::il2mir::TranslationResult tr = ::il2mir::translate_bronze_ast(ast, topts, &brassDiag);
        if (!tr.success || !tr.module) {
            return buildResultJs(false, "il2mir translation failed: " + tr.error_message, {}, 0, "");
        }

        bronze::check::CertifiedIlTvOptions baseTvOpts;
        baseTvOpts.floatMode = true;
        baseTvOpts.rawNoRewrite = rawNoRewrite;
        baseTvOpts.preferLratOnly = true;
        baseTvOpts.retainSatProof = true;
        baseTvOpts.domainMin = domainMin;
        baseTvOpts.domainMax = domainMax;
        baseTvOpts.loopUnrollBound = loopUnrollBound;

        auto resolveTaSpecs = [&](const bronze::il::Function& fn,
                                  std::vector<bronze::check::CertifiedTypedArrayParam>& outSpecs,
                                  std::string& errOut) -> bool {
            outSpecs.clear();
            const size_t firstSrc = fn.firstSourceParam();
            const size_t nSrc = fn.callerParamCount();
            std::unordered_set<uint32_t> seenIdx;
            for (const auto& raw : rawTypedArrays) {
                uint32_t idx = UINT32_MAX;
                bool isDigits = !raw.key.empty();
                for (char ch : raw.key) {
                    if (ch < '0' || ch > '9') { isDigits = false; break; }
                }
                if (isDigits) {
                    if (raw.key.size() > 1 && raw.key[0] == '0') {
                        errOut = "typedArrays key '" + raw.key + "' must be a canonical index without leading zeros";
                        return false;
                    }
                    try {
                        const unsigned long parsed = std::stoul(raw.key);
                        if (parsed < nSrc) idx = static_cast<uint32_t>(parsed);
                    } catch (...) {}
                } else {
                    for (size_t i = 0; i < nSrc; ++i) {
                        if (fn.params[firstSrc + i].name == raw.key) {
                            idx = static_cast<uint32_t>(i);
                            break;
                        }
                    }
                }
                if (idx == UINT32_MAX) {
                    errOut = "typedArrays key '" + raw.key + "' does not match any parameter of '" + fn.name + "'";
                    return false;
                }
                if (!seenIdx.insert(idx).second) {
                    errOut = "duplicate typedArrays contract for parameter index " + std::to_string(idx);
                    return false;
                }
                outSpecs.push_back(bronze::check::CertifiedTypedArrayParam{idx, raw.kind, raw.length});
            }
            return true;
        };

        std::unordered_set<std::string> verifiedPostNames;
        bool allOk = true;

        for (const auto& preFn : preMod.functions) {
            if (preFn.isExternal || preFn.isEntryPoint) continue;
            const std::string displayName = preFn.displayName.empty() ? preFn.name : preFn.displayName;
            if (!fnFilter.empty() && preFn.name != fnFilter && preFn.displayName != fnFilter) continue;

            LoweringFnRecord rec;
            rec.name = displayName;
            rec.checkJsAst = verifyJsAst;
            const bronze::il::Function* postFn = findIlFnByName(postMod, preFn.name);
            if (!postFn) postFn = findIlFnByName(postMod, displayName);
            if (!postFn) {
                rec.diagnostic = "function removed by Bronze IL optimizer";
                allOk = false;
                records.push_back(std::move(rec));
                continue;
            }
            verifiedPostNames.insert(postFn->name);
            const brass::Function* mirFn = findMirFnForIl(*tr.module, *postFn);
            if (!mirFn) {
                rec.diagnostic = "function missing in lowered Brass MIR module";
                allOk = false;
                records.push_back(std::move(rec));
                continue;
            }

            bronze::check::CertifiedIlTvOptions tvOpts = baseTvOpts;
            if (!rawTypedArrays.empty()) {
                std::string taErr;
                if (!resolveTaSpecs(preFn, tvOpts.typedArrayParams, taErr)) {
                    rec.diagnostic = taErr;
                    allOk = false;
                    records.push_back(std::move(rec));
                    continue;
                }
            }

            brass::verify::CertifiedMirEquivResult jsIlCert;
            std::string jsRecheckErr;
            bool jsOk = true;
            if (verifyJsAst) {
                jsIlCert = bronze::check::proveJsSourceToIlEquivCertified(source, preMod, preFn, tvOpts);
                rec.jsIlStatus = jsIlCert.equiv.status;
                rec.jsIlCert = jsIlCert.cert_kind;
                rec.jsIlSteps = jsIlCert.proof_steps_checked;
                if (jsIlCert.is_equivalent()) {
                    rec.jsIlRechecked = bronze::check::verifyJsSourceToIlCertificate(
                        source, preMod, preFn, jsIlCert, tvOpts, &jsRecheckErr);
                }
                jsOk = jsIlCert.equiv.is_equivalent() && jsIlCert.independently_verified && rec.jsIlRechecked;
            }

            auto passCert = bronze::check::proveIlPassEquivCertified(preMod, preFn, postMod, *postFn, tvOpts);
            rec.ilPassStatus = passCert.equiv.status;
            rec.ilPassCert = passCert.cert_kind;
            rec.ilPassSteps = passCert.proof_steps_checked;
            std::string passRecheckErr;
            if (passCert.is_equivalent()) {
                rec.ilPassRechecked = bronze::check::verifyIlPassCertificate(
                    preMod, preFn, postMod, *postFn, passCert, tvOpts, &passRecheckErr);
            }

            auto mirCert = bronze::check::proveIlToBrassMirEquivCertified(postMod, *postFn, *mirFn, tvOpts);
            rec.ilMirStatus = mirCert.equiv.status;
            rec.ilMirCert = mirCert.cert_kind;
            rec.ilMirSteps = mirCert.proof_steps_checked;
            std::string mirRecheckErr;
            if (mirCert.is_equivalent()) {
                rec.ilMirRechecked = bronze::check::verifyIlToBrassMirCertificate(
                    postMod, *postFn, *mirFn, mirCert, tvOpts, &mirRecheckErr);
            }

            const bool lratOk = !requireLrat ||
                                ((!verifyJsAst || allVcsAreLrat(jsIlCert)) &&
                                 allVcsAreLrat(passCert) && allVcsAreLrat(mirCert));
            rec.ok = jsOk &&
                     passCert.equiv.is_equivalent() && passCert.independently_verified && rec.ilPassRechecked &&
                     mirCert.equiv.is_equivalent() && mirCert.independently_verified && rec.ilMirRechecked && lratOk;
            if (!rec.ok) {
                allOk = false;
                if (verifyJsAst && !jsIlCert.equiv.is_equivalent()) {
                    rec.diagnostic = "js_to_il: " + jsIlCert.equiv.diagnostic;
                    rec.counterexample = buildLoweringCex("js_ast_to_bronze_il", preFn, jsIlCert.equiv);
                } else if (verifyJsAst && !jsIlCert.independently_verified) {
                    rec.diagnostic = "js_to_il: certificate not marked independently_verified";
                } else if (verifyJsAst && !rec.jsIlRechecked) {
                    rec.diagnostic = "js_to_il zero-SAT recheck: " + jsRecheckErr;
                } else if (!passCert.equiv.is_equivalent()) {
                    rec.diagnostic = "il_pass: " + passCert.equiv.diagnostic;
                    rec.counterexample = buildLoweringCex("bronze_il_pass", preFn, passCert.equiv);
                } else if (!passCert.independently_verified) {
                    rec.diagnostic = "il_pass: certificate not marked independently_verified";
                } else if (!rec.ilPassRechecked) {
                    rec.diagnostic = "il_pass zero-SAT recheck: " + passRecheckErr;
                } else if (!mirCert.equiv.is_equivalent()) {
                    rec.diagnostic = "il_to_brass_mir: " + mirCert.equiv.diagnostic;
                    rec.counterexample = buildLoweringCex("bronze_il_to_brass_mir", *postFn, mirCert.equiv);
                } else if (!mirCert.independently_verified) {
                    rec.diagnostic = "il_to_brass_mir: certificate not marked independently_verified";
                } else if (!rec.ilMirRechecked) {
                    rec.diagnostic = "il_to_brass_mir zero-SAT recheck: " + mirRecheckErr;
                } else {
                    rec.diagnostic = "requireLrat rejected function containing non-LratSatProof VC(s)";
                }
            } else if (!emitBundleDir.empty()) {
                staged.push_back(StagedCertTuple{displayName, verifyJsAst, std::move(jsIlCert),
                                                 std::move(passCert), std::move(mirCert)});
            }
            records.push_back(std::move(rec));
        }

        if (fnFilter.empty()) {
            for (const auto& postFn : postMod.functions) {
                if (postFn.isExternal || postFn.isEntryPoint) continue;
                if (verifiedPostNames.count(postFn.name) == 0) {
                    LoweringFnRecord rec;
                    rec.name = postFn.displayName.empty() ? postFn.name : postFn.displayName;
                    rec.checkJsAst = verifyJsAst;
                    rec.ok = false;
                    rec.diagnostic = "newly-added defined function in post-opt IL has no pre-opt counterpart";
                    allOk = false;
                    records.push_back(std::move(rec));
                }
            }
        }

        if (records.empty()) {
            return buildResultJs(false,
                                 fnFilter.empty() ? "no user functions found in source"
                                                  : "no function matching fn '" + fnFilter + "'",
                                 {}, 0, "");
        }

        std::string bundleErr;
        size_t bundleEntriesCount = 0;
        if (allOk && !emitBundleDir.empty()) {
            std::vector<StagedBundleVc> stagedVcs;
            bool stageOk = true;
            for (const auto& item : staged) {
                if (item.hasJsIl &&
                    !stageCertVcsForBundle("js_ast_to_bronze_il", item.fnName, item.jsIlCert, stagedVcs, bundleErr)) {
                    stageOk = false;
                    break;
                }
                if (!stageCertVcsForBundle("bronze_il_pass", item.fnName, item.passCert, stagedVcs, bundleErr) ||
                    !stageCertVcsForBundle("bronze_il_to_brass_mir", item.fnName, item.mirCert, stagedVcs, bundleErr)) {
                    stageOk = false;
                    break;
                }
            }
            if (!stageOk || !writeStagedBundleAtomicNoFollow(emitBundleDir, stagedVcs, bundleErr)) {
                allOk = false;
            } else {
                bundleEntriesCount = stagedVcs.size();
            }
        }

        return buildResultJs(allOk, bundleErr, records, bundleEntriesCount, bundleErr);
    } catch (const std::exception& ex) {
        return buildResultJs(false, std::string("internal exception during verifyLowering: ") + ex.what(),
                             records, 0, "");
    }
}

}  // namespace bro::bronze_host
