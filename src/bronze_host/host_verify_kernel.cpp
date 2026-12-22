// Agent-facing certified GPU kernel formal verification API:
// `bro.verify.verifyKernel(bkSource, opts?)`.

#include "bronze_host/host_verify.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_verify_bundle_export.h"
#include "embed/embed_options.h"
#include "util/time.h"

#include <brass/verify/gpu_proof_receipt.hpp>
#include <brokernel/brokernel.h>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

using namespace verify_bundle_detail;

struct KernelCheckRecord {
    std::string name;
    bool ok = false;
    bool mirSafetyProven = false;
    bool spirvEquivProven = false;
    bool rechecked = false;
    size_t mirVcCount = 0;
    size_t spirvVcCount = 0;
    size_t lratVcCount = 0;
    uint64_t proofSteps = 0;
    std::string spirvSha256;
    std::string vcBundleSha256;
    std::string spirvEquivBundleSha256;
    std::string diagnostic;
    std::vector<std::string> violations;
};

bool allGpuRecordsAreLrat(const std::vector<brass::verify::GpuVcProofRecord>& recs) {
    for (const auto& r : recs) {
        if (r.cert_kind != brass::verify::ProofCertificateKind::LratSatProof) return false;
    }
    return true;
}

}  // namespace

Value jsVerifyKernel(Value, std::span<const Value> args) {
    if (args.empty() || !ev::isString(args[0])) {
        return ev::throwTypeError("bro.verify.verifyKernel(bkSource, opts?) requires a non-empty .bk source string");
    }
    const std::string source = ev::toUtf8(args[0]);
    if (source.empty()) {
        return ev::throwTypeError("bro.verify.verifyKernel: bkSource must be non-empty");
    }

    std::string fnFilter;
    std::string emitBundleDir;
    bool verifySpirv = true;
    bool requireLrat = false;

    if (args.size() > 1 && !ev::isUndefined(args[1]) && !ev::isNull(args[1])) {
        if (!isPlainJsObject(args[1])) {
            return ev::throwTypeError("bro.verify.verifyKernel: opts must be a plain object");
        }
        const ev::Options op(args[1], "bro.verify.verifyKernel",
                             {"fn", "verifySpirv", "requireLrat", "emitBundleDir"});
        auto reqBool = [&](const char* k, bool& dst) {
            Value v = op.get(k);
            if (!ev::isUndefined(v)) {
                if (!ev::isBool(v)) {
                    ev::throwTypeError(std::string("bro.verify.verifyKernel: opts.") + k + " must be a boolean");
                }
                dst = ev::toBool(v);
            }
        };
        auto reqNonEmptyStr = [&](const char* k, std::string& dst) {
            Value v = op.get(k);
            if (!ev::isUndefined(v)) {
                if (!ev::isString(v)) {
                    ev::throwTypeError(std::string("bro.verify.verifyKernel: opts.") + k + " must be a non-empty string");
                }
                dst = ev::toUtf8(v);
                if (dst.empty()) {
                    ev::throwTypeError(std::string("bro.verify.verifyKernel: opts.") + k + " must be a non-empty string");
                }
            }
        };
        reqNonEmptyStr("fn", fnFilter);
        reqNonEmptyStr("emitBundleDir", emitBundleDir);
        reqBool("verifySpirv", verifySpirv);
        reqBool("requireLrat", requireLrat);
    }

    if (!verifySpirv && (!emitBundleDir.empty() || requireLrat)) {
        return ev::throwTypeError(
            "bro.verify.verifyKernel: emitBundleDir and requireLrat require verifySpirv: true");
    }

    if (!emitBundleDir.empty()) {
        const std::filesystem::path manifestPath = utf8Path(emitBundleDir) / utf8Path("manifest.json");
        requirePathAccess(emitBundleDir, /*write=*/true);
        requirePathAccess(pathToUtf8(manifestPath), /*write=*/true);
    }

    const double t0 = util::currentTimeMs();

    auto buildResultJs = [&](bool ok,
                             const std::string& topErr,
                             const std::vector<KernelCheckRecord>& records,
                             size_t bundleEntries,
                             const std::string& bundleErr) -> Value {
        size_t certifiedCount = 0;
        uint64_t totalSteps = 0;
        for (const auto& r : records) {
            if (r.ok) ++certifiedCount;
            totalSteps += r.proofSteps;
        }
        ObjectBuilder o;
        o.set("ok", ev::fromBool(ok));
        o.set("verifySpirv", ev::fromBool(verifySpirv));
        o.set("requireLrat", ev::fromBool(requireLrat));
        o.set("kernelsChecked", ev::fromDouble(static_cast<double>(records.size())));
        o.set("kernelsCertified", ev::fromDouble(static_cast<double>(certifiedCount)));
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
                ObjectBuilder kb;
                ev::Persistent nm(ev::fromUtf8(r.name));
                kb.set("name", nm.get());
                kb.set("ok", ev::fromBool(r.ok));
                kb.set("mirSafetyProven", ev::fromBool(r.mirSafetyProven));
                kb.set("spirvEquivProven", ev::fromBool(r.spirvEquivProven));
                kb.set("rechecked", ev::fromBool(r.rechecked));
                kb.set("mirVcCount", ev::fromDouble(static_cast<double>(r.mirVcCount)));
                kb.set("spirvVcCount", ev::fromDouble(static_cast<double>(r.spirvVcCount)));
                kb.set("lratVcCount", ev::fromDouble(static_cast<double>(r.lratVcCount)));
                kb.set("proofSteps", ev::fromDouble(static_cast<double>(r.proofSteps)));
                if (!r.spirvSha256.empty()) {
                    ev::Persistent sh(ev::fromUtf8(r.spirvSha256));
                    kb.set("spirvSha256", sh.get());
                }
                if (!r.vcBundleSha256.empty()) {
                    ev::Persistent vh(ev::fromUtf8(r.vcBundleSha256));
                    kb.set("vcBundleSha256", vh.get());
                }
                if (!r.spirvEquivBundleSha256.empty()) {
                    ev::Persistent eh(ev::fromUtf8(r.spirvEquivBundleSha256));
                    kb.set("spirvEquivBundleSha256", eh.get());
                }
                if (!r.diagnostic.empty()) {
                    ev::Persistent dg(ev::fromUtf8(r.diagnostic));
                    kb.set("diagnostic", dg.get());
                }
                if (!r.violations.empty()) {
                    ev::Persistent vs(hostArrayOf(r.violations.size(), [&](size_t j) -> Value {
                        return ev::fromUtf8(r.violations[j]);
                    }));
                    kb.set("violations", vs.get());
                }
                return kb.get();
            }));
            o.set("kernels", arr.get());
        }
        return o.get();
    };

    if (!emitBundleDir.empty()) {
        std::string clearErr;
        if (!clearExistingBundleManifestNoFollow(emitBundleDir, clearErr)) {
            return buildResultJs(false, clearErr, {}, 0, clearErr);
        }
    }

    struct StagedGpuCert {
        std::string name;
        brass::verify::GpuCertifiedBundle bundle;
    };

    std::vector<KernelCheckRecord> records;
    std::vector<StagedGpuCert> staged;

    try {
        brokernel::CompileOptions copts;
        copts.compile_cpu = false;
        copts.emit_spirv = true;
        copts.local_size_spec_constants = false;
        if (!fnFilter.empty()) copts.entry_name = fnFilter;

        brokernel::CompileResult compiled = brokernel::compile_source(source, "<bro.verify.verifyKernel>", copts);
        if (!compiled.ok) {
            return buildResultJs(false, "brokernel compile failed: " + compiled.error_message(), {}, 0, "");
        }

        bool allOk = true;
        for (const auto& k : compiled.kernels) {
            if (!fnFilter.empty() && k.name != fnFilter) continue;
            if (k.stage != brokernel::Stage::Compute) {
                if (!fnFilter.empty()) {
                    KernelCheckRecord rec;
                    rec.name = k.name;
                    rec.ok = false;
                    rec.diagnostic = "kernel '" + k.name + "' is not a @compute kernel";
                    records.push_back(std::move(rec));
                    allOk = false;
                }
                continue;
            }
            KernelCheckRecord rec;
            rec.name = k.name;
            if (k.cpu_only || k.uses_f64 || k.spirv.words.empty()) {
                rec.ok = false;
                rec.diagnostic = "kernel '" + k.name + "' has no certifiable SPIR-V compute artifact";
                allOk = false;
                records.push_back(std::move(rec));
                continue;
            }

            auto countLratChecked = [&](const std::vector<brass::verify::GpuVcProofRecord>& vrs,
                                        std::string& lratErr) -> bool {
                for (const auto& vr : vrs) {
                    if (vr.cert_kind == brass::verify::ProofCertificateKind::LratSatProof) {
                        ++rec.lratVcCount;
                        const auto chk = brass::verify::verify_lrat_proof(
                            brass::verify::canonicalize_sat_proof(vr.sat_proof));
                        if (!chk.valid) {
                            lratErr = "GPU VC '" + vr.vc_name + "' LRAT self-check failed: " + chk.diagnostic;
                            return false;
                        }
                        rec.proofSteps += chk.steps_checked;
                    }
                }
                return true;
            };

            if (verifySpirv) {
                brass::verify::GpuCertifiedBundle gbundle;
                std::string cerr;
                if (!k.certify_spirv_bundle(gbundle, &cerr)) {
                    rec.ok = false;
                    rec.diagnostic = cerr.empty() ? "certify_spirv_bundle failed" : cerr;
                    const brokernel::KernelVerifyReport vrep = k.verify();
                    rec.violations = vrep.violations;
                    allOk = false;
                } else {
                    rec.mirSafetyProven = gbundle.proven && gbundle.receipt.is_pure_proven();
                    rec.spirvEquivProven = gbundle.spirv_equiv_proven;
                    rec.rechecked = rec.mirSafetyProven && rec.spirvEquivProven;
                    rec.mirVcCount = gbundle.vc_records.size();
                    rec.spirvVcCount = gbundle.spirv_equiv_records.size();
                    if (!gbundle.spirv_sha256.is_zero()) rec.spirvSha256 = gbundle.spirv_sha256.hex();
                    if (!gbundle.vc_bundle_sha256.is_zero()) rec.vcBundleSha256 = gbundle.vc_bundle_sha256.hex();
                    if (!gbundle.spirv_equiv_bundle_sha256.is_zero()) {
                        rec.spirvEquivBundleSha256 = gbundle.spirv_equiv_bundle_sha256.hex();
                    }
                    std::string lratErr;
                    const bool lratValid = countLratChecked(gbundle.vc_records, lratErr) &&
                                           countLratChecked(gbundle.spirv_equiv_records, lratErr);
                    const bool hasAnyVc = !gbundle.vc_records.empty() || !gbundle.spirv_equiv_records.empty();
                    const bool lratOk = !requireLrat ||
                                        (hasAnyVc && allGpuRecordsAreLrat(gbundle.vc_records) &&
                                         allGpuRecordsAreLrat(gbundle.spirv_equiv_records));
                    if (!rec.mirSafetyProven || !rec.spirvEquivProven) {
                        rec.ok = false;
                        rec.diagnostic = "certified bundle missing pure MIR safety or SPIR-V equivalence proof";
                        allOk = false;
                    } else if (!lratValid) {
                        rec.ok = false;
                        rec.diagnostic = lratErr;
                        allOk = false;
                    } else if (!lratOk) {
                        rec.ok = false;
                        rec.diagnostic = "requireLrat rejected kernel containing non-LratSatProof VC(s)";
                        allOk = false;
                    } else {
                        rec.ok = true;
                        if (!emitBundleDir.empty()) {
                            staged.push_back(StagedGpuCert{k.name, std::move(gbundle)});
                        }
                    }
                }
            } else {
                // Certify Brass MIR safety directly via issue_gpu_mir_proof_bundle +
                // zero-SAT verify_gpu_mir_proof_bundle (NEVER fall back to static-only
                // SPIR-V audit, which skips global bounds & div-by-zero).
                if (!k.gpu_portability_ok) {
                    rec.ok = false;
                    rec.violations = k.gpu_portability_violations;
                    rec.diagnostic = k.gpu_portability_violations.empty()
                                         ? ("kernel '" + k.name + "' failed GPU portability checks")
                                         : k.gpu_portability_violations.front();
                    allOk = false;
                    records.push_back(std::move(rec));
                    continue;
                }
                std::shared_ptr<brass::Module> mirMod = k.gpu_mir_module_;
                std::string mirEntry = k.gpu_mir_entry_;
                if (!mirMod && k.rebuild_gpu_mir_) {
                    std::shared_ptr<brass::Module> built;
                    std::string entry;
                    if (k.rebuild_gpu_mir_(built, entry) && built) {
                        mirMod = std::move(built);
                        mirEntry = std::move(entry);
                    }
                }
                const brass::Function* mirFn = mirMod ? mirMod->get_function(mirEntry) : nullptr;
                if (!mirFn) {
                    rec.ok = false;
                    rec.diagnostic = "kernel '" + k.name + "' has no GPU MIR function to certify";
                    allOk = false;
                    records.push_back(std::move(rec));
                    continue;
                }
                const brass::verify::GpuKernelContract contract = k.build_gpu_contract(mirFn);
                const brass::GpuProverOptions popts = k.build_gpu_prover_options(mirFn);
                brass::verify::GpuCertifiedBundle gbundle =
                    brass::verify::issue_gpu_mir_proof_bundle(*mirFn, k.spirv.words, contract, popts);
                std::string recheckErr;
                const bool recheckOk = gbundle.proven && gbundle.receipt.is_pure_proven() &&
                                       brass::verify::verify_gpu_mir_proof_bundle(
                                           *mirFn, gbundle, k.spirv.words, contract, popts, &recheckErr);
                rec.mirVcCount = gbundle.vc_records.size();
                if (!gbundle.spirv_sha256.is_zero()) rec.spirvSha256 = gbundle.spirv_sha256.hex();
                if (!gbundle.vc_bundle_sha256.is_zero()) rec.vcBundleSha256 = gbundle.vc_bundle_sha256.hex();
                std::string lratErr;
                const bool lratValid = recheckOk && countLratChecked(gbundle.vc_records, lratErr);
                rec.mirSafetyProven = recheckOk && lratValid;
                rec.spirvEquivProven = false;
                rec.rechecked = rec.mirSafetyProven;
                rec.ok = rec.mirSafetyProven;
                if (!rec.ok) {
                    if (!gbundle.proven || !gbundle.receipt.is_pure_proven()) {
                        rec.diagnostic = !gbundle.diagnostic.empty()
                                             ? gbundle.diagnostic
                                             : "GPU MIR safety certification failed";
                        const brokernel::KernelVerifyReport vrep = k.verify();
                        rec.violations = vrep.violations;
                    } else if (!recheckOk) {
                        rec.diagnostic = "zero-SAT GPU MIR proof bundle recheck failed: " + recheckErr;
                    } else {
                        rec.diagnostic = lratErr;
                    }
                    allOk = false;
                }
            }
            records.push_back(std::move(rec));
        }

        if (records.empty()) {
            return buildResultJs(false,
                                 fnFilter.empty() ? "no certifiable @compute kernels found in source"
                                                  : "no @compute kernel matching fn '" + fnFilter + "'",
                                 {}, 0, "");
        }

        std::string bundleErr;
        size_t bundleEntriesCount = 0;
        if (allOk && !emitBundleDir.empty()) {
            std::vector<StagedBundleVc> stagedVcs;
            bool stageOk = true;
            for (const auto& item : staged) {
                if (!stageGpuBundleVcsForBundle(item.name, item.bundle,
                                                /*requireSpirvEquiv=*/true, requireLrat,
                                                stagedVcs, bundleErr)) {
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
        return buildResultJs(false, std::string("internal exception during verifyKernel: ") + ex.what(),
                             records, 0, "");
    }
}

}  // namespace bro::bronze_host
