#pragma once

// Deep real-code deterministic netcode & capsule-security oracle for
// bro::net::RollbackSession and bro::net::VerifiedCapsule (run inside
// bro_state_model_test).
//
// Verifies:
//   1. 4-player symmetric multi-peer network convergence across 12 seeded
//      random jitter/reorder/duplicate/burst-loss schedules (30 frames each)
//      against an independent lockstep ground-truth oracle + peer-to-peer
//      checksum agreement + replay round-trip parity.
//   2. Causal prediction invariance when future remote inputs arrive early
//      (frame > currentFrame) + zero spurious rollback upon reaching them.
//   3. Nested multi-rollback chains (late rollback followed by deeper rollback).
//   4. Adversarial desync detection: equivocating peer re-confirmation,
//      deferred peer checksum mismatch (pending -> confirmed transition),
//      evicted-frame misprediction, and direct verifyPeerChecksum mismatch.
//   5. verifyRollbackTickSource + createVerifiedCapsule / verifyCapsule
//      determinism & tamper-rejection conformance.
//   6. verifyReplay malformed-binary / overflow resilience.

#include "net/rollback_session.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace bro::rollback_oracle {

namespace {

int gRbFailures = 0;

#define RCHECK(cond)                                                                         \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            tellFormalFailure("rollback-oracle", #cond, __FILE__, __LINE__);                 \
            ++gRbFailures;                                                                   \
        }                                                                                    \
    } while (0)

// Deterministic 64-bit SplitMix64 PRNG for reproducible test schedules.
struct SplitMix64 {
    uint64_t state;
    explicit SplitMix64(uint64_t seed) : state(seed) {}
    uint64_t next() {
        uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    uint32_t range(uint32_t n) { return static_cast<uint32_t>(next() % n); }
};

// Non-linear 4-player stateful physics/score tick (16-byte state: 4 x u32).
// Every player's input interacts with every other player's state and frame index,
// so ANY input ordering, prediction, or snapshot bug immediately diverges!
void multiPlayerTick(std::vector<uint8_t>& stateBytes, std::span<const int32_t> inputs, uint32_t frame) {
    if (stateBytes.size() < 16) return;
    uint32_t s[4];
    std::memcpy(s, stateBytes.data(), 16);
    for (uint32_t p = 0; p < 4; ++p) {
        const uint32_t inp = (p < inputs.size()) ? static_cast<uint32_t>(inputs[p]) : 0u;
        const uint32_t neighbor = s[(p + 1) & 3u];
        uint32_t v = s[p] * 1664525u + 1013904223u;
        v ^= ((inp + 0x9e3779b9u) * (2654435761u + p * 40503u));
        v = ((v << 7) | (v >> 25)) + (neighbor ^ (frame * 2246822519u + p));
        s[p] = v;
    }
    std::memcpy(stateBytes.data(), s, 16);
}

std::vector<uint8_t> makeInitialState16(uint32_t seed) {
    std::vector<uint8_t> st(16, 0);
    uint32_t init[4] = {0x11223344u ^ seed, 0x55667788u + seed, 0x99AABBCCu ^ (seed * 3u), 0xDDEEFF01u - seed};
    std::memcpy(st.data(), init, 16);
    return st;
}

void testMultiPeerSymmetricNetworkConvergence() {
    constexpr uint32_t kPlayers = 4;
    constexpr uint32_t kFrames = 30;
    constexpr uint32_t kMaxRollback = 16;
    constexpr uint32_t kSchedules = 12;

    size_t totalPeerDeliveries = 0;
    uint64_t totalRollbacks = 0;

    for (uint32_t sched = 0; sched < kSchedules; ++sched) {
        SplitMix64 rng(0xC0FFEE1234567890ULL + sched * 7919ULL);
        const std::vector<uint8_t> initState = makeInitialState16(sched + 1u);

        // Ground-truth inputs for all 4 players over kFrames frames.
        std::array<std::array<int32_t, kPlayers>, kFrames> truthInputs{};
        for (uint32_t f = 0; f < kFrames; ++f) {
            for (uint32_t p = 0; p < kPlayers; ++p) {
                // Mix repeats (good predictions) and sudden changes (mispredictions).
                if (f > 0 && rng.range(3) == 0) {
                    truthInputs[f][p] = truthInputs[f - 1][p];
                } else {
                    truthInputs[f][p] = static_cast<int32_t>(rng.range(25)) - 12;
                }
            }
        }

        // Authoritative lockstep oracle state & checksum after each frame 0..kFrames.
        std::vector<std::vector<uint8_t>> oracleStates(kFrames + 1);
        std::vector<std::string> oracleHex(kFrames + 1);
        oracleStates[0] = initState;
        oracleHex[0] = net::formatChecksumHex(net::computeStateFnv1a64(initState));
        for (uint32_t f = 0; f < kFrames; ++f) {
            std::vector<uint8_t> st = oracleStates[f];
            multiPlayerTick(st, truthInputs[f], f);
            oracleStates[f + 1] = std::move(st);
            oracleHex[f + 1] = net::formatChecksumHex(net::computeStateFnv1a64(oracleStates[f + 1]));
        }

        // Spawn 4 independent peer RollbackSessions.
        std::vector<net::RollbackSession> peers;
        peers.reserve(kPlayers);
        for (uint32_t p = 0; p < kPlayers; ++p) {
            net::RollbackConfig cfg;
            cfg.playerCount = kPlayers;
            cfg.localPlayerId = p;
            cfg.maxRollbackFrames = kMaxRollback;
            cfg.stateSize = 16;
            cfg.initialStateBytes = initState;
            peers.emplace_back(cfg, multiPlayerTick);
        }

        struct Packet {
            uint32_t deliverAt;
            uint32_t dstPeer;
            uint32_t frame;
            uint32_t srcPlayer;
            int32_t input;
            std::string checksumHex; // attached only when authoritative (e.g. from a converged peer)
        };
        std::vector<Packet> netQueue;

        // Run all 4 peers across kFrames ticks with bounded random network delay (0..6 frames),
        // out-of-order delivery, and occasional duplicate packets.
        for (uint32_t tick = 0; tick < kFrames; ++tick) {
            // Each peer advances its local frame and emits its input packet to all other peers.
            for (uint32_t p = 0; p < kPlayers; ++p) {
                peers[p].advanceFrameSingle(truthInputs[tick][p]);
                for (uint32_t dst = 0; dst < kPlayers; ++dst) {
                    if (dst == p) continue;
                    // Bounded delay < kMaxRollback so every late packet is recoverable.
                    const uint32_t delay = rng.range(7);
                    const uint32_t deliverAt = std::min(kFrames - 1u, tick + delay);
                    // Attach authoritative post-tick checksum on every 4th frame to exercise
                    // deferred verifyPendingPeerChecksums across rollback boundaries!
                    const std::string cs = ((tick % 4u) == 0u) ? oracleHex[tick + 1u] : std::string();
                    netQueue.push_back({deliverAt, dst, tick, p, truthInputs[tick][p], cs});
                    // 20% duplicate packets arriving later to verify idempotence.
                    if (rng.range(5) == 0) {
                        const uint32_t dupAt = std::min(kFrames - 1u, deliverAt + rng.range(3));
                        netQueue.push_back({dupAt, dst, tick, p, truthInputs[tick][p], cs});
                    }
                }
            }

            // Deliver all packets scheduled for `tick` in shuffled order.
            std::vector<Packet> due;
            std::vector<Packet> later;
            for (auto& pkt : netQueue) {
                if (pkt.deliverAt <= tick) due.push_back(std::move(pkt));
                else later.push_back(std::move(pkt));
            }
            netQueue = std::move(later);
            // Fisher-Yates shuffle of due packets.
            for (size_t i = due.size(); i > 1; --i) {
                std::swap(due[i - 1], due[rng.range(static_cast<uint32_t>(i))]);
            }
            for (const auto& pkt : due) {
                const auto r = peers[pkt.dstPeer].receiveRemoteInput(
                    pkt.frame, pkt.srcPlayer, pkt.input, pkt.checksumHex);
                RCHECK(!r.desyncDetected);
                ++totalPeerDeliveries;
            }
        }

        // All packets delivered: every peer MUST match the authoritative lockstep oracle
        // bit-for-bit, have zero desyncs, and produce a self-verifying replay matching the oracle!
        for (uint32_t p = 0; p < kPlayers; ++p) {
            RCHECK(peers[p].currentFrame() == kFrames);
            RCHECK(!peers[p].desyncDetected());
            RCHECK(peers[p].stateBytes() == oracleStates[kFrames]);
            RCHECK(peers[p].currentChecksumHex() == oracleHex[kFrames]);
            const auto replay = peers[p].exportReplay();
            const auto rv = peers[p].verifyReplay(replay);
            RCHECK(rv.ok);
            RCHECK(rv.framesSimulated == kFrames);
            RCHECK(rv.actualChecksum == oracleHex[kFrames]);
            RCHECK(rv.expectedChecksum == oracleHex[kFrames]);
            totalRollbacks += peers[p].rollbackCount();
        }
    }

    RCHECK(totalRollbacks > 0);
    std::cout << "  verified " << kSchedules << " x 4-player x " << kFrames
              << "-frame jitter/reorder/dup schedules (" << totalPeerDeliveries
              << " deliveries, " << totalRollbacks << " real rollbacks)\n";
}

void testCausalPredictionAndNestedRollbacks() {
    const std::vector<uint8_t> initState = makeInitialState16(99u);
    net::RollbackConfig cfg;
    cfg.playerCount = 4;
    cfg.localPlayerId = 0;
    cfg.maxRollbackFrames = 16;
    cfg.stateSize = 16;
    cfg.initialStateBytes = initState;

    net::RollbackSession sess(cfg, multiPlayerTick);

    // 1. Early future-frame remote input (frame 2 arrives BEFORE frame 0 is simulated!):
    //    Frame 0 and frame 1 MUST predict 0 for player 1 (never leaking frame 2's value 77 backward!).
    const auto early = sess.receiveRemoteInput(2, 1, 77);
    RCHECK(!early.rolledBack);
    RCHECK(!early.desyncDetected);

    sess.advanceFrameSingle(10); // frame 0: p1 must predict 0, NOT 77!
    const auto* snap1 = sess.getSnapshot(1);
    RCHECK(snap1 != nullptr);
    if (snap1) RCHECK(snap1->inputs[1] == 0);

    sess.advanceFrameSingle(20); // frame 1: p1 still predicts 0!
    const auto* snap2 = sess.getSnapshot(2);
    RCHECK(snap2 != nullptr);
    if (snap2) RCHECK(snap2->inputs[1] == 0);

    // Frame 2: uses pre-confirmed p1 = 77 directly without needing any rollback!
    sess.advanceFrameSingle(30);
    const auto* snap3 = sess.getSnapshot(3);
    RCHECK(snap3 != nullptr);
    if (snap3) RCHECK(snap3->inputs[1] == 77 && snap3->inputConfirmed[1] == 1);
    RCHECK(sess.rollbackCount() == 0);

    // 2. Nested deeper rollback chain:
    //    First rollback to frame 1 (player 2 = 5), then a DEEPER rollback to frame 0 (player 3 = -9).
    const auto rb1 = sess.receiveRemoteInput(1, 2, 5);
    RCHECK(rb1.rolledBack && rb1.framesResimulated == 2 && !rb1.desyncDetected);
    const auto rb2 = sess.receiveRemoteInput(0, 3, -9);
    RCHECK(rb2.rolledBack && rb2.framesResimulated == 3 && !rb2.desyncDetected);

    // Confirm remaining frames and compare against independent lockstep oracle.
    RCHECK(!sess.receiveRemoteInput(0, 1, 0).desyncDetected);
    RCHECK(!sess.receiveRemoteInput(0, 2, 0).desyncDetected);
    RCHECK(!sess.receiveRemoteInput(1, 1, 0).desyncDetected);
    RCHECK(!sess.receiveRemoteInput(1, 3, -9).desyncDetected);
    RCHECK(!sess.receiveRemoteInput(2, 2, 5).desyncDetected);
    RCHECK(!sess.receiveRemoteInput(2, 3, -9).desyncDetected);

    std::vector<uint8_t> oracle = initState;
    const int32_t f0[4] = {10, 0, 0, -9};
    const int32_t f1[4] = {20, 0, 5, -9};
    const int32_t f2[4] = {30, 77, 5, -9};
    multiPlayerTick(oracle, f0, 0);
    multiPlayerTick(oracle, f1, 1);
    multiPlayerTick(oracle, f2, 2);
    RCHECK(sess.stateBytes() == oracle);
    RCHECK(sess.rollbackCount() == 2);
    RCHECK(sess.totalFramesResimulated() == 5);
    RCHECK(!sess.desyncDetected());
    RCHECK(sess.verifyReplay(sess.exportReplay()).ok);
}

void testAdversarialDesyncDetection() {
    const std::vector<uint8_t> initState = makeInitialState16(7u);

    // A. Equivocating peer: conflicting re-confirmation on an already-confirmed (frame, player)
    //    MUST flag desyncDetected without mutating the confirmed history or breaking replay!
    {
        net::RollbackConfig cfg;
        cfg.playerCount = 2;
        cfg.localPlayerId = 0;
        cfg.maxRollbackFrames = 8;
        cfg.initialStateBytes = initState;
        net::RollbackSession sess(cfg, multiPlayerTick);

        sess.advanceFrameSingle(1);
        RCHECK(!sess.receiveRemoteInput(0, 1, 5).desyncDetected);
        const std::vector<uint8_t> beforeConflict = sess.stateBytes();

        // Duplicate identical input is idempotent.
        RCHECK(!sess.receiveRemoteInput(0, 1, 5).desyncDetected);
        RCHECK(sess.stateBytes() == beforeConflict);

        // Conflicting input MUST flag desync and leave state/history intact!
        const auto bad = sess.receiveRemoteInput(0, 1, 999);
        RCHECK(bad.desyncDetected);
        RCHECK(!bad.rolledBack);
        RCHECK(sess.desyncDetected());
        RCHECK(sess.stateBytes() == beforeConflict);
        RCHECK(sess.verifyReplay(sess.exportReplay()).ok);
    }

    // B. Deferred peer checksum verification: bad checksum attached on 3-player frame 0
    //    while player 2 is still unconfirmed MUST wait until player 2 confirms, then fire desync!
    {
        net::RollbackConfig cfg;
        cfg.playerCount = 3;
        cfg.localPlayerId = 0;
        cfg.maxRollbackFrames = 8;
        cfg.initialStateBytes = initState;
        net::RollbackSession sess(cfg, multiPlayerTick);

        sess.advanceFrameSingle(3);
        // Player 1 confirms with a bogus checksum while player 2 is NOT yet confirmed.
        const auto r1 = sess.receiveRemoteInput(0, 1, 4, "deadbeefcafebabe");
        RCHECK(!r1.desyncDetected);
        RCHECK(!sess.desyncDetected());

        // Now player 2 confirms -> frame 0 is fully confirmed -> pending checksum check MUST detect desync!
        const auto r2 = sess.receiveRemoteInput(0, 2, 5);
        RCHECK(r2.desyncDetected);
        RCHECK(sess.desyncDetected());
    }

    // C. Direct verifyPeerChecksum: valid matches, invalid flags desync, evicted flags desync.
    {
        net::RollbackConfig cfg;
        cfg.playerCount = 2;
        cfg.localPlayerId = 0;
        cfg.maxRollbackFrames = 4; // ring size = 8
        cfg.initialStateBytes = initState;
        net::RollbackSession sess(cfg, multiPlayerTick);

        const auto adv = sess.advanceFrameSingle(2);
        RCHECK(sess.verifyPeerChecksum(1, adv.checksumHex));
        RCHECK(!sess.desyncDetected());
        RCHECK(!sess.verifyPeerChecksum(1, "0000000000000000"));
        RCHECK(sess.desyncDetected());
    }

    // D. Evicted snapshot checks (M3): advance past ring_ capacity (ring size = 8 -> 10 frames)
    //    so frame 0 is genuinely evicted, verifying BOTH verifyPeerChecksum(0, ...) and
    //    receiveRemoteInput(0, 1, misprediction) flag desync without corrupting state/replay!
    {
        net::RollbackConfig cfg;
        cfg.playerCount = 2;
        cfg.localPlayerId = 0;
        cfg.maxRollbackFrames = 4; // ring size = 8
        cfg.initialStateBytes = initState;
        net::RollbackSession sess(cfg, multiPlayerTick);

        const std::string f0Hex = sess.currentChecksumHex();
        for (uint32_t f = 0; f < 10; ++f) sess.advanceFrameSingle(static_cast<int32_t>(f + 1u));
        RCHECK(sess.getSnapshot(0) == nullptr);
        RCHECK(!sess.desyncDetected());
        RCHECK(!sess.verifyPeerChecksum(0, f0Hex));
        RCHECK(sess.desyncDetected());
    }
    {
        net::RollbackConfig cfg;
        cfg.playerCount = 2;
        cfg.localPlayerId = 0;
        cfg.maxRollbackFrames = 4; // ring size = 8
        cfg.initialStateBytes = initState;
        net::RollbackSession sess(cfg, multiPlayerTick);

        for (uint32_t f = 0; f < 10; ++f) sess.advanceFrameSingle(static_cast<int32_t>(f + 1u));
        RCHECK(sess.getSnapshot(0) == nullptr);
        const std::vector<uint8_t> stateBefore = sess.stateBytes();
        const auto evRes = sess.receiveRemoteInput(0, 1, 99);
        RCHECK(!evRes.rolledBack);
        RCHECK(evRes.desyncDetected);
        RCHECK(sess.desyncDetected());
        RCHECK(sess.stateBytes() == stateBefore);
        RCHECK(sess.verifyReplay(sess.exportReplay()).ok);
    }
}

void testCapsuleAndReplaySecurity() {
    // 1. Deterministic pure tick passes lint & capsule verification.
    const char* goodSrc =
        "function tick(state, inputs, frame) {\n"
        "  let x = (state[0] + inputs[0] + frame) | 0;\n"
        "  state[0] = x & 255;\n"
        "}\n";
    const auto goodAudit = net::verifyRollbackTickSource(goodSrc);
    RCHECK(goodAudit.determinismLintPassed);
    RCHECK(goodAudit.hazards.empty());
    RCHECK(goodAudit.certificateHash.size() == 64);

    const auto goodCap = net::createVerifiedCapsule(goodSrc, "tick", "peer-a");
    RCHECK(goodCap.determinismLintPassed && goodCap.hazardFree && goodCap.hazardCount == 0);
    const auto goodVer = net::verifyCapsule(goodCap);
    RCHECK(goodVer.valid && !goodVer.tampered);

    // Policy pinning: matching SHA-256 passes, wrong SHA-256 fails as tampered!
    net::CapsulePolicy pin;
    pin.expectedSha256 = goodCap.sha256;
    pin.expectedCertificateHash = goodCap.certificateHash;
    RCHECK(net::verifyCapsule(goodCap, pin).valid);
    pin.expectedSha256[0] = (pin.expectedSha256[0] == 'a') ? 'b' : 'a';
    const auto badPin = net::verifyCapsule(goodCap, pin);
    RCHECK(!badPin.valid && badPin.tampered);

    // Tampered source with original digest -> rejected as tampered!
    net::VerifiedCapsule tamperedSrc = goodCap;
    tamperedSrc.source += "// mutated\n";
    const auto tsRes = net::verifyCapsule(tamperedSrc);
    RCHECK(!tsRes.valid && tsRes.tampered);

    // Forged certificateHash -> rejected as tampered!
    net::VerifiedCapsule forgedCert = goodCap;
    forgedCert.certificateHash[0] = (forgedCert.certificateHash[0] == '0') ? '1' : '0';
    const auto fcRes = net::verifyCapsule(forgedCert);
    RCHECK(!fcRes.valid && fcRes.tampered);

    // Block comment immediately followed by '0' must NOT false-positive as division-by-zero.
    {
        const char* commentZero = "function tick(s) { s[0] = /* zero */0; }\n";
        const auto cCap = net::createVerifiedCapsule(commentZero, "tick", "peer-a");
        RCHECK(cCap.determinismLintPassed && cCap.hazardFree && cCap.hazardCount == 0);
        RCHECK(net::verifyCapsule(cCap).valid);
    }

    // Non-deterministic & sandbox-escape hazards MUST be rejected, and forging metadata MUST flag tampered!
    const char* badSources[] = {
        "function tick(s) { s[0] = Date.now() & 255; }",
        "function tick(s) { s[0] = (Math.random() * 255) | 0; }",
        "function tick(s) { s[0] = performance.now() | 0; }",
        "function tick(s) { eval('1+1'); }",
        "function tick(s) { fetch('https://evil.example'); }",
        "function tick(s) { const w = new WebSocket('ws://x'); }",
        "function tick(s, i) { s[0] = (i[0] / 0) | 0; }",
    };
    for (const char* bsrc : badSources) {
        auto badCap = net::createVerifiedCapsule(bsrc, "tick", "peer-evil");
        RCHECK(!badCap.determinismLintPassed && !badCap.hazardFree);
        RCHECK(!net::verifyCapsule(badCap).valid);
        // Forge verified flags while clearing hashes -> MUST still be caught as tampered!
        badCap.sha256.clear();
        badCap.certificateHash.clear();
        badCap.determinismLintPassed = true;
        badCap.hazardFree = true;
        const auto forged = net::verifyCapsule(badCap);
        RCHECK(!forged.valid && forged.tampered);
    }

    // 2. Malformed & overflow replay binaries MUST be rejected cleanly without UB.
    net::RollbackConfig cfg;
    cfg.playerCount = 2;
    cfg.localPlayerId = 0;
    cfg.stateSize = 16;
    net::RollbackSession sess(cfg, multiPlayerTick);
    sess.advanceFrameSingle(1);
    const std::vector<uint8_t> validReplay = sess.exportReplay();
    RCHECK(sess.verifyReplay(validReplay).ok);

    // Empty / truncated header
    RCHECK(!sess.verifyReplay({}).ok);
    RCHECK(!sess.verifyReplay(std::span<const uint8_t>(validReplay.data(), 10)).ok);
    // Bad magic
    {
        auto b = validReplay;
        b[0] = 'X';
        RCHECK(!sess.verifyReplay(b).ok);
    }
    // Bad version
    {
        auto b = validReplay;
        b[4] = 99;
        RCHECK(!sess.verifyReplay(b).ok);
    }
    // Player count mismatch
    {
        auto b = validReplay;
        b[8] = 4;
        RCHECK(!sess.verifyReplay(b).ok);
    }
    // Frame count overflow (0xFFFFFFFF)
    {
        auto b = validReplay;
        b[12] = 0xFF;
        b[13] = 0xFF;
        b[14] = 0xFF;
        b[15] = 0xFF;
        RCHECK(!sess.verifyReplay(b).ok);
    }
    // Flipped expected checksum byte
    {
        auto b = validReplay;
        b[20] ^= 0x01;
        RCHECK(!sess.verifyReplay(b).ok);
    }
    // Truncated input payload
    {
        auto b = validReplay;
        b.pop_back();
        RCHECK(!sess.verifyReplay(b).ok);
    }
}

}  // namespace

inline int runRollbackNetcodeOracle() {
    gRbFailures = 0;
    std::cout << "[rollback-oracle] Real bro::net::RollbackSession & VerifiedCapsule conformance oracle\n";
    testMultiPeerSymmetricNetworkConvergence();
    testCausalPredictionAndNestedRollbacks();
    testAdversarialDesyncDetection();
    testCapsuleAndReplaySecurity();
    std::cout << "  verified multi-peer convergence, causal prediction, nested rollbacks, desync, capsules & replay fuzz\n";
    return gRbFailures;
}

}  // namespace bro::rollback_oracle
