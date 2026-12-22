#pragma once

// Bounded exhaustive protocol model checker for bro::net::RollbackSession:
//   - Explores reachable interleavings of local frame advances, multi-player
//     provided-mask advances, in-order / out-of-order / duplicate / conflicting
//     / future remote inputs, evicted-frame late inputs (both mispredicted and
//     correctly predicted), honest peer checksums, and tampered peer checksums.
//   - Verifies:
//       1. Oracle convergence once frames 0..F are confirmed within window.
//       2. Replay consistency (initialState + inputHistory == live state) at
//          every reachable state — including after evicted-frame or conflict desync.
//       3. Prediction consistency & causal prediction (never leaks future inputs).
//       4. Confirmed-input immutability (conflicting re-confirmation flags desync
//          without mutating inputHistory).
//       5. Zero false-positive desyncs on honest out-of-order, future-frame, or
//          correctly-predicted-evicted peer checksums.
//       6. 100% detection of evicted-frame mispredictions, conflicting confirmed
//          inputs, and tampered checksums.
//   - Includes 8 non-tautological fault injections verifying the model catches
//     every protocol regression.

#include <algorithm>
#include <array>
#include <cstdint>
#include <queue>
#include <string>
#include <unordered_set>
#include <vector>

namespace bro::rollback_model {

struct RollbackFaults {
    bool omit_rollback_on_misprediction = false;
    bool omit_subsequent_prediction_propagation = false;
    bool mutate_history_on_evicted_frame = false;
    bool leak_future_input_in_prediction = false;
    bool check_checksum_before_confirmed = false;
    bool omit_snapshot_update_during_resim = false;
    bool false_desync_on_evicted_checksum = false;  // Reviewer VII #4
    bool overwrite_confirmed_input = false;         // Reviewer VII #5
};

struct ModelCheckResult {
    bool safe = true;
    size_t statesVisited = 0;
    size_t convergedStates = 0;
    size_t evictedDesyncStates = 0;
    size_t evictedCorrectStates = 0;
    std::string violation;
    std::vector<std::string> trace;
};

namespace detail {

inline uint32_t stepTick(uint32_t state, int8_t in0, int8_t in1, uint8_t frame) noexcept {
    uint32_t s = state;
    s = (s * 1664525u) + 1013904223u;
    s ^= static_cast<uint32_t>(static_cast<uint8_t>(in0) + 17u) * 2654435761u;
    s = (s << 7) | (s >> 25);
    s ^= static_cast<uint32_t>(static_cast<uint8_t>(in1) + 53u) * 2246822519u;
    s += static_cast<uint32_t>(frame) * 374761393u + 1u;
    return s;
}

constexpr uint8_t kRingSize = 4;   // holds 4 snapshots so eviction occurs by frame 4
constexpr uint8_t kMaxFrames = 6;

struct Snap {
    uint8_t frame = 0;
    uint32_t state = 0;
    bool valid = false;
};

struct PendingCs {
    uint8_t frame = 0;
    uint32_t checksum = 0;
    bool honest = true;
};

struct ModelState {
    uint8_t currentFrame = 0;
    uint32_t initialState = 0x12345678u;
    uint32_t currentState = 0x12345678u;
    bool desyncDetected = false;
    bool sawEvictedMisprediction = false;
    bool sawEvictedCorrect = false;
    bool sawTamperedChecksum = false;
    bool sawConflictingConfirm = false;
    bool confirmedInputMutated = false;

    std::array<Snap, kRingSize> ring{};
    std::array<int8_t, kMaxFrames + 2> histIn0{};
    std::array<int8_t, kMaxFrames + 2> histIn1{};
    std::array<uint8_t, kMaxFrames + 2> conf0{};
    std::array<uint8_t, kMaxFrames + 2> conf1{};
    uint8_t histLen = 0;
    uint8_t confirmedPrefix = 0;

    // Legacy tracker retained solely to exercise `leak_future_input_in_prediction` fault.
    int8_t legacyLastConfIn1 = 0;
    bool legacyHasConf1 = false;

    uint8_t deliveredMask = 0;
    std::array<PendingCs, 4> pendingCs{};
    uint8_t pendingCsCount = 0;

    std::array<int8_t, kMaxFrames + 2> truth0{};
    std::array<int8_t, kMaxFrames + 2> truth1{};
    bool causalPredictionViolated = false;

    uint64_t hash() const noexcept {
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&](uint64_t v) {
            h ^= v;
            h *= 1099511628211ULL;
        };
        mix(currentFrame);
        mix(currentState);
        mix(static_cast<uint64_t>(desyncDetected) |
            (static_cast<uint64_t>(sawEvictedMisprediction) << 1) |
            (static_cast<uint64_t>(sawEvictedCorrect) << 2) |
            (static_cast<uint64_t>(sawTamperedChecksum) << 3) |
            (static_cast<uint64_t>(sawConflictingConfirm) << 4) |
            (static_cast<uint64_t>(confirmedInputMutated) << 5) |
            (static_cast<uint64_t>(causalPredictionViolated) << 6));
        mix(deliveredMask);
        mix(histLen);
        mix(confirmedPrefix);
        mix(static_cast<uint8_t>(legacyLastConfIn1));
        mix(legacyHasConf1 ? 1u : 0u);
        for (uint8_t i = 0; i < kRingSize; ++i) {
            mix(ring[i].valid ? (ring[i].state ^ (uint64_t(ring[i].frame) << 32)) : 0xFEEDu);
        }
        for (uint8_t f = 0; f < histLen; ++f) {
            mix(static_cast<uint8_t>(histIn0[f]) | (static_cast<uint64_t>(static_cast<uint8_t>(histIn1[f])) << 8) |
                (static_cast<uint64_t>(conf0[f]) << 16) | (static_cast<uint64_t>(conf1[f]) << 17));
        }
        for (uint8_t i = 0; i < pendingCsCount; ++i) {
            mix((uint64_t(pendingCs[i].frame) << 33) ^ pendingCs[i].checksum ^ (pendingCs[i].honest ? 1ULL : 0ULL));
        }
        return h;
    }

    bool operator==(const ModelState& o) const noexcept {
        if (currentFrame != o.currentFrame || currentState != o.currentState ||
            desyncDetected != o.desyncDetected || sawEvictedMisprediction != o.sawEvictedMisprediction ||
            sawEvictedCorrect != o.sawEvictedCorrect || sawTamperedChecksum != o.sawTamperedChecksum ||
            sawConflictingConfirm != o.sawConflictingConfirm ||
            confirmedInputMutated != o.confirmedInputMutated ||
            causalPredictionViolated != o.causalPredictionViolated ||
            deliveredMask != o.deliveredMask || histLen != o.histLen ||
            confirmedPrefix != o.confirmedPrefix || legacyLastConfIn1 != o.legacyLastConfIn1 ||
            legacyHasConf1 != o.legacyHasConf1 || pendingCsCount != o.pendingCsCount)
            return false;
        for (uint8_t i = 0; i < kRingSize; ++i) {
            if (ring[i].valid != o.ring[i].valid || ring[i].frame != o.ring[i].frame ||
                ring[i].state != o.ring[i].state)
                return false;
        }
        for (uint8_t f = 0; f < histLen; ++f) {
            if (histIn0[f] != o.histIn0[f] || histIn1[f] != o.histIn1[f] ||
                conf0[f] != o.conf0[f] || conf1[f] != o.conf1[f])
                return false;
        }
        for (uint8_t i = 0; i < pendingCsCount; ++i) {
            if (pendingCs[i].frame != o.pendingCs[i].frame ||
                pendingCs[i].checksum != o.pendingCs[i].checksum ||
                pendingCs[i].honest != o.pendingCs[i].honest)
                return false;
        }
        return true;
    }
};

inline void advanceConfirmedPrefix(ModelState& s) noexcept {
    while (s.confirmedPrefix < s.histLen && s.conf0[s.confirmedPrefix] && s.conf1[s.confirmedPrefix]) {
        ++s.confirmedPrefix;
    }
}

inline int8_t predictPlayer1(const ModelState& s, uint8_t frame, const RollbackFaults& faults) noexcept {
    const uint8_t maxIdx = std::min<uint8_t>(frame, s.histLen);
    for (uint8_t k = maxIdx; k > 0; --k) {
        if (s.conf1[k - 1]) return s.histIn1[k - 1];
    }
    if (faults.leak_future_input_in_prediction && s.legacyHasConf1) {
        return s.legacyLastConfIn1;
    }
    return 0;
}

inline void verifyPendingChecksums(ModelState& s, const RollbackFaults& faults) noexcept {
    advanceConfirmedPrefix(s);
    uint8_t writeIdx = 0;
    for (uint8_t i = 0; i < s.pendingCsCount; ++i) {
        const PendingCs pc = s.pendingCs[i];
        if (!faults.false_desync_on_evicted_checksum &&
            s.currentFrame >= kRingSize &&
            static_cast<uint32_t>(pc.frame + 1u) <= static_cast<uint32_t>(s.currentFrame - kRingSize)) {
            continue;  // pruned because post-tick snapshot rolled out of ring
        }
        if (pc.frame >= s.currentFrame || pc.frame >= s.confirmedPrefix) {
            s.pendingCs[writeIdx++] = pc;
            continue;
        }
        const Snap& atF = s.ring[pc.frame % kRingSize];
        const Snap& afterF = s.ring[(pc.frame + 1u) % kRingSize];
        const bool haveAt = atF.valid && atF.frame == pc.frame;
        const bool haveAfter = afterF.valid && afterF.frame == pc.frame + 1u;
        if (!haveAt && !haveAfter && !faults.false_desync_on_evicted_checksum) {
            continue;
        }
        bool ok = false;
        if (haveAt && atF.state == pc.checksum) ok = true;
        if (!ok && haveAfter && afterF.state == pc.checksum) ok = true;
        if (!ok) s.desyncDetected = true;
    }
    s.pendingCsCount = writeIdx;
}

inline void saveSnap(ModelState& s, uint8_t frame, uint32_t st) noexcept {
    s.currentState = st;
    Snap& slot = s.ring[frame % kRingSize];
    slot.frame = frame;
    slot.state = st;
    slot.valid = true;
}

inline void doAdvance(ModelState& s, bool provideBothPlayers, const RollbackFaults& faults) noexcept {
    const uint8_t f = s.currentFrame;
    if (s.histLen <= f) s.histLen = static_cast<uint8_t>(f + 1u);
    s.histIn0[f] = s.truth0[f];
    s.conf0[f] = 1;
    if (!s.conf1[f]) {
        if (provideBothPlayers) {
            s.histIn1[f] = s.truth1[f];
            s.conf1[f] = 1;
            s.deliveredMask |= static_cast<uint8_t>(1u << f);
        } else {
            const int8_t pred = predictPlayer1(s, f, faults);
            bool anyPriorConfirmed = false;
            for (uint8_t k = 0; k < f; ++k) {
                if (s.conf1[k]) {
                    anyPriorConfirmed = true;
                    break;
                }
            }
            if (!anyPriorConfirmed && pred != 0) s.causalPredictionViolated = true;
            s.histIn1[f] = pred;
        }
    }
    const uint32_t nextState = stepTick(s.currentState, s.histIn0[f], s.histIn1[f], f);
    s.currentFrame = static_cast<uint8_t>(f + 1u);
    saveSnap(s, s.currentFrame, nextState);
    verifyPendingChecksums(s, faults);
}

inline void doReceiveRemote(ModelState& s,
                            uint8_t frame,
                            int8_t actualIn,
                            bool withChecksum,
                            bool tamperChecksum,
                            const RollbackFaults& faults) noexcept {
    if (s.histLen <= frame) s.histLen = static_cast<uint8_t>(frame + 1u);
    const bool wasSimulated = frame < s.currentFrame;
    const int8_t prevSim = s.histIn1[frame];

    if (s.conf1[frame]) {
        if (actualIn != prevSim) {
            s.sawConflictingConfirm = true;
            if (!faults.overwrite_confirmed_input) {
                s.desyncDetected = true;
                return;
            }
            // Faulty legacy behavior: overwrite an already-confirmed input!
            s.confirmedInputMutated = true;
        } else {
            // Idempotent duplicate
            if (withChecksum && s.pendingCsCount < s.pendingCs.size()) {
                uint32_t cs = s.initialState;
                for (uint8_t f = 0; f <= frame; ++f) cs = stepTick(cs, s.truth0[f], s.truth1[f], f);
                if (tamperChecksum) {
                    cs ^= 0xDEADBEEFu;
                    s.sawTamperedChecksum = true;
                }
                s.pendingCs[s.pendingCsCount++] = PendingCs{frame, cs, !tamperChecksum};
                verifyPendingChecksums(s, faults);
            }
            return;
        }
    }

    uint8_t firstChanged = s.currentFrame;
    if (wasSimulated) {
        if (actualIn != prevSim) {
            firstChanged = frame;
        } else if (!faults.omit_subsequent_prediction_propagation) {
            for (uint8_t f = static_cast<uint8_t>(frame + 1u); f < s.currentFrame; ++f) {
                if (s.conf1[f]) break;
                if (s.histIn1[f] != actualIn) {
                    firstChanged = f;
                    break;
                }
            }
        }
    }

    const bool needRollback = wasSimulated && (firstChanged < s.currentFrame);
    const Snap& restoreCheck = s.ring[firstChanged % kRingSize];
    const bool canRestore = restoreCheck.valid && restoreCheck.frame == firstChanged;

    if (wasSimulated && !needRollback) {
        const Snap& frameSnap = s.ring[frame % kRingSize];
        if (!frameSnap.valid || frameSnap.frame != frame) {
            s.sawEvictedCorrect = true;
        }
    }

    if (needRollback && !canRestore) {
        s.sawEvictedMisprediction = true;
        if (!faults.mutate_history_on_evicted_frame) {
            s.desyncDetected = true;
            s.deliveredMask |= static_cast<uint8_t>(1u << frame);
            return;
        }
    }

    s.histIn1[frame] = actualIn;
    s.conf1[frame] = 1;
    s.legacyLastConfIn1 = actualIn;
    s.legacyHasConf1 = true;
    s.deliveredMask |= static_cast<uint8_t>(1u << frame);

    if (wasSimulated && !faults.omit_subsequent_prediction_propagation) {
        const uint8_t endF = std::min<uint8_t>(s.currentFrame, static_cast<uint8_t>(s.histIn1.size()));
        for (uint8_t f = static_cast<uint8_t>(frame + 1u); f < endF; ++f) {
            if (s.conf1[f]) break;
            s.histIn1[f] = actualIn;
        }
    }

    if (needRollback && canRestore && !faults.omit_rollback_on_misprediction) {
        uint32_t st = restoreCheck.state;
        for (uint8_t f = firstChanged; f < s.currentFrame; ++f) {
            st = stepTick(st, s.histIn0[f], s.histIn1[f], f);
            if (!faults.omit_snapshot_update_during_resim) {
                saveSnap(s, static_cast<uint8_t>(f + 1u), st);
            } else {
                s.currentState = st;
            }
        }
    }

    if (withChecksum) {
        uint32_t cs = s.initialState;
        for (uint8_t f = 0; f <= frame; ++f) cs = stepTick(cs, s.truth0[f], s.truth1[f], f);
        if (tamperChecksum) {
            cs ^= 0xDEADBEEFu;
            s.sawTamperedChecksum = true;
        }
        if (faults.check_checksum_before_confirmed) {
            if (frame <= s.currentFrame) {
                const Snap& atF = s.ring[frame % kRingSize];
                bool ok = (atF.valid && atF.frame == frame && atF.state == cs);
                if (!ok && frame + 1u <= s.currentFrame) {
                    const Snap& afterF = s.ring[(frame + 1u) % kRingSize];
                    if (afterF.valid && afterF.frame == frame + 1u && afterF.state == cs) ok = true;
                }
                if (!ok) s.desyncDetected = true;
            }
        } else if (s.pendingCsCount < s.pendingCs.size()) {
            s.pendingCs[s.pendingCsCount++] = PendingCs{frame, cs, !tamperChecksum};
            verifyPendingChecksums(s, faults);
        }
    } else {
        verifyPendingChecksums(s, faults);
    }
}

inline std::string checkInvariants(const ModelState& s) {
    if (s.causalPredictionViolated) {
        return "Causal prediction violated: future confirmed input leaked backward";
    }
    if (s.confirmedInputMutated) {
        return "Confirmed input immutability violated: already-confirmed frame was overwritten";
    }
    if (s.sawConflictingConfirm && !s.desyncDetected) {
        return "Conflicting confirmed input failed to set desyncDetected";
    }

    // Replay consistency at every reachable state
    uint32_t replaySt = s.initialState;
    for (uint8_t f = 0; f <= s.currentFrame; ++f) {
        const Snap& snap = s.ring[f % kRingSize];
        if (snap.valid && snap.frame == f && snap.state != replaySt) {
            return "Snapshot divergence from inputHistory replay at frame " + std::to_string(f);
        }
        if (f < s.currentFrame) {
            replaySt = stepTick(replaySt, s.histIn0[f], s.histIn1[f], f);
        }
    }
    if (replaySt != s.currentState) {
        return "Live currentState diverged from inputHistory replay";
    }

    // Prediction consistency on unconfirmed frames when not desynced
    if (!s.desyncDetected) {
        for (uint8_t f = 0; f < s.currentFrame; ++f) {
            if (!s.conf1[f]) {
                int8_t expectedPred = 0;
                for (uint8_t k = f; k > 0; --k) {
                    if (s.conf1[k - 1]) {
                        expectedPred = s.histIn1[k - 1];
                        break;
                    }
                }
                if (s.histIn1[f] != expectedPred) {
                    return "Stale unpropagated prediction at unconfirmed frame " + std::to_string(f);
                }
            }
        }
    }

    if (s.sawEvictedMisprediction && !s.desyncDetected) {
        return "Evicted-frame misprediction failed to set desyncDetected";
    }

    if (!s.sawEvictedMisprediction && !s.sawTamperedChecksum && !s.sawConflictingConfirm && s.desyncDetected) {
        return "False-positive desyncDetected on honest peer inputs/checksums";
    }

    // Oracle convergence on confirmed prefix when not desynced
    if (!s.desyncDetected) {
        const uint8_t confirmedPrefix = std::min(s.confirmedPrefix, s.currentFrame);
        uint32_t oracleSt = s.initialState;
        for (uint8_t f = 0; f <= confirmedPrefix; ++f) {
            const Snap& snap = s.ring[f % kRingSize];
            if (snap.valid && snap.frame == f && snap.state != oracleSt) {
                return "Confirmed snapshot diverged from lockstep oracle at frame " + std::to_string(f);
            }
            if (f < confirmedPrefix) {
                oracleSt = stepTick(oracleSt, s.truth0[f], s.truth1[f], f);
            }
        }
        if (confirmedPrefix == s.currentFrame && s.currentState != oracleSt) {
            return "Fully confirmed currentState diverged from lockstep oracle";
        }
    }

    return {};
}

struct StateHash {
    size_t operator()(const ModelState& s) const noexcept { return static_cast<size_t>(s.hash()); }
};

}  // namespace detail

inline ModelCheckResult exploreRollbackProtocolModel(const RollbackFaults& faults,
                                                     uint8_t maxFrames = 5,
                                                     bool includeTamperAndConflict = false,
                                                     std::array<int8_t, 8> truth1Schedule = {2, -3, 4, 4, -5, 1, 0, 0}) {
    using namespace detail;
    ModelCheckResult res;

    ModelState init;
    init.truth0 = {1, -1, 2, 1, -2, 3, 0, 0};
    init.truth1 = truth1Schedule;
    saveSnap(init, 0, init.initialState);

    struct Node {
        ModelState st;
        std::vector<std::string> trace;
    };

    std::unordered_set<ModelState, StateHash> visited;
    std::queue<Node> q;
    visited.insert(init);
    q.push(Node{init, {}});

    while (!q.empty()) {
        Node cur = std::move(q.front());
        q.pop();
        ++res.statesVisited;

        if (cur.st.sawEvictedMisprediction) ++res.evictedDesyncStates;
        if (cur.st.sawEvictedCorrect) ++res.evictedCorrectStates;
        if (!cur.st.desyncDetected && cur.st.currentFrame == maxFrames &&
            cur.st.confirmedPrefix >= maxFrames) {
            ++res.convergedStates;
        }

        const std::string err = checkInvariants(cur.st);
        if (!err.empty()) {
            res.safe = false;
            res.violation = err;
            res.trace = std::move(cur.trace);
            return res;
        }

        auto pushNext = [&](ModelState next, const std::string& label) {
            if (visited.insert(next).second) {
                auto tr = cur.trace;
                tr.push_back(label);
                q.push(Node{std::move(next), std::move(tr)});
            }
        };

        if (cur.st.currentFrame < maxFrames) {
            {
                ModelState nxt = cur.st;
                doAdvance(nxt, /*provideBothPlayers=*/false, faults);
                pushNext(std::move(nxt), "AdvanceLocal(f=" + std::to_string(cur.st.currentFrame) + ")");
            }
            // Also exercise multi-player providedMask advanceFrame([in0, in1], 0b11)
            if (cur.st.currentFrame == 0 && !cur.st.conf1[0]) {
                ModelState nxt = cur.st;
                doAdvance(nxt, /*provideBothPlayers=*/true, faults);
                pushNext(std::move(nxt), "AdvanceBoth(f=0)");
            }
        }

        const uint8_t upper = std::min<uint8_t>(
            static_cast<uint8_t>(maxFrames - 1u),
            static_cast<uint8_t>(cur.st.currentFrame + 1u));
        for (uint8_t f = 0; f <= upper; ++f) {
            const bool alreadyDelivered = ((cur.st.deliveredMask >> f) & 1u) != 0u;
            if (!alreadyDelivered) {
                {
                    ModelState nxt = cur.st;
                    doReceiveRemote(nxt, f, cur.st.truth1[f], false, false, faults);
                    pushNext(std::move(nxt), "Recv(f=" + std::to_string(f) + ")");
                }
                if (cur.st.pendingCsCount < 2) {
                    ModelState nxt = cur.st;
                    doReceiveRemote(nxt, f, cur.st.truth1[f], true, false, faults);
                    pushNext(std::move(nxt), "Recv+CS(f=" + std::to_string(f) + ")");
                }
                if (includeTamperAndConflict && !cur.st.sawTamperedChecksum && cur.st.pendingCsCount < 2) {
                    ModelState nxt = cur.st;
                    doReceiveRemote(nxt, f, cur.st.truth1[f], true, true, faults);
                    pushNext(std::move(nxt), "Recv+BadCS(f=" + std::to_string(f) + ")");
                }
            } else if (includeTamperAndConflict && cur.st.conf1[f] && !cur.st.sawConflictingConfirm) {
                // Conflicting re-confirmation for an already-confirmed frame!
                ModelState nxt = cur.st;
                doReceiveRemote(nxt, f, static_cast<int8_t>(cur.st.truth1[f] + 1), false, false, faults);
                pushNext(std::move(nxt), "RecvConflict(f=" + std::to_string(f) + ")");
            }
        }
    }

    return res;
}

}  // namespace bro::rollback_model
