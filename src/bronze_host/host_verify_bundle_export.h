#pragma once

// Shared symlink-safe `brass-proof-bundle-v1` staging & atomic export helpers
// for `bro.verify.verifyLowering` and `bro.verify.verifyKernel`.

#include "bronze_host/host_access.h"
#include "bronze_host/host_runtime.h"

#include <brass/verify/gpu_proof_receipt.hpp>
#include <brass/verify/proof_bundle.hpp>
#include <brass/verify/sat_proof.hpp>
#include <brass/verify/smt_equiv.hpp>
#include <brass/verify/verify_sha256.hpp>

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace bro::bronze_host::verify_bundle_detail {

inline std::filesystem::path utf8Path(std::string_view s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

inline std::string pathToUtf8(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

inline bool isPlainJsObject(Value v) {
    return ev::isObject(v) && !ev::isArray(v) && !ev::isFunction(v);
}

inline const char* equivStatusName(brass::verify::EquivStatus st) noexcept {
    switch (st) {
        case brass::verify::EquivStatus::ProvenEquivalent: return "ProvenEquivalent";
        case brass::verify::EquivStatus::Counterexample:   return "Counterexample";
        case brass::verify::EquivStatus::Unknown:          return "Unknown";
        case brass::verify::EquivStatus::Unsupported:      return "Unsupported";
    }
    return "Unknown";
}

inline const char* certKindName(brass::verify::ProofCertificateKind k) noexcept {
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

inline bool allVcsAreLrat(const brass::verify::CertifiedMirEquivResult& cert) {
    if (cert.vcs.empty()) return false;
    for (const auto& vc : cert.vcs) {
        if (vc.cert_kind != brass::verify::ProofCertificateKind::LratSatProof) return false;
    }
    return true;
}

inline std::string sanitizeBundleStem(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '_' || c == '-') out.push_back(static_cast<char>(c));
        else out.push_back('_');
    }
    return out.empty() ? "unnamed" : out;
}

inline std::string jsonEscapeBundle(std::string_view s) {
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

inline std::filesystem::path stripTrailingSeps(const std::filesystem::path& p) {
    std::string s = pathToUtf8(p);
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) {
        // Keep Windows drive roots like "C:/" intact.
        if (s.size() == 3 && s[1] == ':') break;
        s.pop_back();
    }
    return utf8Path(s);
}

inline bool isSymlinkPath(const std::filesystem::path& p) {
    std::error_code ec;
    const auto trimmed = stripTrailingSeps(p);
    const auto st = std::filesystem::symlink_status(trimmed, ec);
    return !ec && st.type() == std::filesystem::file_type::symlink;
}

inline bool hasSymlinkComponent(const std::filesystem::path& rawPath, std::string& badPath) {
    // Walk raw components without lexically_normal() so `sym_parent/../real` is still caught.
    const std::filesystem::path p = stripTrailingSeps(rawPath);
    std::filesystem::path cur;
    for (const auto& part : p) {
        if (part.empty() || part == ".") continue;
        cur /= part;
        if (part == "/" || part == "\\") continue;
        const std::string curStr = pathToUtf8(cur);
#if defined(__APPLE__)
        if (curStr == "/tmp" || curStr == "/var" || curStr == "/etc") continue;
#endif
        if (isSymlinkPath(cur)) {
            badPath = curStr;
            return true;
        }
    }
    return false;
}

struct StagedBundleVc {
    brass::verify::ProofBundleEntry entry;
    std::string cnfText;
    std::string lratText;
};

inline bool stageCertVcsForBundle(const std::string& stage,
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

inline bool stageGpuBundleVcsForBundle(const std::string& fnName,
                                       const brass::verify::GpuCertifiedBundle& bundle,
                                       bool requireSpirvEquiv,
                                       bool requireLrat,
                                       std::vector<StagedBundleVc>& outStaged,
                                       std::string& err) {
    if (fnName.empty()) {
        err = "kernel name must not be empty";
        return false;
    }
    if (!bundle.proven) {
        err = "GpuCertifiedBundle is not proven";
        return false;
    }
    if (bundle.spirv_sha256.is_zero() || bundle.contract_sha256.is_zero() ||
        bundle.prover_opts_sha256.is_zero()) {
        err = "GpuCertifiedBundle missing required spirv/contract/prover_opts SHA-256 digest";
        return false;
    }
    if (!bundle.receipt.is_pure_proven()) {
        err = "GpuCertifiedBundle receipt is not pure SMT proven";
        return false;
    }
    if (bundle.vc_bundle_sha256 != brass::verify::sha256_gpu_vc_records(bundle.vc_records)) {
        err = "GpuCertifiedBundle vc_bundle_sha256 mismatch";
        return false;
    }
    if (bundle.spirv_equiv_proven != !bundle.spirv_equiv_records.empty()) {
        err = "GpuCertifiedBundle has inconsistent spirv_equiv_proven flag and records";
        return false;
    }
    if (requireSpirvEquiv && !bundle.spirv_equiv_proven) {
        err = "GpuCertifiedBundle does not carry verified MIR<->SPIR-V equivalence VCs";
        return false;
    }
    if (!bundle.spirv_equiv_records.empty()) {
        if (bundle.spirv_equiv_bundle_sha256.is_zero() ||
            bundle.spirv_equiv_bundle_sha256 != brass::verify::sha256_gpu_vc_records(bundle.spirv_equiv_records)) {
            err = "GpuCertifiedBundle spirv_equiv_bundle_sha256 mismatch";
            return false;
        }
    }
    if (bundle.vc_records.empty() && bundle.spirv_equiv_records.empty()) {
        err = "GpuCertifiedBundle contains zero verification conditions";
        return false;
    }
    uint32_t vcLratCount = 0;
    for (const auto& rec : bundle.vc_records) {
        if (rec.cert_kind == brass::verify::ProofCertificateKind::LratSatProof) ++vcLratCount;
    }
    if (bundle.receipt.proof_count != vcLratCount) {
        err = "GpuCertifiedBundle receipt proof_count does not match MIR safety LRAT records";
        return false;
    }

    std::vector<StagedBundleVc> local;
    auto stageRecords = [&](const std::string& stage,
                            const std::vector<brass::verify::GpuVcProofRecord>& records) -> bool {
        for (const auto& rec : records) {
            if (rec.vc_name.empty() || rec.vc_smt2_sha256.is_zero()) {
                err = "GPU VC missing name or vc_smt2_sha256";
                return false;
            }
            StagedBundleVc item;
            item.entry.stage = stage;
            item.entry.function_name = fnName;
            item.entry.vc_name = rec.vc_name;
            item.entry.cert_kind = rec.cert_kind;
            item.entry.vc_smt2_sha256 = rec.vc_smt2_sha256;
            item.entry.cnf_sha256 = rec.cnf_sha256;

            if (rec.cert_kind == brass::verify::ProofCertificateKind::LratSatProof) {
                if (!rec.sat_proof.assumption_clauses.empty() || rec.sat_proof.original_clauses.empty() ||
                    rec.sat_proof.steps.empty() || rec.cnf_sha256.is_zero()) {
                    err = "GPU VC '" + rec.vc_name + "' missing valid retained SAT proof payload";
                    return false;
                }
                const brass::verify::SatProof canon = brass::verify::canonicalize_sat_proof(rec.sat_proof);
                const auto chk = brass::verify::verify_lrat_proof(canon);
                if (!chk.valid) {
                    err = "GPU VC '" + rec.vc_name + "' LRAT self-check failed: " + chk.diagnostic;
                    return false;
                }
                item.cnfText = brass::verify::export_dimacs_cnf(canon);
                item.lratText = brass::verify::export_lrat(canon);
                if (brass::verify::sha256_string(item.cnfText) != rec.cnf_sha256) {
                    err = "GPU VC '" + rec.vc_name + "' exported CNF SHA-256 mismatch";
                    return false;
                }
                item.entry.proof_steps = chk.steps_checked;
                item.entry.proof_hints = chk.hints_checked;
                const size_t idx = outStaged.size() + local.size();
                const std::string stem = std::to_string(idx) + "_" + sanitizeBundleStem(stage) + "_" +
                                         sanitizeBundleStem(fnName) + "_" + sanitizeBundleStem(rec.vc_name);
                item.entry.cnf_file = stem + ".cnf";
                item.entry.lrat_file = stem + ".lrat";
            } else if (rec.cert_kind == brass::verify::ProofCertificateKind::ConstantFalse) {
                if (requireLrat) {
                    err = "GPU VC '" + rec.vc_name + "' is ConstantFalse (rejected by requireLrat)";
                    return false;
                }
                if (!rec.cnf_sha256.is_zero() || !rec.sat_proof.original_clauses.empty() ||
                    !rec.sat_proof.assumption_clauses.empty() || !rec.sat_proof.steps.empty()) {
                    err = "GPU VC '" + rec.vc_name + "' ConstantFalse carries unexpected payload";
                    return false;
                }
            } else {
                err = "GPU VC '" + rec.vc_name + "' has non-exportable certificate kind";
                return false;
            }
            local.push_back(std::move(item));
        }
        return true;
    };

    if (!stageRecords("gpu_mir_safety", bundle.vc_records)) return false;
    if (bundle.spirv_equiv_proven && !bundle.spirv_equiv_records.empty()) {
        if (!stageRecords("gpu_mir_to_spirv", bundle.spirv_equiv_records)) return false;
    }
    for (auto& item : local) outStaged.push_back(std::move(item));
    return true;
}

inline bool writeTextFileNoFollow(const std::filesystem::path& p,
                                  std::string_view content,
                                  std::vector<std::filesystem::path>& writtenFiles,
                                  std::string& err) {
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

inline std::string serializeManifestJson(const std::vector<StagedBundleVc>& staged) {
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

inline bool clearExistingBundleManifestNoFollow(const std::string& emitBundleDir,
                                                std::string& err) {
    const std::filesystem::path bundlePath = stripTrailingSeps(utf8Path(emitBundleDir));
    std::string badSym;
    if (hasSymlinkComponent(bundlePath, badSym)) {
        err = "refusing to export proof bundle through symbolic link '" + badSym + "'";
        return false;
    }
    const std::filesystem::path manifestPath = bundlePath / utf8Path("manifest.json");
    if (isSymlinkPath(manifestPath)) {
        err = "refusing to clear symbolic link manifest.json in '" + emitBundleDir + "'";
        return false;
    }
    std::error_code rmEc, exEc;
    std::filesystem::remove(manifestPath, rmEc);
    if (rmEc || std::filesystem::exists(manifestPath, exEc)) {
        err = "failed to clear pre-existing manifest.json in '" + emitBundleDir + "'";
        return false;
    }
    return true;
}

inline bool writeStagedBundleAtomicNoFollow(const std::string& emitBundleDir,
                                            const std::vector<StagedBundleVc>& stagedVcs,
                                            std::string& err) {
    if (stagedVcs.empty()) {
        err = "proof bundle produced zero entries";
        return false;
    }
    const std::filesystem::path bundlePath = stripTrailingSeps(utf8Path(emitBundleDir));
    std::string badSym;
    if (hasSymlinkComponent(bundlePath, badSym)) {
        err = "refusing to export proof bundle through symbolic link '" + badSym + "'";
        return false;
    }
    const std::filesystem::path manifestPath = bundlePath / utf8Path("manifest.json");

    std::vector<std::filesystem::path> writtenFiles;
    bool committed = false;
    struct PartialCleanupGuard {
        std::vector<std::filesystem::path>& files;
        bool& committed;
        ~PartialCleanupGuard() {
            if (committed) return;
            std::error_code rmEc;
            for (const auto& wf : files) std::filesystem::remove(wf, rmEc);
        }
    } cleanupGuard{writtenFiles, committed};

    // Pre-check permissions and symlink status for EVERY target before creating any file.
    for (const auto& item : stagedVcs) {
        if (item.entry.cert_kind == brass::verify::ProofCertificateKind::LratSatProof) {
            const auto cp = bundlePath / utf8Path(item.entry.cnf_file);
            const auto lp = bundlePath / utf8Path(item.entry.lrat_file);
            requirePathAccess(pathToUtf8(cp), /*write=*/true);
            requirePathAccess(pathToUtf8(lp), /*write=*/true);
            if (isSymlinkPath(cp) || isSymlinkPath(lp)) {
                err = "refusing to write through symbolic link in '" + emitBundleDir + "'";
                return false;
            }
        }
    }
    requirePathAccess(pathToUtf8(manifestPath), /*write=*/true);
    if (isSymlinkPath(manifestPath)) {
        err = "refusing to write through symbolic link manifest.json";
        return false;
    }
    std::error_code mkEc;
    std::filesystem::create_directories(bundlePath, mkEc);
    if (mkEc || hasSymlinkComponent(bundlePath, badSym)) {
        err = "failed to create non-symlink proof bundle directory '" + emitBundleDir + "'";
        return false;
    }
    for (const auto& item : stagedVcs) {
        if (item.entry.cert_kind == brass::verify::ProofCertificateKind::LratSatProof) {
            if (!writeTextFileNoFollow(bundlePath / utf8Path(item.entry.cnf_file),
                                       item.cnfText, writtenFiles, err) ||
                !writeTextFileNoFollow(bundlePath / utf8Path(item.entry.lrat_file),
                                       item.lratText, writtenFiles, err)) {
                return false;
            }
        }
    }
    if (!writeTextFileNoFollow(manifestPath, serializeManifestJson(stagedVcs), writtenFiles, err)) {
        return false;
    }
    committed = true;
    return true;
}

}  // namespace bro::bronze_host::verify_bundle_detail
