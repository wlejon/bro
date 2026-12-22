#pragma once

// Direct Real-Code Bounded State-Space Exploration, Lockstep Trace Conformance,
// and Vulkan 3D Scene Frame-Graph Barrier & Layout Hazard Verification.
//
// Unlike abstract-only protocol models, this suite drives the REAL production
// C++ objects directly across bounded exhaustive action trees:
//   1. bro::tilecache::TileTree        (bounded DFS checking every production invariant)
//   2. bro::net::RollbackSession       (bounded out-of-order/eviction/rollback convergence
//                                       against an independent authoritative tick oracle)
//   3. bro::engine::ScrollLayerSet     (bounded pass/scroll/HiDPI/nested/dirty exploration)
//   4. bro::engine::AppPermissions     (lockstep trace conformance vs formal policy spec)
//   5. bro::webgl::WebGLRing           (lockstep trace conformance across wrap/publish/consume)
//   6. bro::scene::vk::SceneFrameGraph (deterministic barrier & VkImageLayout hazard prover
//                                       on the canonical production 3D scene pass schedule +
//                                       negative hazard fault-injection suite)

#include "dom/document.h"
#include "dom/element.h"
#include "engine/app_permissions.h"
#include "engine/grant_store.h"
#include "engine/scroll_layers.h"
#include "net/rollback_session.h"
#include "scene/vulkan/frame/scene_frame_graph_verify.h"
#include "tilecache/tile_tree.h"
#include "webgl/client/webgl_ring.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <limits>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace bro::direct_explorer {

namespace {

int gDirectFailures = 0;

#define Dcheck(cond)                                                                       \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "  FAIL [direct-explorer]: " #cond " (line " << __LINE__ << ")\n"; \
            ++gDirectFailures;                                                             \
        }                                                                                  \
    } while (0)

// ============================================================================
// 1. Direct Real-Code Bounded Explorer on Production bro::tilecache::TileTree
// ============================================================================

void verifyTileTreeProductionInvariants(const tilecache::TileTree& tree) {
    const auto& cfg = tree.config();
    Dcheck(tree.resident() <= cfg.capacity);
    Dcheck(tree.known() <= std::max<uint32_t>(cfg.capacity * 16u, 64u));

    // Ready tiles: slots unique, within [0, capacity), matching slotOf(id).
    const auto ready = tree.readyTiles();
    std::unordered_set<uint32_t> usedSlots;
    std::unordered_set<uint64_t> readyKeys;
    for (const auto& p : ready) {
        Dcheck(p.slot < cfg.capacity);
        Dcheck(usedSlots.insert(p.slot).second);
        Dcheck(readyKeys.insert(p.id.key()).second);
        Dcheck(tree.slotOf(p.id) == static_cast<int32_t>(p.slot));
        if (p.id.level > 0 && p.parentSlot >= 0) {
            Dcheck(tree.slotOf(p.id.parent()) == p.parentSlot);
        }
    }
    Dcheck(ready.size() <= tree.resident());

    // Draw set: every drawn tile must be ready, have valid slot & blend in [0, 1],
    // and NO drawn tile may be an ancestor of another drawn tile (zero overlap!).
    const auto draw = tree.drawSet();
    std::unordered_set<uint64_t> drawnKeys;
    for (const auto& dt : draw) {
        Dcheck(readyKeys.count(dt.id.key()) == 1);
        Dcheck(dt.slot < cfg.capacity);
        Dcheck(tree.slotOf(dt.id) == static_cast<int32_t>(dt.slot));
        Dcheck(dt.blend >= 0.0f && dt.blend <= 1.0f);
        Dcheck(drawnKeys.insert(dt.id.key()).second);
    }
    for (const auto& dt : draw) {
        tilecache::TileId anc = dt.id;
        while (anc.level > 0) {
            anc = anc.parent();
            Dcheck(drawnKeys.count(anc.key()) == 0);
        }
    }
}

void exploreRealTileTree() {
    std::cout << "[direct-explorer] Real bro::tilecache::TileTree bounded state-space exploration\n";
    tilecache::Config cfg;
    cfg.domain.kind = tilecache::Domain::Kind::Plane;
    cfg.domain.size = 100.0;
    cfg.domain.rootsX = 2;
    cfg.domain.rootsY = 1;
    cfg.tileSize = 16;
    cfg.capacity = 6; // 2 roots + 4 children of root 0 fill all 6 slots; switching to root 1 forces real eviction!
    cfg.maxLevel = 2;
    cfg.pixelsPerCell = 2.0;

    tilecache::View views[3];
    views[0].position = {25.0, 4.0, 25.0};   // close to root 0 ([0..100] x [0..100])
    views[0].projScale = 1200.0;
    views[1].position = {175.0, 4.0, 75.0};  // close to root 1 ([100..200] x [0..100])
    views[1].projScale = 1200.0;
    views[2].position = {100.0, 400.0, 50.0};
    views[2].projScale = 200.0;

    enum class Act : uint8_t { Select0, Select1, Select2, Take2, ReadyFirst, AbandonFirst, Refresh, RefreshRegion };
    constexpr std::array<Act, 8> kActs = {
        Act::Select0, Act::Select1, Act::Select2, Act::Take2,
        Act::ReadyFirst, Act::AbandonFirst, Act::Refresh, Act::RefreshRegion
    };

    size_t trajectories = 0;
    size_t statesChecked = 0;
    uint64_t totalEvictions = 0;

    auto replayTrace = [&](const std::vector<Act>& trace) {
        tilecache::TileTree tree(cfg);
        std::deque<tilecache::TileId> inflight;
        verifyTileTreeProductionInvariants(tree);
        ++statesChecked;
        for (Act a : trace) {
            switch (a) {
                case Act::Select0: tree.select(views[0]); break;
                case Act::Select1: tree.select(views[1]); break;
                case Act::Select2: tree.select(views[2]); break;
                case Act::Take2: {
                    auto prods = tree.takeProductions(2);
                    for (const auto& p : prods) {
                        Dcheck(p.slot < cfg.capacity);
                        if (p.id.level > 0) {
                            // Parent must already be ready or in flight from an earlier batch!
                            Dcheck(tree.slotOf(p.id.parent()) >= 0 ||
                                   std::find(inflight.begin(), inflight.end(), p.id.parent()) != inflight.end());
                        }
                        inflight.push_back(p.id);
                    }
                    break;
                }
                case Act::ReadyFirst:
                    if (!inflight.empty()) {
                        tree.markReady(inflight.front());
                        inflight.pop_front();
                    }
                    break;
                case Act::AbandonFirst:
                    if (!inflight.empty()) {
                        const tilecache::TileId ab = inflight.front();
                        tree.abandon(ab);
                        inflight.pop_front();
                        // Abandon cascades to any in-flight descendants of `ab`.
                        std::deque<tilecache::TileId> kept;
                        for (const auto& id : inflight) {
                            bool desc = false;
                            tilecache::TileId cur = id;
                            while (cur.level > ab.level) {
                                cur = cur.parent();
                                if (cur == ab) { desc = true; break; }
                            }
                            if (!desc) kept.push_back(id);
                        }
                        inflight = std::move(kept);
                    }
                    break;
                case Act::Refresh:
                    tree.refresh();
                    break;
                case Act::RefreshRegion:
                    tree.refreshRegion({15.0, 0.0, 15.0}, 30.0);
                    break;
            }
            verifyTileTreeProductionInvariants(tree);
            ++statesChecked;
        }
        // Record observed evictions, then clear() and assert full reset!
        totalEvictions += tree.stats().evicted;
        tree.clear();
        Dcheck(tree.resident() == 0);
        Dcheck(tree.drawSet().empty());
        ++trajectories;
    };

    // Seed both roots + 4 children of root 0 (filling all 6 slots), then exhaustively explore
    // all 3-step continuations (8^3 = 512 trajectories) covering view switch, eviction, ready,
    // abandon, refresh, and refreshRegion!
    std::vector<Act> trace = {
        Act::Select0, Act::Take2, Act::ReadyFirst, Act::ReadyFirst,
        Act::Take2, Act::ReadyFirst, Act::ReadyFirst, Act::Take2, Act::ReadyFirst, Act::ReadyFirst
    };
    auto dfs = [&](auto& self, int rem) -> void {
        if (rem == 0) {
            replayTrace(trace);
            return;
        }
        for (Act a : kActs) {
            trace.push_back(a);
            self(self, rem - 1);
            trace.pop_back();
        }
    };
    dfs(dfs, 3); // 8^3 = 512 distinct action trajectories directly on real TileTree!
    Dcheck(trajectories == 512);
    Dcheck(totalEvictions > 0);
    std::cout << "  verified " << trajectories << " real TileTree trajectories (" << statesChecked
              << " concrete states, " << totalEvictions << " real evictions)\n";
}

// ============================================================================
// 2. Direct Real-Code Exploration on Production bro::net::RollbackSession
// ============================================================================

void deterministicTick(std::vector<uint8_t>& stateBytes, std::span<const int32_t> inputs, uint32_t frame) {
    if (stateBytes.size() < 4) return;
    uint32_t s = 0;
    std::memcpy(&s, stateBytes.data(), 4);
    const int32_t i0 = !inputs.empty() ? inputs[0] : 0;
    const int32_t i1 = inputs.size() >= 2 ? inputs[1] : 0;
    s = (s * 1664525u + 1013904223u) ^ (static_cast<uint32_t>(i0 + 17) * 2654435761u);
    s = ((s << 9) | (s >> 23)) ^ (static_cast<uint32_t>(i1 + 31) * 2246822519u);
    s += frame * 374761393u + 1u;
    std::memcpy(stateBytes.data(), &s, 4);
}

void exploreRealRollbackSession() {
    std::cout << "[direct-explorer] Real bro::net::RollbackSession out-of-order/eviction/convergence exploration\n";
    constexpr uint32_t kTotalFrames = 6;
    const int32_t p0Truth[kTotalFrames] = {1, -2, 3, 0, 5, -1};
    const int32_t p1Truth[kTotalFrames] = {0, 4, -3, 2, 2, -6};

    // Authoritative ground truth state after each frame 1..kTotalFrames.
    std::array<uint32_t, kTotalFrames + 1> oracleState{};
    {
        std::vector<uint8_t> st(4, 0);
        uint32_t init = 0x13579BDFu;
        std::memcpy(st.data(), &init, 4);
        oracleState[0] = init;
        for (uint32_t f = 0; f < kTotalFrames; ++f) {
            int32_t ins[2] = {p0Truth[f], p1Truth[f]};
            deterministicTick(st, ins, f);
            std::memcpy(&oracleState[f + 1], st.data(), 4);
        }
    }

    // Explore all 2^5 = 32 subsets of arrival delays x 2 delivery orders (64 schedules)
    // within maxRollbackFrames = 5 (converging without eviction).
    size_t schedulesVerified = 0;
    for (uint32_t delayMask = 0; delayMask < 32; ++delayMask) {
        for (bool reverseOrder : {false, true}) {
            net::RollbackConfig rcfg;
            rcfg.playerCount = 2;
            rcfg.localPlayerId = 0;
            rcfg.maxRollbackFrames = 5;
            rcfg.stateSize = 4;

            std::vector<uint8_t> st(4, 0);
            uint32_t init = 0x13579BDFu;
            std::memcpy(st.data(), &init, 4);

            net::RollbackSession sess(rcfg, deterministicTick);
            sess.setStateBytes(st);

            std::vector<uint32_t> deferred;
            for (uint32_t f = 0; f < kTotalFrames; ++f) {
                sess.advanceFrameSingle(p0Truth[f]);
                if (f < 5 && ((delayMask >> f) & 1u) != 0) {
                    deferred.push_back(f);
                } else {
                    Dcheck(!sess.receiveRemoteInput(f, 1, p1Truth[f]).desyncDetected);
                }
                // Release deferred inputs periodically or at frame 4 (before eviction!)
                if (f == 3 || f == 4) {
                    if (reverseOrder) std::reverse(deferred.begin(), deferred.end());
                    for (uint32_t df : deferred) {
                        Dcheck(!sess.receiveRemoteInput(df, 1, p1Truth[df]).desyncDetected);
                    }
                    deferred.clear();
                }
                // After all inputs up to f are delivered, state MUST match authoritative oracle!
                if (deferred.empty()) {
                    uint32_t cur = 0;
                    std::memcpy(&cur, sess.stateBytes().data(), 4);
                    Dcheck(cur == oracleState[f + 1]);
                    Dcheck(!sess.desyncDetected());
                }
            }
            // Final state convergence & duplicate idempotence
            uint32_t finalVal = 0;
            std::memcpy(&finalVal, sess.stateBytes().data(), 4);
            Dcheck(finalVal == oracleState[kTotalFrames]);
            Dcheck(!sess.receiveRemoteInput(kTotalFrames - 1, 1, p1Truth[kTotalFrames - 1]).desyncDetected);
            uint32_t afterDup = 0;
            std::memcpy(&afterDup, sess.stateBytes().data(), 4);
            Dcheck(afterDup == finalVal);
            Dcheck(sess.verifyReplay(sess.exportReplay()).ok);
            ++schedulesVerified;
        }
    }
    Dcheck(schedulesVerified == 64);

    // Also directly verify genuine snapshot eviction with maxRollbackFrames = 4 (ring size = 8):
    // late mispredicted input for evicted frame 0 MUST flag desyncDetected without corrupting replay!
    size_t evictedDesyncs = 0;
    {
        net::RollbackConfig ecfg;
        ecfg.playerCount = 2;
        ecfg.localPlayerId = 0;
        ecfg.maxRollbackFrames = 4; // ring size = 8; advancing 10 frames evicts frame 0!
        ecfg.stateSize = 4;
        net::RollbackSession sess(ecfg, deterministicTick);
        for (uint32_t f = 0; f < 10; ++f) sess.advanceFrameSingle(p0Truth[f % kTotalFrames]);
        const auto ev = sess.receiveRemoteInput(0, 1, 99);
        Dcheck(!ev.rolledBack);
        Dcheck(ev.desyncDetected);
        Dcheck(sess.desyncDetected());
        Dcheck(sess.verifyReplay(sess.exportReplay()).ok);
        if (ev.desyncDetected) ++evictedDesyncs;
    }
    Dcheck(evictedDesyncs == 1);
    std::cout << "  verified " << schedulesVerified << " real RollbackSession out-of-order schedules (+ eviction)\n";
}

// ============================================================================
// 3. Direct Real-Code Exploration on Production bro::engine::ScrollLayerSet
// ============================================================================

void exploreRealScrollLayerSet() {
    std::cout << "[direct-explorer] Real bro::engine::ScrollLayerSet HiDPI/parity/piece/nested exploration\n";
    dom::Document doc;
    doc.parse("<html><body><div id='sc1'></div><div id='sc2'></div></body></html>");
    auto* sc1 = doc.getElementById("sc1");
    auto* sc2 = doc.getElementById("sc2");
    Dcheck(sc1 != nullptr && sc2 != nullptr);
    if (!sc1 || !sc2) return;

    const float scales[] = {1.0f, 1.5f, 2.0f};
    const float scrollDeltas[] = {0.0f, 1.0f, 2.0f, 4.0f, 0.5f, 100.0f, 600.0f};
    size_t casesChecked = 0;

    for (float scale : scales) {
        for (bool nested : {false, true}) {
            for (bool reusable : {false, true}) {
                engine::ScrollLayerSet layers(0);
                layout::ScrollLayerPlace place;
                place.contentX = 0.0f;
                place.contentY = 0.0f;
                place.scrollX = 0.0f;
                place.scrollY = 0.0f;
                place.viewX = 0.0f;
                place.viewY = 0.0f;
                place.viewW = 200.0f;
                place.viewH = 200.0f;
                place.snapScale = scale;

                dom::Element::advancePaintEpoch();
                layers.beginPass();
                auto rec = layers.beginScrollLayer(sc1, place, /*mayReuse=*/true);
                Dcheck(rec.buffer != nullptr && !rec.reuse);
                layers.endScrollLayer(sc1, reusable);
                auto piece = layers.beginScrollPiece(sc1, 0, {sc2->nodeId()}, /*mayReuse=*/true);
                Dcheck(piece.buffer != nullptr);
                layers.endScrollPiece(sc1, 0, reusable);
                if (nested) layers.setHasNestedScroller(sc1->nodeId());
                layers.endPass();
                Dcheck(layers.placed(sc1->nodeId()));
                Dcheck(layers.size() == 1);

                for (float dy : scrollDeltas) {
                    bool rasterDue = false;
                    const bool ok = layers.scrollTo(sc1, 0.0f, dy, scale, &rasterDue);
                    const float devDelta = dy * scale;
                    const bool wholeDevicePx = std::fabs(devDelta - std::round(devDelta)) < 1e-3f;
                    const bool withinMargin = dy <= engine::ScrollLayerSet::kMargin + 1e-3f;
                    const bool expectedOk = reusable && !nested && wholeDevicePx && withinMargin;
                    Dcheck(ok == expectedOk);
                    if (ok) {
                        // Odd device-pixel moves MUST set rasterDue for evenPhase parity!
                        const long long intDev = std::llround(devDelta);
                        const bool expectedOdd = (intDev & 1LL) != 0;
                        Dcheck(rasterDue == expectedOdd);
                    }
                    ++casesChecked;
                }
            }
        }
    }
    Dcheck(casesChecked == 84);
    std::cout << "  verified " << casesChecked << " real ScrollLayerSet HiDPI/parity/nested cases\n";
}

// ============================================================================
// 4. Lockstep Trace Conformance: Real AppPermissions & Real WebGLRing vs Specs
// ============================================================================

void exploreLockstepAppPermissionsAndWebGLRing() {
    std::cout << "[direct-explorer] Lockstep conformance: Real AppPermissions & Real WebGLRing vs specs\n";

    // 4A. AppPermissions lockstep conformance against a pure reference grant/FS state machine.
    //     Uses an isolated RAII temp sandbox for HOME, TMPDIR, and BRO_APP_HOME (cleaned up on
    //     exit so zero temp files leak and ~/.config/bro/grants.json is never touched). Placing
    //     appDir/appData/appDataEvil inside fakeHome makes BOTH read and write checks non-vacuous
    //     and cross-platform!
    {
        namespace fs = std::filesystem;
        struct ScopedEnv {
            std::string name;
            bool had = false;
            std::string oldVal;
            ScopedEnv(const char* k, const std::string& v) : name(k) {
                if (const char* cur = std::getenv(k)) { had = true; oldVal = cur; }
#ifdef _WIN32
                _putenv_s(k, v.c_str());
#else
                setenv(k, v.c_str(), 1);
#endif
            }
            ~ScopedEnv() {
#ifdef _WIN32
                _putenv_s(name.c_str(), had ? oldVal.c_str() : "");
#else
                if (had) setenv(name.c_str(), oldVal.c_str(), 1);
                else unsetenv(name.c_str());
#endif
            }
        };

        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path sandbox = fs::temp_directory_path() / ("bro_lockstep_perm_" + std::to_string(stamp));
        const fs::path fakeHome = sandbox / "home";
        const fs::path fakeTmp = sandbox / "tmp";
        const fs::path broHome = sandbox / "bro_home";
        const fs::path appDir = fakeHome / "apps" / "lockstep";
        const fs::path appData = fakeHome / "app_data";
        const fs::path appDataEvil = fakeHome / "app_data_evil";
        std::error_code ec;
        fs::create_directories(appDir, ec);
        fs::create_directories(appData, ec);
        fs::create_directories(appDataEvil, ec);
        fs::create_directories(fakeTmp, ec);
        fs::create_directories(broHome, ec);

        {
            ScopedEnv eHome("HOME", fakeHome.string());
            ScopedEnv eProf("USERPROFILE", fakeHome.string());
            ScopedEnv eTmp("TMPDIR", fakeTmp.string());
            ScopedEnv eTmpW("TMP", fakeTmp.string());
            ScopedEnv eTempW("TEMP", fakeTmp.string());
            ScopedEnv eBro("BRO_APP_HOME", broHome.string());

            engine::AppPermissions perms;
            engine::PermissionsSetup setup;
            setup.appDir = appDir.string();
            setup.appId = "org.bro.lockstep." + std::to_string(stamp);
            setup.appName = "Lockstep";
            setup.declared = {"net", "files"};
            setup.dirs.data = appData.string();
            setup.dirs.config = (appData / "cfg").string();
            setup.dirs.cache = (appData / "cache").string();
            setup.dirs.logDir = (appData / "logs").string();
            perms.configure(setup);

            struct RefCap { engine::GrantState st = engine::GrantState::Undecided; };
            RefCap refNet, refFiles;
            auto checkSync = [&]() {
                Dcheck(perms.state("net") == refNet.st);
                Dcheck(perms.state("files") == refFiles.st);
                Dcheck(perms.state("shell") == engine::GrantState::Denied);
                Dcheck(perms.use("net", "fetch", /*mayAsk=*/false).empty() ==
                       (refNet.st == engine::GrantState::Granted));
                Dcheck(perms.use("files", "open", /*mayAsk=*/false).empty() ==
                       (refFiles.st == engine::GrantState::Granted));
                Dcheck(!perms.use("shell", "exec", /*mayAsk=*/false).empty());
                const bool filesGranted = (refFiles.st == engine::GrantState::Granted);
                // Inside fakeHome: appData read+write allowed; appDir read allowed, write gated on `files`;
                // sibling prefix appDataEvil read+write BOTH gated on `files` (non-vacuous!).
                Dcheck(perms.checkFs((appData / "c.json").string(), /*write=*/true, /*mayAsk=*/false).empty());
                Dcheck(perms.checkFs((appDir / "index.html").string(), /*write=*/false, /*mayAsk=*/false).empty());
                Dcheck(perms.checkFs((appDir / "index.html").string(), /*write=*/true, /*mayAsk=*/false).empty() ==
                       filesGranted);
                Dcheck(perms.checkFs((appDataEvil / "pwn.txt").string(), /*write=*/false, /*mayAsk=*/false).empty() ==
                       filesGranted);
                Dcheck(perms.checkFs((appDataEvil / "pwn.txt").string(), /*write=*/true, /*mayAsk=*/false).empty() ==
                       filesGranted);
#ifdef __linux__
                Dcheck(!perms.checkFs("/proc/self/mem", /*write=*/false, /*mayAsk=*/false).empty());
                Dcheck(!perms.checkFs("/proc/self/environ", /*write=*/false, /*mayAsk=*/false).empty());
#endif
            };

            checkSync();
            perms.decide("net", true); refNet.st = engine::GrantState::Granted; checkSync();
            perms.decide("shell", true); checkSync(); // undeclared must stay Denied!
            perms.decide("files", true); refFiles.st = engine::GrantState::Granted; checkSync();
            perms.decide("net", false); refNet.st = engine::GrantState::Denied; checkSync();
            perms.installChanged("hash-v2");
            refNet.st = engine::GrantState::Undecided;
            refFiles.st = engine::GrantState::Undecided;
            checkSync();
            perms.decide("files", false); refFiles.st = engine::GrantState::Denied; checkSync();
        }
        // Clean up our sandbox AND any cached test grant-store dir under temp_directory_path().
        fs::remove_all(sandbox, ec);
        const fs::path gdir = fs::path(engine::grantStoreDir());
        const fs::path ggrand = gdir.parent_path().parent_path();
        if (ggrand.filename().string().rfind("bro_perm_model_", 0) == 0) {
            fs::remove_all(ggrand, ec);
        }
    }

    // 4B. WebGLRing lockstep conformance against an exact FIFO command-record spec
    //     across wraparounds, publish boundaries, full-hook triggers, and varying sizes.
    {
        constexpr size_t kCap = 65536; // minimum WebGLRing capacity
        webgl::WebGLRing ring(kCap);
        std::deque<std::pair<uint32_t, uint16_t>> specFifo; // (seq, words)
        size_t fullHookCalls = 0;
        size_t notifyCalls = 0;

        struct HookCtx {
            webgl::WebGLRing* ring;
            std::deque<std::pair<uint32_t, uint16_t>>* fifo;
            size_t* fullCalls;
            size_t* notifyCalls;
            size_t consumed;
        } hctx{&ring, &specFifo, &fullHookCalls, &notifyCalls, 0};

        auto drain = [](HookCtx* c) {
            c->ring->consume([&](webgl::Op op, const uint8_t* rec) {
                Dcheck(op == webgl::Op::Flush);
                Dcheck(!c->fifo->empty());
                if (!c->fifo->empty()) {
                    const auto [expSeq, expWords] = c->fifo->front();
                    c->fifo->pop_front();
                    uint32_t gotSeq = 0;
                    std::memcpy(&gotSeq, rec + sizeof(webgl::CmdHeader), sizeof(uint32_t));
                    Dcheck(gotSeq == expSeq);
                    const auto* hdr = reinterpret_cast<const webgl::CmdHeader*>(rec);
                    Dcheck(hdr->words == expWords);
                }
                ++c->consumed;
            });
        };

        ring.setHooks(
            [](void* owner, uint64_t) {
                auto* c = static_cast<HookCtx*>(owner);
                ++(*c->fullCalls);
                c->ring->consume([&](webgl::Op op, const uint8_t* rec) {
                    Dcheck(op == webgl::Op::Flush);
                    Dcheck(!c->fifo->empty());
                    if (!c->fifo->empty()) {
                        const auto [expSeq, expWords] = c->fifo->front();
                        c->fifo->pop_front();
                        uint32_t gotSeq = 0;
                        std::memcpy(&gotSeq, rec + sizeof(webgl::CmdHeader), sizeof(uint32_t));
                        Dcheck(gotSeq == expSeq);
                        const auto* hdr = reinterpret_cast<const webgl::CmdHeader*>(rec);
                        Dcheck(hdr->words == expWords);
                    }
                    ++c->consumed;
                });
            },
            [](void* owner) { ++(*static_cast<HookCtx*>(owner)->notifyCalls); },
            &hctx);

        // Push 600 variable-sized records (totalling > 3x ring capacity) with
        // periodic publishes and deferred drains so the ring genuinely fills,
        // invokes the full-hook multiple times, and wraps cleanly!
        const uint32_t sizes[] = {16, 24, 64, 128, 512, 1024};
        for (uint32_t seq = 0; seq < 600; ++seq) {
            const uint32_t recSize = sizes[seq % 6];
            const uint16_t words = static_cast<uint16_t>(recSize / 8);
            uint8_t* p = ring.reserve(recSize);
            Dcheck(p != nullptr);
            auto* hdr = reinterpret_cast<webgl::CmdHeader*>(p);
            hdr->op = static_cast<uint16_t>(webgl::Op::Flush);
            hdr->words = words;
            std::memcpy(p + sizeof(webgl::CmdHeader), &seq, sizeof(uint32_t));
            specFifo.push_back({seq, words});

            if (seq % 17 == 0) ring.publish();
            if (seq % 250 == 249) {
                ring.publish();
                drain(&hctx);
            }
        }
        ring.publish();
        drain(&hctx);
        Dcheck(specFifo.empty());
        Dcheck(hctx.consumed == 600);
        Dcheck(!ring.pending());
        Dcheck(!ring.hasPublished());
        Dcheck(fullHookCalls > 0);
        Dcheck(notifyCalls > 0);
        std::cout << "  verified 600 lockstep WebGLRing records (" << fullHookCalls
                  << " full-hook wraps, " << notifyCalls << " publishes)\n";
    }
}

// ============================================================================
// 5. Vulkan 3D Scene Frame-Graph Barrier & Image-Layout Hazard Verifier
// ============================================================================

scene::vk::SceneVkImage makeDummyVkImage(uint64_t id, VkImageLayout initLayout = VK_IMAGE_LAYOUT_UNDEFINED) {
    scene::vk::SceneVkImage img{};
    img.image = reinterpret_cast<VkImage>(id);
    img.view = reinterpret_cast<VkImageView>(id);
    img.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    img.width = 1280;
    img.height = 720;
    img.currentLayout = initLayout;
    return img;
}

void exploreVulkanSceneFrameGraphVerifier() {
    std::cout << "[direct-explorer] Vulkan 3D SceneFrameGraph barrier & VkImageLayout hazard verifier\n";
    using namespace scene::vk;

    // Build canonical production 3D scene pass schedule mirroring SceneVkBridge
    // (shadows -> opaque G-buffer -> depth snapshot -> decal -> SSAO -> RT-GI ->
    //  RT-reflections -> deferred light -> bounce -> volume -> color snapshot ->
    //  SSR -> translucent -> DoF -> temporal -> PostFx -> Overlay -> TiltShift -> FXAA).
    auto runCanonicalSchedule = [&](bool msaa, bool asyncCompute, bool emitSameLayoutBarriers) {
        SceneVkImage hdr = makeDummyVkImage(1);
        SceneVkImage hdrMsaa = makeDummyVkImage(2);
        SceneVkImage depth = makeDummyVkImage(3);
        SceneVkImage depthMsaa = makeDummyVkImage(4);
        SceneVkImage gb[4] = {makeDummyVkImage(5), makeDummyVkImage(6), makeDummyVkImage(7), makeDummyVkImage(8)};
        SceneVkImage gbMsaa[4] = {makeDummyVkImage(9), makeDummyVkImage(10), makeDummyVkImage(11), makeDummyVkImage(12)};
        SceneVkImage depthSnap = makeDummyVkImage(13);
        SceneVkImage colorSnap = makeDummyVkImage(14);
        SceneVkImage shadowPool = makeDummyVkImage(15, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        SceneVkImage ssaoTex = makeDummyVkImage(16);
        SceneVkImage rtGiTex = makeDummyVkImage(17);
        SceneVkImage rtReflTex = makeDummyVkImage(18);
        SceneVkImage temporalOut = makeDummyVkImage(19);
        SceneVkImage ldr = makeDummyVkImage(20);
        SceneVkImage ldrScratch = makeDummyVkImage(21);

        FrameGraphVerifyConfig cfg;
        cfg.msaa = msaa;
        cfg.asyncComputeActive = asyncCompute;
        cfg.emitSameLayoutBarriers = emitSameLayoutBarriers;
        cfg.hdr = &hdr;
        cfg.hdrMsaa = msaa ? &hdrMsaa : nullptr;
        cfg.depth = &depth;
        cfg.depthMsaa = msaa ? &depthMsaa : nullptr;
        for (int i = 0; i < 4; ++i) {
            cfg.gbuffer.push_back(&gb[i]);
            if (msaa) cfg.gbufferMsaa.push_back(&gbMsaa[i]);
        }
        cfg.externallyInitialized.insert(&shadowPool);

        std::vector<FrameGraphPassPlan> plan;
        auto addPass = [&](std::string name, auto&& declareFn, bool consumesCompute = false) {
            FrameGraphPassPlan p;
            p.name = std::move(name);
            p.consumesComputeOutput = consumesCompute;
            declareFn(p.io);
            plan.push_back(std::move(p));
        };

        addPass("shadow", [&](PassIO& io) { io.depthTarget(shadowPool); });
        addPass("opaque_gbuffer", [&](PassIO& io) {
            io.hdr(HdrScope{/*.gbuffer=*/true, /*.readOnlyDepth=*/false});
            if (asyncCompute) io.readsCompute();
        }, /*consumesCompute=*/asyncCompute);
        addPass("depth_snapshot", [&](PassIO& io) {
            io.transferSrc(depth);
            io.transferDst(depthSnap);
        });
        addPass("decal", [&](PassIO& io) {
            io.hdr(HdrScope{/*.gbuffer=*/true, /*.readOnlyDepth=*/true});
            io.sample(depthSnap);
        });
        addPass("ssao", [&](PassIO& io) {
            io.sample(depthSnap);
            io.sample(gb[2]);
            io.colorTarget(ssaoTex);
        });
        addPass("rt_gi", [&](PassIO& io) {
            io.sample(gb[2]);
            io.sample(depthSnap);
            io.storage(rtGiTex);
        });
        addPass("rt_reflections", [&](PassIO& io) {
            io.sample(gb[0]);
            io.sample(gb[2]);
            io.sample(depthSnap);
            io.sample(rtGiTex);
            io.storage(rtReflTex);
        });
        addPass("deferred_light", [&](PassIO& io) {
            io.sample(gb[0]);
            io.sample(gb[1]);
            io.sample(gb[2]);
            io.sample(gb[3]);
            io.sample(depthSnap);
            io.sample(shadowPool);
            io.sample(ssaoTex);
            io.sample(rtGiTex);
            io.sample(rtReflTex);
            io.hdr(HdrScope{/*.gbuffer=*/false, /*.readOnlyDepth=*/false});
        });
        addPass("color_snapshot", [&](PassIO& io) {
            io.transferSrc(hdr);
            io.transferDst(colorSnap);
        });
        addPass("ssr", [&](PassIO& io) {
            io.sample(colorSnap);
            io.sample(depthSnap);
            io.sample(gb[2]);
            io.sample(gb[3]);
            io.hdr();
        });
        addPass("translucent", [&](PassIO& io) {
            io.sample(colorSnap);
            io.sample(depthSnap);
            io.hdr(HdrScope{/*.gbuffer=*/false, /*.readOnlyDepth=*/true});
        });
        addPass("temporal", [&](PassIO& io) {
            io.sample(hdr);
            io.sample(depthSnap);
            io.storage(temporalOut);
        });
        // Real production seam: PostFx writes `ldrScratch` as ColorTarget, then
        // PassOverlay immediately draws onto the SAME `ldrScratch` as ColorTarget!
        addPass("postfx", [&](PassIO& io) {
            io.sample(temporalOut);
            io.colorTarget(ldrScratch);
        });
        addPass("overlay", [&](PassIO& io) {
            io.colorTarget(ldrScratch);
            io.sample(depthSnap);
            io.sample(shadowPool);
        });
        addPass("fxaa", [&](PassIO& io) {
            io.sample(ldrScratch);
            io.colorTarget(ldr);
        });

        return verifySceneFrameGraphPlan(plan, cfg);
    };

    // 1. Clean production 3D scene schedules (1x & 4x MSAA, with & without async compute) MUST pass!
    for (bool msaa : {false, true}) {
        for (bool asyncComp : {false, true}) {
            auto r = runCanonicalSchedule(msaa, asyncComp, /*emitSameLayoutBarriers=*/true);
            Dcheck(r.ok);
            Dcheck(r.hazards.empty());
            Dcheck(r.passesVerified == 15);
            Dcheck(r.sameLayoutBarriers >= 1); // PostFx -> Overlay barrier emitted!
            Dcheck(r.layoutTransitions > 10);
        }
    }

    // 2. Fault-injection: disabling same-layout barriers MUST catch the real PostFx -> Overlay hazard!
    {
        auto r = runCanonicalSchedule(false, false, /*emitSameLayoutBarriers=*/false);
        Dcheck(!r.ok);
        Dcheck(!r.hazards.empty());
        Dcheck(r.hazards[0].kind == FrameGraphHazardKind::MissingSameLayoutBarrier);
        Dcheck(r.hazards[0].passName == "overlay");
    }

    // 3. Negative hazard 2: Storage -> Storage without same-layout barrier
    {
        SceneVkImage img = makeDummyVkImage(101);
        FrameGraphVerifyConfig cfg;
        cfg.emitSameLayoutBarriers = false;
        std::vector<FrameGraphPassPlan> plan(2);
        plan[0].name = "compute_write";
        plan[0].io.storage(img);
        plan[1].name = "compute_read_write";
        plan[1].io.storage(img);
        auto r = verifySceneFrameGraphPlan(plan, cfg);
        Dcheck(!r.ok);
        Dcheck(!r.hazards.empty() && r.hazards[0].kind == FrameGraphHazardKind::MissingSameLayoutBarrier);
    }

    // 4. Negative hazard 3: Uninitialized Sampled read from UNDEFINED image
    {
        SceneVkImage uninit = makeDummyVkImage(102, VK_IMAGE_LAYOUT_UNDEFINED);
        FrameGraphVerifyConfig cfg;
        std::vector<FrameGraphPassPlan> plan(1);
        plan[0].name = "bad_reader";
        plan[0].io.sample(uninit);
        auto r = verifySceneFrameGraphPlan(plan, cfg);
        Dcheck(!r.ok);
        Dcheck(!r.hazards.empty() && r.hazards[0].kind == FrameGraphHazardKind::UninitializedRead);
    }

    // 5. Negative hazard 4: Intra-pass conflicting access (Sampled + ColorTarget on same image)
    {
        SceneVkImage img = makeDummyVkImage(103, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        FrameGraphVerifyConfig cfg;
        std::vector<FrameGraphPassPlan> plan(1);
        plan[0].name = "conflict_pass";
        plan[0].io.sample(img);
        plan[0].io.colorTarget(img);
        auto r = verifySceneFrameGraphPlan(plan, cfg);
        Dcheck(!r.ok);
        Dcheck(!r.hazards.empty() && r.hazards[0].kind == FrameGraphHazardKind::IntraPassConflict);
    }

    // 6. Negative hazard 5: HdrScope feedback loop (sampling HDR while drawing into HDR scope)
    {
        SceneVkImage hdr = makeDummyVkImage(104, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        SceneVkImage depth = makeDummyVkImage(105, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
        FrameGraphVerifyConfig cfg;
        cfg.hdr = &hdr;
        cfg.depth = &depth;
        std::vector<FrameGraphPassPlan> plan(1);
        plan[0].name = "feedback_pass";
        plan[0].io.sample(hdr);
        plan[0].io.hdr();
        auto r = verifySceneFrameGraphPlan(plan, cfg);
        Dcheck(!r.ok);
        Dcheck(!r.hazards.empty() && r.hazards[0].kind == FrameGraphHazardKind::HdrScopeFeedback);
    }

    // 7. Negative hazard 6: Async-compute consumer forgetting io.readsCompute()
    {
        FrameGraphVerifyConfig cfg;
        cfg.asyncComputeActive = true;
        std::vector<FrameGraphPassPlan> plan(1);
        plan[0].name = "missing_join_pass";
        plan[0].consumesComputeOutput = true;
        auto r = verifySceneFrameGraphPlan(plan, cfg);
        Dcheck(!r.ok);
        Dcheck(!r.hazards.empty() && r.hazards[0].kind == FrameGraphHazardKind::AsyncComputeHazard);
    }

    // 8. Negative hazard 7 (C2): Non-HDR pass writes `hdr` via ColorTarget, then next pass opens
    //    HdrScope on `hdr` with same-layout barriers disabled -> MUST catch MissingSameLayoutBarrier
    //    (and MUST pass cleanly with emitSameLayoutBarriers = true)!
    {
        SceneVkImage hdr = makeDummyVkImage(106);
        SceneVkImage depth = makeDummyVkImage(107);
        FrameGraphVerifyConfig cfg;
        cfg.hdr = &hdr;
        cfg.depth = &depth;
        std::vector<FrameGraphPassPlan> plan(2);
        plan[0].name = "custom_hdr_write";
        plan[0].io.colorTarget(hdr);
        plan[1].name = "hdr_scope_consumer";
        plan[1].io.hdr();

        cfg.emitSameLayoutBarriers = false;
        auto rFail = verifySceneFrameGraphPlan(plan, cfg);
        Dcheck(!rFail.ok);
        Dcheck(!rFail.hazards.empty() && rFail.hazards[0].kind == FrameGraphHazardKind::MissingSameLayoutBarrier);

        cfg.emitSameLayoutBarriers = true;
        auto rOk = verifySceneFrameGraphPlan(plan, cfg);
        Dcheck(rOk.ok);
        Dcheck(rOk.sameLayoutBarriers == 1);
    }

    // 9. Negative hazard 8 (H1): Pass declares io.sample(depth) + io.hdr({.readOnlyDepth = true})
    //    -> SHADER_READ_ONLY_OPTIMAL conflicts with DEPTH_READ_ONLY_OPTIMAL!
    {
        SceneVkImage hdr = makeDummyVkImage(108, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        SceneVkImage depth = makeDummyVkImage(109, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
        FrameGraphVerifyConfig cfg;
        cfg.hdr = &hdr;
        cfg.depth = &depth;
        std::vector<FrameGraphPassPlan> plan(1);
        plan[0].name = "bad_ro_depth_sample";
        plan[0].io.sample(depth);
        plan[0].io.hdr(HdrScope{/*.gbuffer=*/false, /*.readOnlyDepth=*/true});
        auto r = verifySceneFrameGraphPlan(plan, cfg);
        Dcheck(!r.ok);
        Dcheck(!r.hazards.empty() && r.hazards[0].kind == FrameGraphHazardKind::LayoutMismatch);
    }

    // 10. Positive C1 regression: two consecutive io.hdr() passes sharing io.storage(aux)
    //     MUST close the HDR scope before emitting the Storage->Storage barrier (zero BarrierInsideRenderPass)!
    {
        SceneVkImage hdr = makeDummyVkImage(110);
        SceneVkImage depth = makeDummyVkImage(111);
        SceneVkImage aux = makeDummyVkImage(112);
        FrameGraphVerifyConfig cfg;
        cfg.hdr = &hdr;
        cfg.depth = &depth;
        std::vector<FrameGraphPassPlan> plan(2);
        plan[0].name = "hdr_storage_1";
        plan[0].io.hdr();
        plan[0].io.storage(aux);
        plan[1].name = "hdr_storage_2";
        plan[1].io.hdr();
        plan[1].io.storage(aux);
        auto r = verifySceneFrameGraphPlan(plan, cfg);
        Dcheck(r.ok);
        Dcheck(r.scopeCloses == 2); // closed between passes before the storage barrier!
        Dcheck(r.sameLayoutBarriers == 1);
    }

    std::cout << "  verified canonical 3D scene graph (1x/4x MSAA, sync/async) + 9 hazard/scope regression checks\n";
}

}  // namespace

inline int runDirectRealCodeAndSceneGraphTests() {
    gDirectFailures = 0;
    exploreRealTileTree();
    exploreRealRollbackSession();
    exploreRealScrollLayerSet();
    exploreLockstepAppPermissionsAndWebGLRing();
    exploreVulkanSceneFrameGraphVerifier();
    return gDirectFailures;
}

}  // namespace bro::direct_explorer
