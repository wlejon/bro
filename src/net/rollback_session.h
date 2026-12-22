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
DeterminismAuditResult verifyRollbackTickSource(std::string_view tickSource);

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

inline uint32_t checksumLow32(uint64_t checksum) noexcept {
    return static_cast<uint32_t>(checksum & 0xFFFFFFFFu);
}

struct RollbackConfig {
    uint32_t playerCount = 2;
    uint32_t localPlayerId = 0;
    uint32_t maxRollbackFrames = 64;
    uint32_t stateSize = 64;
    bool allowUnverified = false;
    std::string tickSource;
    std::vector<uint8_t> initialStateBytes;
};

struct RollbackSnapshot {
    uint32_t frame = 0;
    std::vector<uint8_t> stateBytes;
    std::vector<int32_t> inputs;
    std::vector<uint8_t> inputConfirmed;
    uint64_t checksum = 0;
    std::string checksumHex;
    bool valid = false;
};

struct RollbackAdvanceResult {
    uint32_t frame = 0;
    uint64_t checksum = 0;
    std::string checksumHex;
    uint32_t checksumLow32 = 0;
};

struct RollbackRemoteInputResult {
    bool rolledBack = false;
    uint32_t framesResimulated = 0;
    uint32_t currentFrame = 0;
    std::string currentChecksum;
    bool desyncDetected = false;
};

struct RollbackStats {
    uint32_t currentFrame = 0;
    uint32_t rollbackCount = 0;
    uint64_t totalFramesResimulated = 0;
    bool determinismLintPassed = false;
    bool desyncDetectionEnabled = true;
    std::string certificateHash;
    bool desyncDetected = false;
};

struct ReplayVerifyResult {
    bool ok = false;
    uint32_t framesSimulated = 0;
    std::string expectedChecksum;
    std::string actualChecksum;
    bool determinismLintPassed = false;
};

class RollbackSession {
public:
    using TickFn = std::function<void(std::vector<uint8_t>& stateBytes,
                                      std::span<const int32_t> inputs,
                                      uint32_t frame)>;

    RollbackSession(const RollbackConfig& config, TickFn tickFn);

    bool determinismLintPassed() const noexcept { return audit_.determinismLintPassed; }
    bool desyncDetectionEnabled() const noexcept { return true; }
    const std::string& certificateHash() const noexcept { return audit_.certificateHash; }
    const std::vector<DeterminismHazard>& hazards() const noexcept { return audit_.hazards; }
    const std::string& errorSummary() const noexcept { return audit_.errorSummary; }

    uint32_t currentFrame() const noexcept { return currentFrame_; }
    uint32_t playerCount() const noexcept { return playerCount_; }
    uint32_t localPlayerId() const noexcept { return localPlayerId_; }
    uint32_t maxRollbackFrames() const noexcept { return maxRollbackFrames_; }
    uint32_t rollbackCount() const noexcept { return rollbackCount_; }
    uint64_t totalFramesResimulated() const noexcept { return totalFramesResimulated_; }
    bool desyncDetected() const noexcept { return desyncDetected_; }

    const std::vector<uint8_t>& stateBytes() const noexcept { return currentStateBytes_; }
    void setStateBytes(std::span<const uint8_t> bytes);

    uint64_t currentChecksum() const noexcept { return currentChecksum_; }
    const std::string& currentChecksumHex() const noexcept { return currentChecksumHex_; }

    // Advance one frame:
    // - `providedInputs` + `providedMask` supplies confirmed inputs for the
    //   selected players (and `localPlayerId_` is always confirmed, defaulting
    //   to 0 if omitted). Any other player whose input for `currentFrame` was
    //   not already confirmed via `receiveRemoteInput` uses causal input
    //   prediction (repeating their most recent confirmed input strictly before
    //   `currentFrame`, or 0).
    RollbackAdvanceResult advanceFrame(std::span<const int32_t> providedInputs,
                                       uint32_t providedMask = 0);

    // Convenience overload for single local player input.
    RollbackAdvanceResult advanceFrameSingle(int32_t localInput);

    // Record a confirmed remote (or local) player input for `frame`.
    // If `frame < currentFrame` and `actualInput` differs from the input used
    // when `frame` was simulated, rolls back to `frame` and re-simulates
    // `frame .. currentFrame - 1`. Conflicting re-confirmations for an already
    // confirmed (frame, playerId) or mispredictions on an evicted frame flag
    // `desyncDetected_` without corrupting the simulated input history.
    RollbackRemoteInputResult receiveRemoteInput(uint32_t frame,
                                                 uint32_t playerId,
                                                 int32_t actualInput,
                                                 std::string_view remoteChecksumHex = {});

    // Immediate snapshot checksum comparison against a retained snapshot at
    // `frame` (or `frame + 1` for post-tick comparison). Callers should invoke
    // this on a simulated, converged frame; missing or mismatched snapshots
    // flag `desyncDetected_`.
    bool verifyPeerChecksum(uint32_t frame, std::string_view remoteChecksumHex);

    const RollbackSnapshot* getSnapshot(uint32_t frame) const noexcept;
    RollbackStats getStats() const;

    // Deterministic binary replay export & verification.
    std::vector<uint8_t> exportReplay() const;
    ReplayVerifyResult verifyReplay(std::span<const uint8_t> replayBytes) const;

private:
    RollbackSnapshot& slotFor(uint32_t frame) noexcept {
        return ring_[frame % ring_.size()];
    }
    const RollbackSnapshot& slotFor(uint32_t frame) const noexcept {
        return ring_[frame % ring_.size()];
    }

    int32_t predictedInputFor(uint32_t frame, uint32_t playerId) const noexcept;
    void saveStateSnapshot(uint32_t frame, const std::vector<uint8_t>& bytes);
    void advanceConfirmedPrefix() noexcept;
    bool allInputsConfirmedThrough(uint32_t frame) const noexcept;
    void verifyPendingPeerChecksums();

    uint32_t playerCount_ = 2;
    uint32_t localPlayerId_ = 0;
    uint32_t maxRollbackFrames_ = 64;
    DeterminismAuditResult audit_;
    TickFn tickFn_;

    uint32_t currentFrame_ = 0;
    uint32_t rollbackCount_ = 0;
    uint64_t totalFramesResimulated_ = 0;
    bool desyncDetected_ = false;

    std::vector<uint8_t> initialStateBytes_;
    std::vector<uint8_t> currentStateBytes_;
    uint64_t currentChecksum_ = 0;
    std::string currentChecksumHex_;

    std::vector<RollbackSnapshot> ring_;
    // Full input log from frame 0 for deterministic replay export and prediction lookup.
    struct FrameInputRecord {
        std::vector<int32_t> inputs;
        std::vector<uint8_t> confirmed;
    };
    std::vector<FrameInputRecord> inputHistory_;
    // Monotonic count of leading frames [0 .. confirmedPrefixFrame_ - 1]
    // whose inputs are confirmed for all players (amortized O(1) lookup).
    uint32_t confirmedPrefixFrame_ = 0;
    std::map<uint32_t, std::vector<std::string>> pendingPeerChecksums_;
};

}  // namespace bro::net
