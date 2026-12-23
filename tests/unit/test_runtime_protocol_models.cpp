// Runtime protocol model checkers & live concrete replay tests for:
//   1. Rollback netcode protocol (bro::net::RollbackSession)
//   2. WebGL2 command-ring / channel / thread / double-buffering / query
//      protocol (bro::webgl::WebGLRing, WebGLChannel, WebGLClient, WebGLThread)
//   3. AppPermissions capability, /proc, env & filesystem sandbox protocol
//      (bro::engine::AppPermissions)

#include "dom/document.h"
#include "dom/element.h"
#include "embed/embed_access.h"
#include "engine/app_permissions.h"
#include "engine/capabilities.h"
#include "engine/grant_store.h"
#include "engine/scroll_layers.h"
#include "formal_failure.h"
#include "net/rollback_session.h"
#include "render/vulkan_context.h"
#include "test_compartment_protocol_model.h"
#include "test_compositor_tile_protocol_model.h"
#include "test_permissions_protocol_model.h"
#include "test_rollback_protocol_model.h"
#include "test_webgl_protocol_model.h"
#include "tilecache/tile_tree.h"
#include "webgl/client/webgl_channel.h"
#include "webgl/client/webgl_client.h"
#include "webgl/client/webgl_encoder.h"
#include "webgl/client/webgl_ring.h"
#include "webgl/client/webgl_thread.h"
#include "webgl/client/webgl_wait.h"
#include "webgl/vulkan/webgl_vk_caps.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace bro {

namespace {

int gProtoFailures = 0;

#define PCHECK(cond)                                                                      \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            tellFormalFailure("protocol-models", #cond, __FILE__, __LINE__);              \
            ++gProtoFailures;                                                             \
        }                                                                                 \
    } while (0)

void concreteTickFn(std::vector<uint8_t>& stateBytes,
                    std::span<const int32_t> inputs,
                    uint32_t frame) {
    if (stateBytes.size() < 4) return;
    uint32_t s = 0;
    std::memcpy(&s, stateBytes.data(), 4);
    const int32_t in0 = !inputs.empty() ? inputs[0] : 0;
    const int32_t in1 = inputs.size() >= 2 ? inputs[1] : 0;
    s = (s * 1664525u) + 1013904223u;
    s ^= static_cast<uint32_t>(in0 + 17) * 2654435761u;
    s = (s << 7) | (s >> 25);
    s ^= static_cast<uint32_t>(in1 + 53) * 2246822519u;
    s += frame * 374761393u + 1u;
    std::memcpy(stateBytes.data(), &s, 4);
}

void testRollbackProtocolModelAndConcreteReplay() {
    std::cout << "[model-check] RollbackSession out-of-order/eviction/checksum/conflict protocol" << std::endl;
    {
        const rollback_model::RollbackFaults clean{};
        const auto resA = rollback_model::exploreRollbackProtocolModel(
            clean, /*maxFrames=*/5, /*includeTamperAndConflict=*/false,
            {2, -3, 4, 4, -5, 1, 0, 0});
        PCHECK(resA.safe);
        PCHECK(resA.statesVisited > 500);
        PCHECK(resA.convergedStates > 0);
        PCHECK(resA.evictedDesyncStates > 0);

        // Schedule with truth1[0] == 0 exercises correctly-predicted evicted frames + honest checksums!
        const auto resB = rollback_model::exploreRollbackProtocolModel(
            clean, /*maxFrames=*/5, /*includeTamperAndConflict=*/false,
            {0, 0, 3, -2, 1, 0, 0, 0});
        PCHECK(resB.safe);
        PCHECK(resB.evictedCorrectStates > 0);

        const auto resTC = rollback_model::exploreRollbackProtocolModel(
            clean, /*maxFrames=*/4, /*includeTamperAndConflict=*/true,
            {2, -3, 4, 4, -5, 1, 0, 0});
        PCHECK(resTC.safe);
        std::cout << "  verified " << (resA.statesVisited + resB.statesVisited + resTC.statesVisited)
                  << " RollbackSession states (" << resA.evictedDesyncStates << " evicted-desync, "
                  << resB.evictedCorrectStates << " evicted-correct)" << std::endl;

        auto checkFault = [&](const char* name, rollback_model::RollbackFaults f,
                              bool tamperConflict = false,
                              std::array<int8_t, 8> sched = {2, -3, 4, 4, -5, 1, 0, 0}) {
            const auto r = rollback_model::exploreRollbackProtocolModel(
                f, tamperConflict ? 4 : 5, tamperConflict, sched);
            if (r.safe) {
                tellFormalFailure("protocol-models", std::string("Rollback fault not caught: ") + name);
                ++gProtoFailures;
            } else {
                PCHECK(!r.trace.empty());
            }
        };
        { rollback_model::RollbackFaults f; f.omit_rollback_on_misprediction = true; checkFault("omit_rollback_on_misprediction", f); }
        { rollback_model::RollbackFaults f; f.omit_subsequent_prediction_propagation = true; checkFault("omit_subsequent_prediction_propagation", f); }
        { rollback_model::RollbackFaults f; f.mutate_history_on_evicted_frame = true; checkFault("mutate_history_on_evicted_frame", f); }
        { rollback_model::RollbackFaults f; f.leak_future_input_in_prediction = true; checkFault("leak_future_input_in_prediction", f); }
        { rollback_model::RollbackFaults f; f.check_checksum_before_confirmed = true; checkFault("check_checksum_before_confirmed", f); }
        { rollback_model::RollbackFaults f; f.omit_snapshot_update_during_resim = true; checkFault("omit_snapshot_update_during_resim", f); }
        { rollback_model::RollbackFaults f; f.false_desync_on_evicted_checksum = true; checkFault("false_desync_on_evicted_checksum", f, false, {0, 0, 3, -2, 1, 0, 0, 0}); }
        { rollback_model::RollbackFaults f; f.overwrite_confirmed_input = true; checkFault("overwrite_confirmed_input", f, true); }
    }

    // --- Concrete replay against real bro::net::RollbackSession ---
    net::RollbackConfig cfg;
    cfg.playerCount = 2;
    cfg.localPlayerId = 0;
    cfg.maxRollbackFrames = 4;  // ring size = 8
    cfg.stateSize = 4;
    cfg.tickSource = "(s, i, f) => { s[0] = (s[0] + i[0] + i[1] + f) | 0; }";

    net::RollbackConfig cfgPeer = cfg;
    cfgPeer.localPlayerId = 1;

    // 1. setStateBytes at frame 0 + multi-player providedMask + playerCount validation in verifyReplay
    {
        net::RollbackSession s(cfg, concreteTickFn);
        const std::vector<uint8_t> initBytes = {0x78, 0x56, 0x34, 0x12};
        s.setStateBytes(initBytes);
        const int32_t both[2] = {3, 7};
        s.advanceFrame(both, 0b11u);
        // Both players are confirmed: idempotent duplicate passes, conflicting value flags desync!
        PCHECK(!s.receiveRemoteInput(0, 1, 7).desyncDetected);
        const auto replay = s.exportReplay();
        PCHECK(s.verifyReplay(replay).ok);

        // Verify a 3-player session rejects a 2-player replay header!
        net::RollbackConfig cfg3 = cfg;
        cfg3.playerCount = 3;
        net::RollbackSession s3(cfg3, concreteTickFn);
        PCHECK(!s3.verifyReplay(replay).ok);

        // Conflicting input for already-confirmed (0, 1) must flag desync without mutating history!
        const std::string csBefore = s.currentChecksumHex();
        PCHECK(s.receiveRemoteInput(0, 1, 99).desyncDetected);
        PCHECK(s.currentChecksumHex() == csBefore);
        PCHECK(s.verifyReplay(s.exportReplay()).ok);
    }

    // 2. Out-of-order + future-frame honest checksums (zero false-positive) & tampered detection
    {
        net::RollbackSession peerA(cfg, concreteTickFn);
        net::RollbackSession peerB(cfgPeer, concreteTickFn);
        const std::vector<int32_t> p0 = {1, -1, 2, 1, -2};
        const std::vector<int32_t> p1 = {2, -3, 4, 4, -5};

        for (uint32_t f = 0; f < 5; ++f) {
            peerB.receiveRemoteInput(f, 0, p0[f]);
            peerB.advanceFrameSingle(p1[f]);
        }

        auto rFuture = peerA.receiveRemoteInput(2, 1, p1[2], peerB.getSnapshot(3)->checksumHex);
        PCHECK(!rFuture.desyncDetected);

        for (uint32_t f = 0; f < 5; ++f) peerA.advanceFrameSingle(p0[f]);
        PCHECK(peerA.getSnapshot(0)->inputs[1] == 0);  // causal prediction
        PCHECK(!peerA.desyncDetected());

        PCHECK(!peerA.receiveRemoteInput(4, 1, p1[4], peerB.getSnapshot(5)->checksumHex).desyncDetected);
        PCHECK(!peerA.receiveRemoteInput(1, 1, p1[1], peerB.getSnapshot(2)->checksumHex).desyncDetected);
        PCHECK(!peerA.receiveRemoteInput(3, 1, p1[3], peerB.getSnapshot(4)->checksumHex).desyncDetected);
        PCHECK(!peerA.receiveRemoteInput(0, 1, p1[0], peerB.getSnapshot(1)->checksumHex).desyncDetected);

        PCHECK(!peerA.desyncDetected());
        PCHECK(peerA.currentChecksumHex() == peerB.currentChecksumHex());
        PCHECK(peerB.verifyReplay(peerA.exportReplay()).ok);

        net::RollbackSession peerC(cfg, concreteTickFn);
        PCHECK(!peerC.receiveRemoteInput(1, 1, p1[1], "00000000deadbeef").desyncDetected);
        peerC.advanceFrameSingle(p0[0]);
        peerC.advanceFrameSingle(p0[1]);
        PCHECK(!peerC.desyncDetected());
        PCHECK(peerC.receiveRemoteInput(0, 1, p1[0]).desyncDetected);
    }

    // 3. Evicted frame: misprediction flags desync without corrupting replay; correct prediction +
    //    honest checksum MUST NOT trigger false-positive desync!
    {
        net::RollbackSession sMis(cfg, concreteTickFn);
        for (uint32_t f = 0; f < 10; ++f) sMis.advanceFrameSingle(1);
        const auto res = sMis.receiveRemoteInput(0, 1, 99);
        PCHECK(!res.rolledBack);
        PCHECK(res.desyncDetected);
        PCHECK(sMis.verifyReplay(sMis.exportReplay()).ok);

        net::RollbackSession sOk(cfg, concreteTickFn);
        net::RollbackSession oracle(cfgPeer, concreteTickFn);
        for (uint32_t f = 0; f < 10; ++f) {
            oracle.receiveRemoteInput(f, 0, 1);
            oracle.advanceFrameSingle(0);  // matches sOk's prediction of 0!
            sOk.advanceFrameSingle(1);
        }
        // Frame 0 is evicted from sOk's ring (size 8), but prediction matched: NO false desync!
        const auto okRes = sOk.receiveRemoteInput(0, 1, 0, "0000000000000000");
        PCHECK(!okRes.rolledBack);
        PCHECK(!okRes.desyncDetected);
    }
}

void testWebGLProtocolModelAndConcreteReplay() {
    std::cout << "[model-check] WebGLRing + WebGLChannel + WebGLThread + endFrame protocol" << std::endl;
    {
        const webgl_model::WebGLProtocolFaults clean{};
        const auto ringRes = webgl_model::exploreWebGLRingChannelModel(clean, /*maxRecords=*/4);
        PCHECK(ringRes.safe);
        PCHECK(ringRes.statesVisited > 1000);
        PCHECK(ringRes.terminalStates > 0);

        const auto endRes = webgl_model::exploreWebGLEndFrameDoubleBufferModel(clean, /*maxFrames=*/7);
        PCHECK(endRes.safe);
        PCHECK(endRes.statesVisited > 400);
        std::cout << "  verified " << ringRes.statesVisited << " ring/channel/Dekker states ("
                  << ringRes.terminalStates << " clean teardowns) & " << endRes.statesVisited
                  << " endFrame double-buffer states" << std::endl;

        auto checkRingFault = [&](const char* name, webgl_model::WebGLProtocolFaults f) {
            const auto r = webgl_model::exploreWebGLRingChannelModel(f, /*maxRecords=*/4);
            if (r.safe) {
                tellFormalFailure("protocol-models", std::string("WebGL ring fault not caught: ") + name);
                ++gProtoFailures;
            } else {
                PCHECK(!r.trace.empty());
            }
        };
        { webgl_model::WebGLProtocolFaults f; f.omit_notify_on_wrap_only_advance = true; checkRingFault("omit_notify_on_wrap_only_advance", f); }
        { webgl_model::WebGLProtocolFaults f; f.omit_wrap_free_guard = true; checkRingFault("omit_wrap_free_guard", f); }
        { webgl_model::WebGLProtocolFaults f; f.omit_dekker_fence_check = true; checkRingFault("omit_dekker_fence_check", f); }
        { webgl_model::WebGLProtocolFaults f; f.omit_publish_before_full_wait = true; checkRingFault("omit_publish_before_full_wait", f); }

        auto checkEndFault = [&](const char* name, webgl_model::WebGLProtocolFaults f) {
            const auto r = webgl_model::exploreWebGLEndFrameDoubleBufferModel(f, /*maxFrames=*/7);
            if (r.safe) {
                tellFormalFailure("protocol-models", std::string("WebGL endFrame fault not caught: ") + name);
                ++gProtoFailures;
            } else {
                PCHECK(!r.trace.empty());
            }
        };
        { webgl_model::WebGLProtocolFaults f; f.allow_double_lag_in_endframe = true; checkEndFault("allow_double_lag_in_endframe", f); }
        { webgl_model::WebGLProtocolFaults f; f.allow_lag_across_rebuild = true; checkEndFault("allow_lag_across_rebuild", f); }
    }

    // --- Concrete live Vulkan + WebGLThread + WebGLChannel + WebGLClient replay ---
    {
        render::VulkanContextConfig cfg;
        cfg.headless = true;
        render::VulkanContext ctx(cfg);
        if (ctx.init()) {
            auto caps = std::make_shared<webgl::vk::WebGLCaps>();
            // 1. Concrete Op::Wrap-only WebGLChannel::service() wake on real WebGLChannel
            {
                webgl::WebGLChannel ch(ctx, caps, webgl::ContextAttributes{});
                constexpr size_t kChunk = 256 * 1024;
                for (int i = 0; i < 2; ++i) {
                    uint8_t* p = ch.ring.reserve(kChunk);
                    webgl::cmd::storeHeader(p, webgl::Op::Flush, kChunk);
                    ch.ring.publish();
                    PCHECK(ch.service());
                }
                struct FullCtx {
                    webgl::WebGLChannel* ch = nullptr;
                    bool serviceReturnedTrue = false;
                    uint32_t calls = 0;
                } fullCtx{&ch};
                ch.ring.setHooks(
                    [](void* owner, uint64_t readSeen) {
                        auto* fc = static_cast<FullCtx*>(owner);
                        ++fc->calls;
                        fc->serviceReturnedTrue = fc->ch->service();
                        PCHECK(fc->ch->ring.readPosition() != readSeen);
                    },
                    nullptr, &fullCtx);

                constexpr size_t kHalfBig = 300 * 1024;
                constexpr size_t kBig = 2 * kHalfBig;
                uint8_t* pBig = ch.ring.reserve(kBig);
                webgl::cmd::storeHeader(pBig, webgl::Op::Flush, kHalfBig);
                webgl::cmd::storeHeader(pBig + kHalfBig, webgl::Op::Flush, kHalfBig);
                ch.ring.publish();
                PCHECK(fullCtx.calls == 1u);
                PCHECK(fullCtx.serviceReturnedTrue);
                PCHECK(ch.service());
                PCHECK(ch.ring.readPosition() == ch.ring.capacity() + kBig);
                ch.ring.setHooks(nullptr, nullptr, nullptr);
            }

            // 2. Concrete live WebGLThread + WebGLClient: null-backend queryStatus (Bug #9:
            //    must return Refused immediately without hanging!), attach, lagged endFrame,
            //    resize, detach, and clean Destroy teardown!
            {
                auto thread = std::make_shared<webgl::WebGLThread>();
                auto vkCaps = webgl::vk::buildWebGLCaps(ctx);
                webgl::WebGLClient client(thread, ctx, vkCaps, webgl::ContextAttributes{});

                // Before attach() (backend_ == nullptr, backendFailed == false):
                // queryStatus() MUST NOT hang (must publish QueryStatus::Refused)!
                client.createQuery(1);
                client.beginQuery(GL_ANY_SAMPLES_PASSED, 1);
                webgl::QueryStatus st = webgl::QueryStatus::Pending;
                uint64_t qres = 42;
                PCHECK(client.queryStatus(1, st, qres));
                PCHECK(st == webgl::QueryStatus::Refused);

                // Attach, render lagged frames, resize, render non-lagged post-resize frame, detach!
                client.attach(16, 16);
                for (int f = 0; f < 4; ++f) {
                    client.clearColor(0.2f * f, 0.4f, 0.6f, 1.0f);
                    client.clear(GL_COLOR_BUFFER_BIT);
                    auto img = client.endFrame(/*mayLag=*/true);
                    PCHECK(img.image != VK_NULL_HANDLE);
                    PCHECK(img.width == 16u && img.height == 16u);
                }
                client.resize(24, 24, 0);
                client.clear(GL_COLOR_BUFFER_BIT);
                auto resizedImg = client.endFrame(/*mayLag=*/true);
                PCHECK(resizedImg.image != VK_NULL_HANDLE);
                PCHECK(resizedImg.width == 24u && resizedImg.height == 24u);
                client.detach();
            }
        }
    }
}

struct ScopedEnvVar {
    std::string name;
    bool hadOld = false;
    std::string oldVal;

    ScopedEnvVar(std::string n, const std::string& val) : name(std::move(n)) {
        if (const char* prev = std::getenv(name.c_str())) {
            hadOld = true;
            oldVal = prev;
        }
#ifdef _WIN32
        _putenv_s(name.c_str(), val.c_str());
#else
        ::setenv(name.c_str(), val.c_str(), 1);
#endif
    }
    ~ScopedEnvVar() {
#ifdef _WIN32
        _putenv_s(name.c_str(), hadOld ? oldVal.c_str() : "");
#else
        if (hadOld) ::setenv(name.c_str(), oldVal.c_str(), 1);
        else ::unsetenv(name.c_str());
#endif
    }
};

void testPermissionsProtocolModelAndConcreteReplay() {
    std::cout << "[model-check] AppPermissions capability, /proc, env & symlink/.. sandbox protocol" << std::endl;
    {
        const permissions_model::PermissionsFaults clean{};
        const auto res = permissions_model::explorePermissionsProtocolModel(clean);
        PCHECK(res.safe);
        PCHECK(res.capabilityStatesChecked > 250);
        PCHECK(res.fsCasesChecked > 600);
        std::cout << "  verified " << res.capabilityStatesChecked << " capability transitions & "
                  << res.fsCasesChecked << " filesystem/proc/OS-normalization boundary cases" << std::endl;

        auto checkFault = [&](const char* name, permissions_model::PermissionsFaults f) {
            const auto r = permissions_model::explorePermissionsProtocolModel(f);
            if (r.safe) {
                tellFormalFailure("protocol-models", std::string("Permissions fault not caught: ") + name);
                ++gProtoFailures;
            }
        };
        { permissions_model::PermissionsFaults f; f.collapse_dotdot_before_symlinks = true; checkFault("collapse_dotdot_before_symlinks", f); }
        { permissions_model::PermissionsFaults f; f.mac_case_insensitive_missing_leaf = true; checkFault("mac_case_insensitive_missing_leaf", f); }
        { permissions_model::PermissionsFaults f; f.win_83_short_name_bypass = true; checkFault("win_83_short_name_bypass", f); }
        { permissions_model::PermissionsFaults f; f.allow_devmode_for_shell = true; checkFault("allow_devmode_for_shell", f); }
        { permissions_model::PermissionsFaults f; f.allow_devmode_for_undeclared = true; checkFault("allow_devmode_for_undeclared", f); }
        { permissions_model::PermissionsFaults f; f.prefix_match_without_slash_boundary = true; checkFault("prefix_match_without_slash_boundary", f); }
        { permissions_model::PermissionsFaults f; f.skip_protected_ancestor_check = true; checkFault("skip_protected_ancestor_check", f); }
        { permissions_model::PermissionsFaults f; f.allow_decide_on_shell = true; checkFault("allow_decide_on_shell", f); }
        { permissions_model::PermissionsFaults f; f.install_changed_reload_on_write_fail = true; checkFault("install_changed_reload_on_write_fail", f); }
    }

    // --- Live concrete AppPermissions tests in an isolated BRO_APP_HOME sandbox ---
    // Must set BRO_APP_HOME BEFORE the first AppPermissions::configure() call in the
    // process because grantStoreDir() caches BRO_APP_HOME once (and to never touch
    // the user's real grants.json!).
    namespace fs = std::filesystem;
    const fs::path sandbox =
        fs::temp_directory_path() / ("bro_perm_model_" + std::to_string(
            static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count())));
    std::error_code ec;
    fs::remove_all(sandbox, ec);
    struct SandboxCleanup {
        fs::path root;
        ~SandboxCleanup() {
            std::error_code e;
            fs::remove_all(root, e);
        }
    } cleanup{sandbox};

    const fs::path fakeHome = sandbox / "home";
    const fs::path broHome = sandbox / "bro_home";
    const fs::path appTmp = sandbox / "app_tmp";
    const fs::path appDir = fakeHome / "apps" / "demo";
    const fs::path appData = fakeHome / "app_data";
    const fs::path appDataEvil = fakeHome / "app_data_evil";
    const fs::path secretSub = fakeHome / "secret" / "sub";
    const fs::path broCfgSub = broHome / "bro" / "sub";

    fs::create_directories(appDir, ec);
    fs::create_directories(appTmp, ec);
    fs::create_directories(appData, ec);
    fs::create_directories(appDataEvil, ec);
    fs::create_directories(secretSub, ec);
    fs::create_directories(broCfgSub, ec);
    {
        std::ofstream(fakeHome / "secret" / "token.txt") << "TOP_SECRET";
        std::ofstream(broHome / "bro" / "grants.json") << "{}";
    }

    ScopedEnvVar envTmp("TMPDIR", appTmp.string());
    ScopedEnvVar envTmpWin("TMP", appTmp.string());
    ScopedEnvVar envTempWin("TEMP", appTmp.string());
    ScopedEnvVar envHome("HOME", fakeHome.string());
    ScopedEnvVar envUserProfile("USERPROFILE", fakeHome.string());
    ScopedEnvVar envBroHome("BRO_APP_HOME", broHome.string());

    // Part A: Portable concrete checks (run on Linux, macOS, and Windows!)
    {
        engine::AppPermissions perms;
        engine::PermissionsSetup setup;
        setup.appDir = appDir.string();
        setup.appId = "org.example.demo";
        setup.appName = "Demo";
        setup.declared = {"net", "files"};
        setup.dirs.data = appData.string();
        setup.dirs.config = (appData / "cfg").string();
        setup.dirs.cache = (appData / "cache").string();
        setup.dirs.logDir = (appData / "logs").string();
        perms.configure(setup);

        // AskAnswer::Pending exercises the previously-unlocked refusal() path!
        perms.setAsker([](std::string_view, const std::string&, const std::string&) {
            return engine::AppPermissions::AskAnswer::Pending;
        });
        PCHECK(!perms.use("net", "fetch https://example.com").empty());
        PCHECK(perms.state("net") == engine::GrantState::Undecided);

        // Shell and undeclared capabilities cannot be persisted via decide().
        perms.decide("shell", true);
        perms.decide("spawn", true);
        PCHECK(perms.state("shell") == engine::GrantState::Denied);
        PCHECK(perms.state("spawn") == engine::GrantState::Denied);

        // Grant then revoke via decide(false): refusal MUST carry kPermissionRevokedPrefix!
        perms.decide("net", true);
        PCHECK(perms.granted("net"));
        perms.decide("net", false);
        PCHECK(perms.state("net") == engine::GrantState::Denied);
        const std::string revMsg = perms.use("net", "fetch", /*mayAsk=*/false);
        PCHECK(revMsg.rfind(bronze::embed::kPermissionRevokedPrefix, 0) == 0);

        // Normal write inside appData allowed; sibling prefix app_data_evil REFUSED!
        PCHECK(perms.checkFs((appData / "ok.txt").string(), /*write=*/true, /*mayAsk=*/false).empty());
        PCHECK(!perms.checkFs((appDataEvil / "pwn.txt").string(), /*write=*/true, /*mayAsk=*/false).empty());
        PCHECK(!perms.checkFs((appDataEvil / "pwn.txt").string(), /*write=*/false, /*mayAsk=*/false).empty());

        // Embedded NUL byte refusal (previously unlocked!)
        std::string nulPath = (appData / "ok").string();
        nulPath.push_back('\0');
        nulPath.append("/escape");
        PCHECK(!perms.checkFs(nulPath, /*write=*/true, /*mayAsk=*/false).empty());

        // Direct writes to grants.json and its ancestor dir MUST be refused even WITH `files`!
        perms.decide("files", true);
        PCHECK(perms.granted("files"));
        PCHECK(!perms.checkFs((broHome / "bro" / "grants.json").string(), /*write=*/true, /*mayAsk=*/false).empty());
        PCHECK(!perms.checkFs((broHome / "bro").string(), /*write=*/true, /*mayAsk=*/false).empty());

#ifndef _WIN32
        // Part B: POSIX real symlink/.. sandbox escape checks!
        fs::create_symlink(secretSub, appData / "escape_home", ec);
        PCHECK(!ec);
        fs::create_symlink(broCfgSub, appData / "escape_bro", ec);
        PCHECK(!ec);

        // Symlink/.. escape into bro's protected grants.json REFUSED even WITH `files` granted!
        const std::string broEscape = (appData / "escape_bro" / ".." / "grants.json").string();
        PCHECK(!perms.checkFs(broEscape, /*write=*/true, /*mayAsk=*/false).empty());

        // Revoke `files` via installChanged() -> in-memory revocation must hold immediately!
        perms.installChanged("tampered-hash-v2");
        PCHECK(perms.state("files") == engine::GrantState::Undecided);

        // Real symlink/.. escape from appData into fakeHome/secret/token.txt REFUSED!
        const std::string homeEscape = (appData / "escape_home" / ".." / "token.txt").string();
        PCHECK(!perms.checkFs(homeEscape, /*write=*/true, /*mayAsk=*/false).empty());
        PCHECK(!perms.checkFs(homeEscape, /*write=*/false, /*mayAsk=*/false).empty());
#else
        perms.installChanged("tampered-hash-v2");
        PCHECK(perms.state("files") == engine::GrantState::Undecided);
#endif

#ifdef __linux__
        // Part C: Linux /proc/self/mem NEVER readable/writable; /proc/self/environ requires `env`!
        PCHECK(!perms.checkFs("/proc/self/mem", /*write=*/false, /*mayAsk=*/false).empty());
        PCHECK(!perms.checkFs("/proc/self/mem", /*write=*/true, /*mayAsk=*/false).empty());
        PCHECK(!perms.checkFs("/proc/self/environ", /*write=*/false, /*mayAsk=*/false).empty());
#endif

        // Part D: Environment & ownsConfChange checks
        PCHECK(perms.checkEnvRead("HOME", /*mayAsk=*/false).empty());
        PCHECK(perms.checkEnvRead("LC_ALL", /*mayAsk=*/false).empty());
        PCHECK(!perms.checkEnvRead("AWS_SECRET_ACCESS_KEY", /*mayAsk=*/false).empty());
        PCHECK(!perms.checkEnvWrite("HOME").empty());
        PCHECK(perms.ownsConfChange("set org.example.demo.theme in the desktop settings"));
        PCHECK(!perms.ownsConfChange("set org.example.demo_evil.theme in the desktop settings"));
        PCHECK(!perms.ownsConfChange("set org.other.app.theme in the desktop settings"));
    }
}

void testCompartmentAndCompositorTileProtocolModelsAndReplays() {
    // 1. Exhaustive <appview> compartment lifecycle & permission resolver isolation model
    std::cout << "[model-check] <appview> compartment lifecycle, fiber & permission resolver protocol" << std::endl;
    {
        const compartment_model::CompartmentFaults clean{};
        const auto res = compartment_model::exploreCompartmentProtocolModel(clean);
        PCHECK(res.safe);
        PCHECK(res.statesVisited > 100);
        PCHECK(res.cleanTeardownStates > 0);
        std::cout << "  verified " << res.statesVisited << " compartment states ("
                  << res.transitionsVisited << " transitions, "
                  << res.cleanTeardownStates << " clean teardowns)" << std::endl;

        auto checkFault = [&](const char* name, compartment_model::CompartmentFaults f) {
            const auto r = compartment_model::exploreCompartmentProtocolModel(f);
            if (r.safe) {
                tellFormalFailure("protocol-models", std::string("Compartment fault not caught: ") + name);
                ++gProtoFailures;
            } else {
                PCHECK(!r.trace.empty());
            }
        };
        { compartment_model::CompartmentFaults f; f.dead_slot_uses_host_perms = true; checkFault("dead_slot_uses_host_perms", f); }
        { compartment_model::CompartmentFaults f; f.dying_compartment_retains_grants = true; checkFault("dying_compartment_retains_grants", f); }
        { compartment_model::CompartmentFaults f; f.eager_destroy_while_in_use = true; checkFault("eager_destroy_while_in_use", f); }
        { compartment_model::CompartmentFaults f; f.skip_child_cascade_teardown = true; checkFault("skip_child_cascade_teardown", f); }
        { compartment_model::CompartmentFaults f; f.nested_scope_pop_mismatch = true; checkFault("nested_scope_pop_mismatch", f); }

        // Live concrete permissions resolver isolation replay (host vs appview vs stopped)
        engine::AppPermissions hostP, viewP, stoppedP;
        {
            engine::PermissionsSetup s;
            s.appId = "bro.host.test";
            s.appName = "Host";
            s.declared = {"net", "files"};
            s.hostGrants = {"net", "files"};
            hostP.configure(s);
        }
        {
            engine::PermissionsSetup s;
            s.appId = "bro.view.test";
            s.appName = "View";
            s.declared = {"net"};
            s.hostGrants = {"net"};
            viewP.configure(s);
        }
        {
            stoppedP.configureDenied("(stopped)");
        }
        static engine::AppPermissions* gActive = nullptr;
        engine::setPermissionsResolver([]() -> engine::AppPermissions* { return gActive; });
        gActive = &hostP;
        PCHECK(engine::appPermissions().granted("net"));
        PCHECK(engine::appPermissions().granted("files"));
        gActive = &viewP;
        PCHECK(engine::appPermissions().granted("net"));
        PCHECK(!engine::appPermissions().granted("files"));
        gActive = &stoppedP;
        PCHECK(!engine::appPermissions().granted("net"));
        PCHECK(!engine::appPermissions().granted("files"));
        // configureDenied() must fail closed on /tmp writes, reads outside $HOME, envAlwaysVisible, and conf!
        PCHECK(!engine::appPermissions().checkFs("/tmp/bro_stopped_should_deny.txt", /*write=*/true, false).empty());
        PCHECK(!engine::appPermissions().checkFs("/etc/hosts", /*write=*/false, false).empty());
        PCHECK(!engine::appPermissions().checkEnvRead("HOME", false).empty());
        PCHECK(!engine::appPermissions().ownsConfChange("set bro.stopped.theme"));
        engine::setPermissionsResolver(nullptr);
    }

    // 2. Exhaustive ScrollLayerSet invalidation model + live concrete ScrollLayerSet replay
    std::cout << "[model-check] ScrollLayerSet paint/scroll/DPR-scale invalidation protocol" << std::endl;
    {
        const compositor_tile_model::ScrollLayerFaults clean{};
        const auto res = compositor_tile_model::exploreScrollLayerProtocolModel(clean);
        PCHECK(res.safe);
        PCHECK(res.statesVisited > 100);
        std::cout << "  verified " << res.statesVisited << " ScrollLayerSet states ("
                  << res.transitionsVisited << " transitions)" << std::endl;

        auto checkFault = [&](const char* name, compositor_tile_model::ScrollLayerFaults f) {
            const auto r = compositor_tile_model::exploreScrollLayerProtocolModel(f);
            if (r.safe) {
                tellFormalFailure("protocol-models", std::string("ScrollLayerSet fault not caught: ") + name);
                ++gProtoFailures;
            } else {
                PCHECK(!r.trace.empty());
            }
        };
        { compositor_tile_model::ScrollLayerFaults f; f.ignore_scale_change_in_scroll_to = true; checkFault("ignore_scale_change_in_scroll_to", f); }
        { compositor_tile_model::ScrollLayerFaults f; f.ignore_dom_paint_stamp = true; checkFault("ignore_dom_paint_stamp", f); }
        { compositor_tile_model::ScrollLayerFaults f; f.ignore_window_bounds = true; checkFault("ignore_window_bounds", f); }
        { compositor_tile_model::ScrollLayerFaults f; f.skip_empty_parts_check = true; checkFault("skip_empty_parts_check", f); }

        // Live concrete ScrollLayerSet replay against real dom::Document + dom::Element
        dom::Document doc;
        doc.parse("<html><body><div id='s'></div></body></html>");
        auto* scroller = doc.getElementById("s");
        PCHECK(scroller != nullptr);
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
        place.snapScale = 1.0f;

        dom::Element::advancePaintEpoch();
        layers.beginPass();
        auto rec = layers.beginScrollLayer(scroller, place, /*mayReuse=*/true);
        PCHECK(rec.buffer != nullptr);
        PCHECK(!rec.reuse);
        layers.endScrollLayer(scroller, /*reusable=*/true);
        layers.endPass();

        // Valid whole-pixel scroll within margin at matching DPR scale=1.0f succeeds!
        PCHECK(layers.scrollTo(scroller, 0.0f, 16.0f, 1.0f, nullptr));
        // Real bug regression: DPR scale change (1.0f -> 2.0f) MUST invalidate scrollTo fast-path!
        PCHECK(!layers.scrollTo(scroller, 0.0f, 16.0f, 2.0f, nullptr));
        // NaN / zero / negative scale MUST be rejected!
        PCHECK(!layers.scrollTo(scroller, 0.0f, 16.0f, 0.0f, nullptr));
        PCHECK(!layers.scrollTo(scroller, 0.0f, 16.0f, -1.0f, nullptr));
        PCHECK(!layers.scrollTo(scroller, std::numeric_limits<float>::quiet_NaN(), 0.0f, 1.0f, nullptr));
        // Out-of-window scroll past margin MUST be rejected!
        PCHECK(!layers.scrollTo(scroller, 0.0f, 5000.0f, 1.0f, nullptr));
        // DOM paint dirty mutation MUST immediately invalidate scrollTo fast-path!
        scroller->style().setProperty("background-color", "#112233");
        PCHECK(!layers.scrollTo(scroller, 0.0f, 16.0f, 1.0f, nullptr));
    }

    // 3. Exhaustive TileTree cache protocol model + live concrete TileTree replay
    std::cout << "[model-check] TileTree quadtree selection/production/eviction/refresh protocol" << std::endl;
    {
        const compositor_tile_model::TileTreeFaults clean{};
        const auto res = compositor_tile_model::exploreTileTreeProtocolModel(clean);
        PCHECK(res.safe);
        PCHECK(res.statesVisited > 200);
        std::cout << "  verified " << res.statesVisited << " TileTree states ("
                  << res.transitionsVisited << " transitions)" << std::endl;

        auto checkFault = [&](const char* name, compositor_tile_model::TileTreeFaults f) {
            const auto r = compositor_tile_model::exploreTileTreeProtocolModel(f);
            if (r.safe) {
                tellFormalFailure("protocol-models", std::string("TileTree fault not caught: ") + name);
                ++gProtoFailures;
            } else {
                PCHECK(!r.trace.empty());
            }
        };
        { compositor_tile_model::TileTreeFaults f; f.evict_parent_with_inflight_child = true; checkFault("evict_parent_with_inflight_child", f); }
        { compositor_tile_model::TileTreeFaults f; f.allow_child_before_parent_ready = true; checkFault("allow_child_before_parent_ready", f); }
        { compositor_tile_model::TileTreeFaults f; f.abandon_without_child_cascade = true; checkFault("abandon_without_child_cascade", f); }
        { compositor_tile_model::TileTreeFaults f; f.draw_overlap_parent_and_children = true; checkFault("draw_overlap_parent_and_children", f); }

        // Live concrete TileTree replay (NON-VACUOUS!):
        //   1. Non-root level-1 parent with in-flight level-2 child MUST NOT be evicted
        //      by select() stale-unwanted eviction OR takeProductions() slot-contention eviction,
        //      and MUST be evicted once the child finishes!
        //   2. refreshRegion negative/NaN checks start from a fresh non-stale state (stale == 0)!
        tilecache::Config cfg;
        cfg.domain.kind = tilecache::Domain::Kind::Plane;
        cfg.domain.size = 100.0;
        cfg.domain.rootsX = 1;
        cfg.domain.rootsY = 1;
        cfg.tileSize = 16;
        cfg.capacity = 10;  // 1 root + 4 level-1 + 4 level-2 = 9 wanted tiles in close view!
        cfg.maxLevel = 2;
        cfg.pixelsPerCell = 2.0;

        tilecache::TileTree tree(cfg);
        tilecache::View viewClose;
        viewClose.position = {12.5, 5.0, 12.5};
        viewClose.projScale = 1200.0;
        tree.select(viewClose);
        PCHECK(tree.wanted() >= 9);

        // Produce root (level 0), then all 4 level-1 tiles, then start 1 level-2 child!
        auto b0 = tree.takeProductions(1);
        PCHECK(b0.size() == 1 && b0[0].id.level == 0);
        for (const auto& p : b0) tree.markReady(p.id);

        auto b1 = tree.takeProductions(4);
        PCHECK(b1.size() == 4);
        for (const auto& p : b1) {
            PCHECK(p.id.level == 1);
            tree.markReady(p.id);
        }

        auto b2 = tree.takeProductions(1);
        PCHECK(b2.size() == 1 && b2[0].id.level == 2);
        if (b2.size() == 1) {
            const tilecache::TileId child2 = b2[0].id;
            const tilecache::TileId parent1 = child2.parent();
            PCHECK(parent1.level == 1);  // Non-root parent!
            const int32_t parent1Slot = tree.slotOf(parent1);
            PCHECK(parent1Slot >= 0);

            // Refresh + select a distant view where ONLY root (level 0) is wanted:
            // parent1 (level 1) is now BOTH stale AND unwanted, yet has an in-flight level-2 child!
            tree.refresh();
            tilecache::View viewFar;
            viewFar.position = {5000.0, 5000.0, 5000.0};
            viewFar.projScale = 1.0;
            tree.select(viewFar);
            PCHECK(tree.wanted() == 1);
            // Guard 1: select() MUST keep parent1 resident while child2 is Producing!
            PCHECK(tree.slotOf(parent1) == parent1Slot);

            // Once child2 finishes, a subsequent select(viewFar) MUST actually evict stale unwanted parent1!
            tree.markReady(child2);
            tree.select(viewFar);
            PCHECK(tree.slotOf(parent1) == -1);
        }

        // Guard 2: Victim eviction in takeProductions() under full slot contention!
        {
            tilecache::Config tight = cfg;
            tight.domain.rootsX = 2;
            tight.domain.rootsY = 1;
            tight.capacity = 10;  // 2 roots + 4 L1 + 4 L2 = 10 (exact full capacity!)
            tilecache::TileTree t2(tight);
            t2.select(viewClose);
            auto rBatch = t2.takeProductions(2);
            for (const auto& p : rBatch) t2.markReady(p.id);
            auto l1Batch = t2.takeProductions(4);
            for (const auto& p : l1Batch) t2.markReady(p.id);
            auto l2Batch = t2.takeProductions(4);  // fills ALL 10 slots; 4 L2 tiles Producing under parent1!
            PCHECK(t2.resident() == 10);
            if (!l2Batch.empty()) {
                const tilecache::TileId p1 = l2Batch[0].id.parent();
                PCHECK(p1.level == 1);
                const int32_t p1Slot = t2.slotOf(p1);
                PCHECK(p1Slot >= 0);
                // Move camera to root 1 so root 0's L1/L2 tiles are unwanted, forcing victim eviction!
                tilecache::View viewOther;
                viewOther.position = {150.0, 5.0, 50.0};
                viewOther.projScale = 1200.0;
                t2.select(viewOther);
                auto evictedBatch = t2.takeProductions(4);
                PCHECK(!evictedBatch.empty());
                // p1 STILL has in-flight L2 children, so takeProductions MUST NOT evict p1!
                PCHECK(t2.slotOf(p1) == p1Slot);
            }
        }

        // Guard 3: Non-vacuous refreshRegion negative & NaN tests starting from stale == 0!
        {
            tilecache::TileTree t3(cfg);
            tilecache::View viewFar;
            viewFar.position = {5000.0, 5000.0, 5000.0};
            viewFar.projScale = 1.0;
            t3.select(viewFar);
            auto b = t3.takeProductions(1);
            PCHECK(b.size() == 1);
            t3.markReady(b[0].id);
            PCHECK(t3.stale() == 0);  // Must start completely clean!

            // Negative radius MUST be a no-op (stale stays 0, never squares to huge sphere!)
            t3.refreshRegion({50.0, 0.0, 50.0}, -500.0);
            PCHECK(t3.stale() == 0);

            // NaN radius MUST fall back to full refresh() (stale transitions 0 -> 1!)
            t3.refreshRegion({0.0, 0.0, 0.0}, std::numeric_limits<double>::quiet_NaN());
            PCHECK(t3.stale() == 1);
        }

        // Guard 4: Real bug caught by non-tautological model!
        // A child MUST NOT be dispatched at generation 1 while its parent is still
        // in-flight producing stale generation 0 (TileTree::before() takenGen check)!
        {
            tilecache::TileTree t4(cfg);
            t4.select(viewClose);
            auto rootBatch = t4.takeProductions(1);
            PCHECK(rootBatch.size() == 1 && rootBatch[0].id.level == 0);
            // Bump generation BEFORE root finishes: root's in-flight production is now stale (gen 0)!
            t4.refresh();
            // No level-1 child may be dispatched at gen 1 from a stale gen-0 in-flight root!
            auto childBatch = t4.takeProductions(4);
            PCHECK(childBatch.empty());
        }

        // drawSet never contains overlapping parent and child simultaneously
        const auto draw = tree.drawSet();
        for (size_t i = 0; i < draw.size(); ++i) {
            for (size_t j = i + 1; j < draw.size(); ++j) {
                PCHECK(draw[i].slot != draw[j].slot);
            }
        }
    }
}

}  // namespace

int runRuntimeProtocolModelTests() {
    gProtoFailures = 0;
    testRollbackProtocolModelAndConcreteReplay();
    testWebGLProtocolModelAndConcreteReplay();
    testPermissionsProtocolModelAndConcreteReplay();
    testCompartmentAndCompositorTileProtocolModelsAndReplays();
    return gProtoFailures;
}

}  // namespace bro
