#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bro::net {

struct DeterminismHazard {
    std::string kind;
    std::string message;
    std::string remediation;
    std::string functionName;
    uint32_t line = 1;
    uint32_t column = 1;
};

struct DeterminismAuditResult {
    bool determinismLintPassed = false;
    std::string certificateHash;
    std::vector<DeterminismHazard> hazards;
    std::string errorSummary;
};

// Audits a JS tick function's source code using bronze's static replay lint
// (rejecting Date/performance/Math.random/for..in/outer state/host I/O
// hazards) and computes a SHA-256 hex source audit digest. Floating-point math
// is the platform's: a tick replays the same on one machine, not to the bit
// across machines.
DeterminismAuditResult verifyTickSource(std::string_view tickSource);

struct VerifiedCapsule {
    uint32_t version = 1;
    std::string source;
    std::string entryName = "capsule";
    std::string authorId = "peer-0";
    bool determinismLintPassed = false;
    bool hazardFree = false;
    uint32_t hazardCount = 0;
    std::vector<DeterminismHazard> hazards;
    std::string sha256;
    std::string certificateHash;
    std::string errorSummary;
};

struct CapsulePolicy {
    bool requireDeterminismLint = true;
    bool requireHazardFree = true;
    std::string expectedSha256;
    std::string expectedCertificateHash;
};

struct CapsuleVerifyResult {
    bool valid = false;
    bool tampered = false;
    bool determinismLintPassed = false;
    bool hazardFree = false;
    uint32_t hazardCount = 0;
    std::vector<DeterminismHazard> hazards;
    std::string sha256;
    std::string certificateHash;
    std::string reason;
};

// Packages a JS function source into a P2P code capsule: its SHA-256 digest,
// the determinism lint's verdict and hazards (including a token scan for host
// I/O names), and a certificate hash over both. The lint is not a sandbox:
// code that passes it can still reach globals, so a receiver runs only code
// whose digest it already trusts (bro.net.loadVerifiedCapsule enforces that).
VerifiedCapsule createVerifiedCapsule(std::string_view source,
                                      std::string_view entryName = "capsule",
                                      std::string_view authorId = "peer-0");

// Re-audits a received capsule from scratch: a digest or certificate that does
// not match the source, or lint claims the source does not earn, mark it
// tampered; then the receiver's CapsulePolicy (required lint, pinned digest).
CapsuleVerifyResult verifyCapsule(const VerifiedCapsule& capsule,
                                  const CapsulePolicy& policy = {});

// Computes the canonical 64-bit FNV-1a checksum of a state byte buffer.
uint64_t computeStateFnv1a64(std::span<const uint8_t> bytes) noexcept;

// Formats a 64-bit checksum as a 16-character lowercase hex string.
std::string formatChecksumHex(uint64_t checksum);

}  // namespace bro::net
