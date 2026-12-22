// Runtime protocol model checkers & live concrete replay tests for:
//   1. Rollback netcode protocol (bro::net::RollbackSession)
//   2. WebGL2 command-ring / channel / thread / double-buffering / query
//      protocol (bro::webgl::WebGLRing, WebGLChannel, WebGLClient, WebGLThread)
//   3. AppPermissions capability, /proc, env & filesystem sandbox protocol
//      (bro::engine::AppPermissions)

#include "embed/embed_access.h"
#include "engine/app_permissions.h"
#include "engine/capabilities.h"
#include "engine/grant_store.h"
#include "net/rollback_session.h"
#include "render/vulkan_context.h"
#include "test_permissions_protocol_model.h"
#include "test_rollback_protocol_model.h"
#include "test_webgl_protocol_model.h"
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
            std::cerr << "  FAIL: " #cond " (" << __FILE__ << ":" << __LINE__ << ")\n";   \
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
                std::cerr << "  FAIL: Rollback fault not caught: " << name << std::endl;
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
                std::cerr << "  FAIL: WebGL ring fault not caught: " << name << std::endl;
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
                std::cerr << "  FAIL: WebGL endFrame fault not caught: " << name << std::endl;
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
                std::cerr << "  FAIL: Permissions fault not caught: " << name << std::endl;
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

}  // namespace

int runRuntimeProtocolModelTests() {
    gProtoFailures = 0;
    testRollbackProtocolModelAndConcreteReplay();
    testWebGLProtocolModelAndConcreteReplay();
    testPermissionsProtocolModelAndConcreteReplay();
    return gProtoFailures;
}

}  // namespace bro
