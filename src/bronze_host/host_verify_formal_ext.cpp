// Agent-facing certified compiler-lowering verification API:
// `bro.verify.verifyLowering(sourceOrFn, opts?)`.

#include "bronze_host/host_verify.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_solve.h"
#include "check/prove_equiv.h"
#include "check/prove_il_mir_equiv.h"
#include "codegen-brass/il2mir/il_translator.h"
#include "codegen-brass/il_to_brass_ast.h"
#include "embed/embed_options.h"
#include "il/verifier.h"
#include "opt/pipeline/pipeline.h"
#include "support/diagnostics.h"
#include "util/time.h"

#include <brass/mir/module.hpp>
#include <brass/verify/proof_bundle.hpp>
#include <brass/verify/sat_proof.hpp>
#include <brass/verify/smt_equiv.hpp>
#include <brass/verify/verify_sha256.hpp>

#include <cctype>
#include <climits>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace bro::bronze_host {

namespace {

std::filesystem::path utf8Path(std::string_view s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

std::string pathToUtf8(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

bool isPlainJsObject(Value v) {
    return ev::isObject(v) && !ev::isArray(v) && !ev::isFunction(v);
}

const char* equivStatusName(brass::verify::EquivStatus st) noexcept {
    switch (st) {
        case brass::verify::EquivStatus::ProvenEquivalent: return "ProvenEquivalent";
        case brass::verify::EquivStatus::Counterexample:   return "Counterexample";
        case brass::verify::EquivStatus::Unknown:          return "Unknown";
        case brass::verify::EquivStatus::Unsupported:      return "Unsupported";
    }
    return "Unknown";
}

const char* certKindName(brass::verify::ProofCertificateKind k) noexcept {
    switch (k) {
        case brass::verify::ProofCertificateKind::ConstantFalse:      return "ConstantFalse";
        case brass::verify::ProofCertificateKind::LratSatProof:       return "LratSatProof";
        case brass::verify::ProofCertificateKind::SimplexFarkasProof: return "SimplexFarkasProof";
        case brass::verify::ProofCertificateKind::SatModelVerified:   return "SatModelVerified";
        case brass::verify::ProofCertificateKind::HeuristicUnchecked: return "HeuristicUnchecked";
        case brass::verify::ProofCertificateKind::None:               return "None";
    }
    return "None";
}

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

bool allVcsAreLrat(const brass::verify::CertifiedMirEquivResult& cert) {
    if (cert.vcs.empty()) return false;
    for (const auto& vc : cert.vcs) {
        if (vc.cert_kind != brass::verify::ProofCertificateKind::LratSatProof) return false;
    }
    return true;
}

std::string sanitizeBundleStem(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '_' || c == '-') out.push_back(static_cast<char>(c));
        else out.push_back('_');
    }
    return out.empty() ? "unnamed" : out;
}

std::string jsonEscapeBundle(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20u) {
            std::ostringstream hex;
            hex << "\\u00" << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(c);
            out += hex.str();
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

struct StagedBundleVc {
    brass::verify::ProofBundleEntry entry;
    std::string cnfText;
    std::string lratText;
};

bool stageCertVcsForBundle(const std::string& stage,
                           const std::string& fnName,
                           const brass::verify::CertifiedMirEquivResult& cert,
                           std::vector<StagedBundleVc>& outStaged,
                           std::string& err) {
    if (!cert.is_equivalent() || !cert.independently_verified || cert.vcs.empty()) {
        err = "cannot export proof bundle for unverified or empty certificate";
        return false;
    }
    const size_t baseIdx = outStaged.size();
    std::vector<StagedBundleVc> local;
    local.reserve(cert.vcs.size());
    for (size_t vi = 0; vi < cert.vcs.size(); ++vi) {
        const auto& vc = cert.vcs[vi];
        if (!vc.independently_verified || vc.vc_smt2_sha256.is_zero()) {
            err = "VC '" + vc.vc_name + "' missing verification or SMT2 digest";
            return false;
        }
        StagedBundleVc item;
        item.entry.stage = stage;
        item.entry.function_name = fnName;
        item.entry.vc_name = vc.vc_name;
        item.entry.cert_kind = vc.cert_kind;
        item.entry.vc_smt2_sha256 = vc.vc_smt2_sha256;
        item.entry.cnf_sha256 = vc.cnf_sha256;
        item.entry.proof_steps = vc.proof_steps_checked;
        item.entry.proof_hints = vc.proof_hints_checked;

        if (vc.cert_kind == brass::verify::ProofCertificateKind::LratSatProof) {
            if (!vc.sat_proof.assumption_clauses.empty() || vc.sat_proof.original_clauses.empty() ||
                vc.sat_proof.steps.empty() || vc.cnf_sha256.is_zero()) {
                err = "VC '" + vc.vc_name + "' missing valid retained LRAT payload";
                return false;
            }
            const brass::verify::SatProof canon = brass::verify::canonicalize_sat_proof(vc.sat_proof);
            const auto chk = brass::verify::verify_lrat_proof(canon);
            if (!chk.valid || chk.steps_checked != vc.proof_steps_checked ||
                chk.hints_checked != vc.proof_hints_checked) {
                err = "VC '" + vc.vc_name + "' LRAT self-check failed during export";
                return false;
            }
            item.cnfText = brass::verify::export_dimacs_cnf(canon);
            item.lratText = brass::verify::export_lrat(canon);
            if (brass::verify::sha256_string(item.cnfText) != vc.cnf_sha256) {
                err = "VC '" + vc.vc_name + "' exported CNF SHA-256 mismatch";
                return false;
            }
            const std::string stem = std::to_string(baseIdx + vi) + "_" + sanitizeBundleStem(stage) + "_" +
                                     sanitizeBundleStem(fnName) + "_" + sanitizeBundleStem(vc.vc_name);
            item.entry.cnf_file = stem + ".cnf";
            item.entry.lrat_file = stem + ".lrat";
        } else if (vc.cert_kind == brass::verify::ProofCertificateKind::ConstantFalse) {
            if (!vc.cnf_sha256.is_zero() || vc.proof_steps_checked != 0 || vc.proof_hints_checked != 0) {
                err = "VC '" + vc.vc_name + "' ConstantFalse carries unexpected payload";
                return false;
            }
        } else {
            err = "VC '" + vc.vc_name + "' has non-exportable certificate kind";
            return false;
        }
        local.push_back(std::move(item));
    }
    for (auto& item : local) outStaged.push_back(std::move(item));
    return true;
}

bool isSymlinkPath(const std::filesystem::path& p) {
    std::error_code ec;
    const auto st = std::filesystem::symlink_status(p, ec);
    return !ec && st.type() == std::filesystem::file_type::symlink;
}

bool writeTextFileNoFollow(const std::filesystem::path& p,
                           std::string_view content,
                           std::vector<std::filesystem::path>& writtenFiles,
                           std::string& err) {
    // Gate every target path individually AND refuse symlinks to prevent symlink-based
    // arbitrary file overwrite out of temp directories.
    requirePathAccess(pathToUtf8(p), /*write=*/true);
    if (isSymlinkPath(p)) {
        err = "refusing to write through symbolic link: '" + pathToUtf8(p) + "'";
        return false;
    }
#if !defined(_WIN32)
    const int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
    if (fd < 0) {
        err = (errno == ELOOP) ? ("refusing to write through symbolic link: '" + pathToUtf8(p) + "'")
                               : ("failed to open output file '" + pathToUtf8(p) + "'");
        return false;
    }
    writtenFiles.push_back(p);
    size_t off = 0;
    while (off < content.size()) {
        const ssize_t n = ::write(fd, content.data() + off, content.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            err = "failed writing output file '" + pathToUtf8(p) + "'";
            return false;
        }
        off += static_cast<size_t>(n);
    }
    if (::close(fd) != 0) {
        err = "failed closing output file '" + pathToUtf8(p) + "'";
        return false;
    }
    return true;
#else
    std::ofstream f(p, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        err = "failed to open output file '" + pathToUtf8(p) + "'";
        return false;
    }
    writtenFiles.push_back(p);
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
    f.flush();
    f.close();
    if (f.fail()) {
        err = "failed writing output file '" + pathToUtf8(p) + "'";
        return false;
    }
    return true;
#endif
}

std::string serializeManifestJson(const std::vector<StagedBundleVc>& staged) {
    std::ostringstream os;
    os << "{\n  \"format\": \"brass-proof-bundle-v1\",\n  \"entries\": [\n";
    for (size_t i = 0; i < staged.size(); ++i) {
        const auto& e = staged[i].entry;
        os << "    {\n"
           << "      \"stage\": \"" << jsonEscapeBundle(e.stage) << "\",\n"
           << "      \"function\": \"" << jsonEscapeBundle(e.function_name) << "\",\n"
           << "      \"vc\": \"" << jsonEscapeBundle(e.vc_name) << "\",\n"
           << "      \"cert_kind\": \"" << certKindName(e.cert_kind) << "\",\n"
           << "      \"cnf_file\": \"" << jsonEscapeBundle(e.cnf_file) << "\",\n"
           << "      \"lrat_file\": \"" << jsonEscapeBundle(e.lrat_file) << "\",\n"
           << "      \"vc_smt2_sha256\": \"" << e.vc_smt2_sha256.hex() << "\",\n"
           << "      \"cnf_sha256\": \"" << e.cnf_sha256.hex() << "\",\n"
           << "      \"proof_steps\": " << e.proof_steps << ",\n"
           << "      \"proof_hints\": " << e.proof_hints << "\n"
           << "    }" << (i + 1 < staged.size() ? "," : "") << "\n";
    }
    os << "  ]\n}\n";
    return os.str();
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
    } else {
        return ev::throwTypeError("bro.verify.verifyLowering: first argument must be a function or JS source string");
    }

    std::string fnFilter;
    std::string emitBundleDir;
    bool mirOpts = false;
    bool rawNoRewrite = false;
    bool requireLrat = false;
    int32_t domainMin = INT32_MIN;
    int32_t domainMax = INT32_MAX;

    if (args.size() > 1 && !ev::isUndefined(args[1]) && !ev::isNull(args[1])) {
        if (!isPlainJsObject(args[1])) {
            return ev::throwTypeError("bro.verify.verifyLowering: opts must be a plain object");
        }
        const ev::Options op(args[1], "bro.verify.verifyLowering",
                             {"fn", "mirOpts", "rawNoRewrite", "domainMin", "domainMax", "emitBundleDir",
                              "requireLrat"});
        auto reqBool = [&](const char* k, bool& dst) {
            Value v = op.get(k);
            if (!ev::isUndefined(v)) {
                if (!ev::isBool(v)) ev::throwTypeError(std::string("bro.verify.verifyLowering: opts.") + k + " must be a boolean");
                dst = ev::toBool(v);
            }
        };
        auto reqStr = [&](const char* k, std::string& dst) {
            Value v = op.get(k);
            if (!ev::isUndefined(v)) {
                if (!ev::isString(v)) ev::throwTypeError(std::string("bro.verify.verifyLowering: opts.") + k + " must be a string");
                dst = ev::toUtf8(v);
            }
        };
        auto reqI32 = [&](const char* k, int32_t& dst) {
            Value v = op.get(k);
            if (!ev::isUndefined(v)) {
                if (!ev::isNumber(v)) ev::throwTypeError(std::string("bro.verify.verifyLowering: opts.") + k + " must be a 32-bit integer");
                const double d = ev::toDouble(v);
                if (!std::isfinite(d) || d < static_cast<double>(INT32_MIN) ||
                    d > static_cast<double>(INT32_MAX) || std::trunc(d) != d) {
                    ev::throwTypeError(std::string("bro.verify.verifyLowering: opts.") + k + " must be a 32-bit integer");
                }
                dst = static_cast<int32_t>(d);
            }
        };
        reqStr("fn", fnFilter);
        reqStr("emitBundleDir", emitBundleDir);
        reqBool("mirOpts", mirOpts);
        reqBool("rawNoRewrite", rawNoRewrite);
        reqBool("requireLrat", requireLrat);
        reqI32("domainMin", domainMin);
        reqI32("domainMax", domainMax);
        if (domainMin > domainMax) {
            return ev::throwTypeError("bro.verify.verifyLowering: domainMin must be <= domainMax");
        }
    }

    const std::filesystem::path bundlePath = emitBundleDir.empty() ? std::filesystem::path() : utf8Path(emitBundleDir);
    const std::filesystem::path manifestPath = bundlePath / utf8Path("manifest.json");
    if (!emitBundleDir.empty()) {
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
            totalSteps += r.ilPassSteps + r.ilMirSteps;
        }
        ObjectBuilder o;
        o.set("ok", ev::fromBool(ok));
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
        if (isSymlinkPath(bundlePath)) {
            return buildResultJs(false, "refusing to export proof bundle into symbolic link directory '" + emitBundleDir + "'",
                                 {}, 0, "refusing to export proof bundle into symbolic link directory");
        }
        if (isSymlinkPath(manifestPath)) {
            return buildResultJs(false, "refusing to clear symbolic link manifest.json in '" + emitBundleDir + "'",
                                 {}, 0, "refusing to clear symbolic link manifest.json");
        }
        std::error_code rmEc, exEc;
        std::filesystem::remove(manifestPath, rmEc);
        if (rmEc || std::filesystem::exists(manifestPath, exEc)) {
            return buildResultJs(false, "failed to clear pre-existing manifest.json in '" + emitBundleDir + "'",
                                 {}, 0, "failed to clear pre-existing manifest.json");
        }
    }

    struct StagedCertPair {
        std::string fnName;
        brass::verify::CertifiedMirEquivResult passCert;
        brass::verify::CertifiedMirEquivResult mirCert;
    };

    std::vector<LoweringFnRecord> records;
    std::vector<StagedCertPair> staged;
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
        brass::DiagnosticReporter brassDiag;
        ::il2mir::TranslationResult tr = ::il2mir::translate_bronze_ast(ast, topts, &brassDiag);
        if (!tr.success || !tr.module) {
            return buildResultJs(false, "il2mir translation failed: " + tr.error_message, {}, 0, "");
        }

        bronze::check::CertifiedIlTvOptions tvOpts;
        tvOpts.floatMode = true;
        tvOpts.rawNoRewrite = rawNoRewrite;
        tvOpts.preferLratOnly = true;
        tvOpts.retainSatProof = true;
        tvOpts.domainMin = domainMin;
        tvOpts.domainMax = domainMax;

        std::unordered_set<std::string> verifiedPostNames;
        bool allOk = true;

        for (const auto& preFn : preMod.functions) {
            if (preFn.isExternal || preFn.isEntryPoint) continue;
            const std::string displayName = preFn.displayName.empty() ? preFn.name : preFn.displayName;
            if (!fnFilter.empty() && preFn.name != fnFilter && preFn.displayName != fnFilter) continue;

            LoweringFnRecord rec;
            rec.name = displayName;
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

            // Universal requireLrat check: EVERY VC in both stages must be LratSatProof.
            const bool lratOk = !requireLrat || (allVcsAreLrat(passCert) && allVcsAreLrat(mirCert));
            rec.ok = passCert.equiv.is_equivalent() && passCert.independently_verified && rec.ilPassRechecked &&
                     mirCert.equiv.is_equivalent() && mirCert.independently_verified && rec.ilMirRechecked && lratOk;
            if (!rec.ok) {
                allOk = false;
                if (!passCert.equiv.is_equivalent()) {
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
                staged.push_back(StagedCertPair{displayName, std::move(passCert), std::move(mirCert)});
            }
            records.push_back(std::move(rec));
        }

        if (fnFilter.empty()) {
            for (const auto& postFn : postMod.functions) {
                if (postFn.isExternal || postFn.isEntryPoint) continue;
                if (verifiedPostNames.count(postFn.name) == 0) {
                    LoweringFnRecord rec;
                    rec.name = postFn.displayName.empty() ? postFn.name : postFn.displayName;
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
                if (!stageCertVcsForBundle("bronze_il_pass", item.fnName, item.passCert, stagedVcs, bundleErr) ||
                    !stageCertVcsForBundle("bronze_il_to_brass_mir", item.fnName, item.mirCert, stagedVcs, bundleErr)) {
                    stageOk = false;
                    break;
                }
            }
            if (stageOk && stagedVcs.empty()) {
                stageOk = false;
                bundleErr = "proof bundle produced zero entries";
            }

            std::vector<std::filesystem::path> writtenFiles;
            bool committed = false;
            struct PartialCleanupGuard {
                std::vector<std::filesystem::path>& files;
                const std::filesystem::path& manifest;
                bool& committed;
                ~PartialCleanupGuard() {
                    if (committed) return;
                    std::error_code rmEc;
                    for (const auto& wf : files) std::filesystem::remove(wf, rmEc);
                    std::filesystem::remove(manifest, rmEc);
                }
            } cleanupGuard{writtenFiles, manifestPath, committed};

            bool writeOk = stageOk;
            if (writeOk) {
                // Pre-check permissions and symlink status for EVERY target before creating any file.
                for (const auto& item : stagedVcs) {
                    if (item.entry.cert_kind == brass::verify::ProofCertificateKind::LratSatProof) {
                        const auto cp = bundlePath / utf8Path(item.entry.cnf_file);
                        const auto lp = bundlePath / utf8Path(item.entry.lrat_file);
                        requirePathAccess(pathToUtf8(cp), /*write=*/true);
                        requirePathAccess(pathToUtf8(lp), /*write=*/true);
                        if (isSymlinkPath(cp) || isSymlinkPath(lp)) {
                            writeOk = false;
                            bundleErr = "refusing to write through symbolic link in '" + emitBundleDir + "'";
                            break;
                        }
                    }
                }
            }
            if (writeOk) {
                requirePathAccess(pathToUtf8(manifestPath), /*write=*/true);
                if (isSymlinkPath(manifestPath)) {
                    writeOk = false;
                    bundleErr = "refusing to write through symbolic link manifest.json";
                }
            }
            if (writeOk) {
                std::error_code mkEc;
                std::filesystem::create_directories(bundlePath, mkEc);
                if (mkEc || isSymlinkPath(bundlePath)) {
                    writeOk = false;
                    bundleErr = "failed to create non-symlink proof bundle directory '" + emitBundleDir + "'";
                }
            }
            if (writeOk) {
                for (const auto& item : stagedVcs) {
                    if (item.entry.cert_kind == brass::verify::ProofCertificateKind::LratSatProof) {
                        if (!writeTextFileNoFollow(bundlePath / utf8Path(item.entry.cnf_file),
                                                   item.cnfText, writtenFiles, bundleErr) ||
                            !writeTextFileNoFollow(bundlePath / utf8Path(item.entry.lrat_file),
                                                   item.lratText, writtenFiles, bundleErr)) {
                            writeOk = false;
                            break;
                        }
                    }
                }
            }
            if (writeOk) {
                const std::string manifestJson = serializeManifestJson(stagedVcs);
                writeOk = writeTextFileNoFollow(manifestPath, manifestJson, writtenFiles, bundleErr);
            }
            if (!writeOk) {
                allOk = false;
            } else {
                committed = true;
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
