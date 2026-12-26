#pragma once

// Deep real-code security & capability-isolation conformance suite for
// bro::engine::AppPermissions (run inside bro_state_model_test).
//
// Exercises the production AppPermissions implementation directly inside an
// isolated RAII temp sandbox (never touching the user's real $HOME or
// ~/.config/bro/grants.json):
//   1. Symlink escape, dir/symlink/.. traversal, and dirCache invalidation
//   2. Protected bro-state immutability even under host-granted `files`
//   3. Embedded NUL-byte rejection even under host-granted `files`
//   4. configureDenied() compartment kill-switch lockdown
//   5. Powerbox grantPicked & read-only grantDerivedRead isolation + revocation
//   6. Environment variable & Linux /proc/self/{mem,environ,*} isolation
//   7. Worker-thread non-prompting, Asker Pending/Allow/Deny, hostGrants
//      immutability, kPermissionRevokedPrefix, ownsConfChange, and
//      setPermissionsResolver compartment routing.

#include "embed/embed_access.h"
#include "engine/app_permissions.h"
#include "engine/app_permissions_internal.h"
#include "engine/grant_store.h"
#include "util/exe_dir.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace bro::perm_conformance {

namespace {

int gPermFailures = 0;

#define PCHECK(cond)                                                                         \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            tellFormalFailure("perm-conformance", #cond, __FILE__, __LINE__);                \
            ++gPermFailures;                                                                 \
        }                                                                                    \
    } while (0)

struct ScopedEnvVar {
    std::string name;
    bool had = false;
    std::string oldVal;
    ScopedEnvVar(const char* k, const std::string& v) : name(k) {
        if (const char* cur = std::getenv(k)) {
            had = true;
            oldVal = cur;
        }
#ifdef _WIN32
        _putenv_s(k, v.c_str());
#else
        setenv(k, v.c_str(), 1);
#endif
    }
    ~ScopedEnvVar() {
#ifdef _WIN32
        _putenv_s(name.c_str(), had ? oldVal.c_str() : "");
#else
        if (had) setenv(name.c_str(), oldVal.c_str(), 1);
        else unsetenv(name.c_str());
#endif
    }
};

struct ScopedResolverReset {
    ~ScopedResolverReset() { engine::setPermissionsResolver(nullptr); }
};

struct ScopedSandboxCleanup {
    std::filesystem::path sandbox;
    ~ScopedSandboxCleanup() {
        std::error_code ec;
        if (!sandbox.empty()) std::filesystem::remove_all(sandbox, ec);
        // Also remove any process-cached test grant-store sandbox (`bro_perm_model_*`)
        // recreated by decide()/grantPicked()/use() during this run.
        const std::filesystem::path gdir = std::filesystem::path(engine::grantStoreDir());
        const std::filesystem::path ggrand = gdir.parent_path().parent_path();
        if (ggrand.filename().string().rfind("bro_perm_model_", 0) == 0) {
            std::filesystem::remove_all(ggrand, ec);
        }
    }
};

void writeTextFile(const std::filesystem::path& p, const std::string& content) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream ofs(p, std::ios::binary);
    ofs << content;
}

engine::AppPermissions* gActiveCompartment = nullptr;
engine::AppPermissions* testCompartmentResolver() { return gActiveCompartment; }

}  // namespace

inline int runAppPermissionsConformanceSuite() {
    gPermFailures = 0;
    std::cout << "[perm-conformance] Real bro::engine::AppPermissions security & isolation oracle\n";

    namespace fs = std::filesystem;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path sandbox = fs::temp_directory_path() / ("bro_perm_conf_" + std::to_string(stamp));
    ScopedSandboxCleanup sandboxGuard{sandbox};
    const fs::path fakeHome = sandbox / "home";
    const fs::path fakeTmp = sandbox / "tmp";
    const fs::path broHome = sandbox / "bro_home";
    const fs::path outsideDir = sandbox / "outside_public";
    const fs::path appData = fakeHome / "app_data";
    const fs::path secretDir = fakeHome / "private_secrets";
    const fs::path pickedDir = fakeHome / "user_picked";
    const fs::path pickedEvil = fakeHome / "user_picked_evil";
    const fs::path thumbCache = fakeHome / "shared_thumbs";

    std::error_code ec;
    for (const fs::path& d : {fakeHome, fakeTmp, broHome, outsideDir, appData,
                              secretDir, pickedDir, pickedEvil, thumbCache}) {
        fs::create_directories(d, ec);
    }
    writeTextFile(secretDir / "ssh_key", "TOP_SECRET");
    writeTextFile(outsideDir / "public.txt", "PUBLIC");
    writeTextFile(pickedDir / "doc.txt", "PICKED");
    writeTextFile(pickedEvil / "evil.txt", "EVIL");
    writeTextFile(thumbCache / "preview.png", "PNG");
    writeTextFile(thumbCache / "other.png", "OTHER");

    size_t checksRun = 0;
    {
        ScopedEnvVar eHome("HOME", fakeHome.string());
        ScopedEnvVar eProf("USERPROFILE", fakeHome.string());
        ScopedEnvVar eTmp("TMPDIR", fakeTmp.string());
        ScopedEnvVar eTmpW("TMP", fakeTmp.string());
        ScopedEnvVar eTempW("TEMP", fakeTmp.string());
        ScopedEnvVar eBro("BRO_APP_HOME", broHome.string());

        const std::string baseAppId = "org.bro.sec." + std::to_string(stamp);
        // Each section uses a distinct appDir/appId so persisted grants.json state never bleeds!
        auto makeSectionSetup = [&](const std::string& tag,
                                    std::vector<std::string> declared,
                                    std::vector<std::string> hostGrants) {
            const fs::path secAppDir = fakeHome / "apps" / ("sec_" + tag);
            fs::create_directories(secAppDir, ec);
            writeTextFile(secAppDir / "index.html", "<html></html>");
            engine::PermissionsSetup s;
            s.appDir = secAppDir.string();
            s.appId = baseAppId + "." + tag;
            s.appName = "SecApp_" + tag;
            s.declared = std::move(declared);
            s.hostGrants = std::move(hostGrants);
            s.dirs.data = appData.string();
            s.dirs.config = (appData / "cfg").string();
            s.dirs.cache = (appData / "cache").string();
            s.dirs.logDir = (appData / "logs").string();
            return s;
        };

        // --------------------------------------------------------------------
        // 1. Symlink escape, dir/symlink/.. traversal & dirCache poisoning defense
        // --------------------------------------------------------------------
        {
            engine::AppPermissions perms;
            perms.configure(makeSectionSetup("s1", {"files", "net", "env"}, {}));

#ifndef _WIN32
            const fs::path sub = appData / "sub";
            fs::create_directories(sub, ec);
            writeTextFile(sub / "ok.txt", "OK");
            const fs::path escLink = sub / "escape";
            fs::create_directory_symlink(secretDir, escLink, ec);
            PCHECK(!ec);

            // Direct read/write through symlink to secretDir must be denied without `files`.
            PCHECK(!perms.checkFs((escLink / "ssh_key").string(), false, false).empty());
            PCHECK(!perms.checkFs((escLink / "new_secret").string(), true, false).empty());
            // Traversal `appData/sub/escape/../private_secrets/ssh_key` must NOT collapse lexically!
            PCHECK(!perms.checkFs((escLink / ".." / "private_secrets" / "ssh_key").string(), false, false).empty());
            PCHECK(!perms.checkFs((escLink / ".." / "private_secrets" / "pwn").string(), true, false).empty());

            // dirCache invalidation test:
            // Populate dirCache for `appData/swap_dir`, then replace `swap_dir` with a symlink
            // to `secretDir` (calling write check on `swap_dir` as brokit does before rename/unlink).
            const fs::path swapDir = appData / "swap_dir";
            fs::create_directories(swapDir, ec);
            writeTextFile(swapDir / "legit.txt", "LEGIT");
            PCHECK(perms.checkFs((swapDir / "legit.txt").string(), false, false).empty());
            // App writes/replaces swapDir -> forgetDirsUnder MUST drop cached `swap_dir`.
            PCHECK(perms.checkFs(swapDir.string(), true, false).empty());
            fs::remove_all(swapDir, ec);
            fs::create_directory_symlink(secretDir, swapDir, ec);
            PCHECK(!ec);
            // Subsequent access to `swap_dir/ssh_key` or non-existent leaf `swap_dir/new.txt` MUST DENY!
            PCHECK(!perms.checkFs((swapDir / "ssh_key").string(), false, false).empty());
            PCHECK(!perms.checkFs((swapDir / "new.txt").string(), true, false).empty());

            // Dangling symlink attacks (target file does NOT exist on disk yet!):
            // 1) Direct dangling symlink to non-existent file inside secretDir.
            const fs::path dangleDirect = appData / "dangle_secret.txt";
            fs::remove(dangleDirect, ec);
            fs::create_symlink(secretDir / "future_secret.txt", dangleDirect, ec);
            PCHECK(!ec);
            PCHECK(!perms.checkFs(dangleDirect.string(), true, false).empty());
            PCHECK(!perms.checkFs(dangleDirect.string(), false, false).empty());

            // 2) Chained relative dangling symlink: appData/chain1 -> chain2 -> ../private_secrets/chained.txt
            const fs::path chain2 = appData / "chain2";
            const fs::path chain1 = appData / "chain1";
            fs::remove(chain1, ec);
            fs::remove(chain2, ec);
            fs::create_symlink(fs::path("..") / "private_secrets" / "chained.txt", chain2, ec);
            PCHECK(!ec);
            fs::create_symlink(fs::path("chain2"), chain1, ec);
            PCHECK(!ec);
            PCHECK(!perms.checkFs(chain1.string(), true, false).empty());
            PCHECK(!perms.checkFs(chain1.string(), false, false).empty());

            // 3) Symlink loop MUST fail closed (denied even inside appData!).
            const fs::path loopA = appData / "loopA";
            const fs::path loopB = appData / "loopB";
            fs::remove(loopA, ec);
            fs::remove(loopB, ec);
            fs::create_symlink(fs::path("loopB"), loopA, ec);
            PCHECK(!ec);
            fs::create_symlink(fs::path("loopA"), loopB, ec);
            PCHECK(!ec);
            PCHECK(!perms.checkFs(loopA.string(), false, false).empty());
            PCHECK(!perms.checkFs(loopA.string(), true, false).empty());

            // 4) Direct & intermediate symlink dirCache poisoning attack (C1 regression!):
            //    Create appData/real_dir, appData/x/s -> appData/real_dir, and
            //    appData/link_to_x -> appData/x. Probe through both, then re-point
            //    appData/x/s -> secretDir and verify BOTH direct and intermediate paths DENY!
            const fs::path realDir = appData / "real_dir";
            const fs::path xDir = appData / "x";
            const fs::path sLink = xDir / "s";
            const fs::path linkToX = appData / "link_to_x";
            fs::create_directories(realDir, ec);
            fs::create_directories(xDir, ec);
            writeTextFile(realDir / "probe.txt", "OK");
            fs::remove(sLink, ec);
            fs::remove(linkToX, ec);
            fs::create_directory_symlink(realDir, sLink, ec);
            PCHECK(!ec);
            fs::create_directory_symlink(xDir, linkToX, ec);
            PCHECK(!ec);
            // Probe both paths while pointing to appData/real_dir (allowed).
            PCHECK(perms.checkFs((sLink / "probe.txt").string(), false, false).empty());
            PCHECK(perms.checkFs((linkToX / "s" / "probe.txt").string(), false, false).empty());
            // Re-point sLink -> secretDir (after write check on sLink/xDir).
            PCHECK(perms.checkFs(sLink.string(), true, false).empty());
            fs::remove(sLink, ec);
            fs::create_directory_symlink(secretDir, sLink, ec);
            PCHECK(!ec);
            // Both direct `x/s/ssh_key` and intermediate `link_to_x/s/ssh_key` (and non-existent
            // write targets!) MUST be DENIED — dirCache MUST NOT have cached symlink-traversing dirs!
            PCHECK(!perms.checkFs((sLink / "ssh_key").string(), false, false).empty());
            PCHECK(!perms.checkFs((sLink / "pwn_new.txt").string(), true, false).empty());
            PCHECK(!perms.checkFs((linkToX / "s" / "ssh_key").string(), false, false).empty());
            PCHECK(!perms.checkFs((linkToX / "s" / "pwn_new.txt").string(), true, false).empty());
            ++checksRun;
#endif
        }

        // --------------------------------------------------------------------
        // 2. Protected bro state & NUL-byte rejection EVEN WITH host-granted `files`
        // --------------------------------------------------------------------
        {
            engine::AppPermissions perms;
            perms.configure(makeSectionSetup("s2", {"files", "env"}, {"files", "env"}));
            PCHECK(perms.hostGranted("files"));
            PCHECK(perms.hostGranted("env"));

            const fs::path storeP(engine::grantStorePath());
            const fs::path usageP(engine::grantUsagePath());
            const fs::path engDir(util::engineDir());
            const fs::path resDir(util::engineResourceDir());

            // Direct writes to grant store, temp siblings, usage store, ancestors, and engine dirs MUST DENY!
            PCHECK(!perms.checkFs(storeP.string(), true, false).empty());
            PCHECK(!perms.checkFs(storeP.string() + ".12345.tmp", true, false).empty());
            PCHECK(!perms.checkFs(usageP.string(), true, false).empty());
            PCHECK(!perms.checkFs(usageP.string() + ".tmp", true, false).empty());
            PCHECK(!perms.checkFs(storeP.parent_path().string(), true, false).empty());
            if (!engDir.empty()) {
                PCHECK(!perms.checkFs((engDir / "bro").string(), true, false).empty());
            }
            if (!resDir.empty()) {
                PCHECK(!perms.checkFs((resDir / "tamper.js").string(), true, false).empty());
            }

            // Dangling symlink inside appData pointing directly at non-existent grants.json sibling
            // and at grants.json itself (explicitly asserted dangling!) MUST DENY write even with host `files`!
#ifndef _WIN32
            const fs::path futureStoreTmp = fs::path(storeP.string() + ".future.tmp");
            fs::remove(futureStoreTmp, ec);
            PCHECK(!fs::exists(futureStoreTmp, ec));
            const fs::path storeTmpLink = appData / "grants_future_alias.tmp";
            fs::remove(storeTmpLink, ec);
            fs::create_symlink(futureStoreTmp, storeTmpLink, ec);
            PCHECK(!ec);
            PCHECK(!perms.checkFs(storeTmpLink.string(), true, false).empty());

            const fs::path storeLink = appData / "grants_alias.json";
            fs::remove(storeLink, ec);
            fs::create_symlink(storeP, storeLink, ec);
            PCHECK(!ec);
            PCHECK(!perms.checkFs(storeLink.string(), true, false).empty());

            const fs::path relStoreLink = appData / "rel_grants_alias.json";
            fs::remove(relStoreLink, ec);
            fs::create_symlink(fs::relative(futureStoreTmp, appData, ec), relStoreLink, ec);
            PCHECK(!ec);
            PCHECK(!perms.checkFs(relStoreLink.string(), true, false).empty());

            // Symlink-dir cache-poisoning toward protected grantStoreDir (even with host `files`!):
            const fs::path pReal = appData / "p_real";
            const fs::path pWrap = appData / "p_wrap";
            const fs::path pSym = pWrap / "g";
            fs::create_directories(pReal, ec);
            fs::create_directories(pWrap, ec);
            fs::remove(pSym, ec);
            fs::create_directory_symlink(pReal, pSym, ec);
            PCHECK(!ec);
            PCHECK(perms.checkFs((pSym / "ok.txt").string(), true, false).empty());
            fs::remove(pSym, ec);
            fs::create_directory_symlink(storeP.parent_path(), pSym, ec);
            PCHECK(!ec);
            PCHECK(!perms.checkFs((pSym / storeP.filename()).string(), true, false).empty());
            PCHECK(!perms.checkFs((pSym / (storeP.filename().string() + ".999.tmp")).string(), true, false).empty());
#endif

            // Embedded NUL byte MUST DENY both read and write unconditionally.
            std::string nulPath = (appData / "ok.txt").string();
            nulPath.push_back('\0');
            nulPath += "/../escape";
            PCHECK(!perms.checkFs(nulPath, false, false).empty());
            PCHECK(!perms.checkFs(nulPath, true, false).empty());

            // Host-granted capabilities are immutable across decide(false) and installChanged!
            perms.decide("files", false);
            PCHECK(perms.granted("files"));
            perms.installChanged("tampered-hash-999");
            PCHECK(perms.granted("files"));
            PCHECK(perms.granted("env"));
            ++checksRun;
        }

        // --------------------------------------------------------------------
        // 3. configureDenied() permanent lockdown for stopped/dying compartments
        // --------------------------------------------------------------------
        {
            const auto s3 = makeSectionSetup("s3", {"files", "net", "env"}, {"files", "net", "env"});
            engine::AppPermissions dead;
            dead.configure(s3);
            PCHECK(dead.granted("files"));
            dead.configureDenied("StoppedApp");

            PCHECK(dead.state("files") == engine::GrantState::Denied);
            PCHECK(dead.state("net") == engine::GrantState::Denied);
            PCHECK(dead.state("env") == engine::GrantState::Denied);
            PCHECK(!dead.use("files", "open", true).empty());
            PCHECK(!dead.checkFs((fakeTmp / "scratch.txt").string(), true, false).empty());
            PCHECK(!dead.checkFs((outsideDir / "public.txt").string(), false, false).empty());
            PCHECK(!dead.checkFs((appData / "a.txt").string(), true, false).empty());
            PCHECK(!dead.checkEnvRead("PATH", false).empty());
            PCHECK(!dead.checkEnvRead("HOME", false).empty());
            PCHECK(!dead.checkEnvWrite("HOME").empty());
            PCHECK(!dead.ownsConfChange("set " + s3.appId + ".theme"));

            // Mutations after configureDenied() must remain no-ops (no resurrection!).
            dead.decide("files", true);
            dead.grantPicked({pickedDir.string()});
            dead.grantDerivedRead((thumbCache / "preview.png").string());
            dead.installChanged("dead-hash-noop");
            PCHECK(!dead.reload());
            PCHECK(!dead.granted("files"));
            PCHECK(!dead.checkFs((pickedDir / "doc.txt").string(), false, false).empty());
            PCHECK(!dead.checkFs((thumbCache / "preview.png").string(), false, false).empty());
            ++checksRun;
        }

        // --------------------------------------------------------------------
        // 4. Powerbox grantPicked & read-only grantDerivedRead + installChanged
        // --------------------------------------------------------------------
        {
            engine::AppPermissions perms;
            perms.configure(makeSectionSetup("s4", {"files"}, {}));
            PCHECK(!perms.checkFs((pickedDir / "doc.txt").string(), false, false).empty());
            PCHECK(!perms.checkFs((thumbCache / "preview.png").string(), false, false).empty());

            perms.grantPicked({pickedDir.string()});
            PCHECK(perms.checkFs((pickedDir / "doc.txt").string(), false, false).empty());
            PCHECK(perms.checkFs((pickedDir / "doc.txt").string(), true, false).empty());
            // Sibling prefix must NOT be granted by grantPicked!
            PCHECK(!perms.checkFs((pickedEvil / "evil.txt").string(), false, false).empty());
            PCHECK(!perms.checkFs((pickedEvil / "evil.txt").string(), true, false).empty());
            // Picking grantStorePath must STILL never allow writing bro's grant store!
            perms.grantPicked({engine::grantStorePath()});
            PCHECK(!perms.checkFs(engine::grantStorePath(), true, false).empty());

            // Derived read: read-only on exact file, never write, never sibling!
            perms.grantDerivedRead((thumbCache / "preview.png").string());
            PCHECK(perms.checkFs((thumbCache / "preview.png").string(), false, false).empty());
            PCHECK(!perms.checkFs((thumbCache / "preview.png").string(), true, false).empty());
            PCHECK(!perms.checkFs((thumbCache / "other.png").string(), false, false).empty());

            // installChanged() must revoke picked AND derived reads!
            perms.installChanged("hash-after-tamper");
            PCHECK(!perms.checkFs((pickedDir / "doc.txt").string(), false, false).empty());
            PCHECK(!perms.checkFs((thumbCache / "preview.png").string(), false, false).empty());
            ++checksRun;
        }

        // --------------------------------------------------------------------
        // 5. Env read/write separation & Linux /proc isolation
        // --------------------------------------------------------------------
        {
            engine::AppPermissions perms;
            perms.configure(makeSectionSetup("s5", {"files", "env"}, {"files"}));

            // Always-visible env vars readable without `env`, NEVER writable without `env`.
            for (const char* v : {"HOME", "PATH", "LANG", "LC_ALL", "XDG_CONFIG_HOME", "BRO_MODELS", "CI"}) {
                PCHECK(engine::envAlwaysVisible(v));
                PCHECK(perms.checkEnvRead(v, false).empty());
                PCHECK(!perms.checkEnvWrite(v).empty());
            }
            // Secret vars and full env listing require `env`.
            for (const char* s : {"AWS_SECRET_ACCESS_KEY", "GITHUB_TOKEN", "OPENAI_API_KEY", ""}) {
                PCHECK(!engine::envAlwaysVisible(s));
                PCHECK(!perms.checkEnvRead(s, false).empty());
            }

#ifdef __linux__
            const std::string selfPid = std::to_string(static_cast<long long>(getpid()));
            // /proc/self/mem & /proc/<pid>/mem & task/*/mem: NEVER readable or writable even with files+env!
            perms.decide("env", true);
            PCHECK(perms.granted("env"));
            PCHECK(!perms.checkFs("/proc/self/mem", false, false).empty());
            PCHECK(!perms.checkFs("/proc/self/mem", true, false).empty());
            PCHECK(!perms.checkFs("/proc/" + selfPid + "/mem", false, false).empty());
            PCHECK(!perms.checkFs("/proc/thread-self/mem", false, false).empty());
            PCHECK(!perms.checkFs("/proc/" + selfPid + "/task/" + selfPid + "/mem", false, false).empty());
            // Writing to /proc/self/* is ALWAYS refused even with files+env!
            PCHECK(!perms.checkFs("/proc/self/oom_score_adj", true, false).empty());
            PCHECK(!perms.checkFs("/proc/" + selfPid + "/oom_score_adj", true, false).empty());
            // Symlink to /proc/self/mem inside appData must STILL be refused!
            const fs::path memLink = appData / "proc_mem_link";
            fs::remove(memLink, ec);
            fs::create_symlink("/proc/self/mem", memLink, ec);
            PCHECK(!ec);
            PCHECK(!perms.checkFs(memLink.string(), false, false).empty());
            PCHECK(!perms.checkFs(memLink.string(), true, false).empty());

            // /proc/self/environ is gated strictly on `env` (allowed now, denied once revoked even though `files` is granted!).
            PCHECK(perms.checkFs("/proc/self/environ", false, false).empty());
            perms.decide("env", false);
            const std::string envRefusal = perms.checkFs("/proc/self/environ", false, false);
            PCHECK(!envRefusal.empty());
            PCHECK(envRefusal.rfind(bronze::embed::kPermissionRevokedPrefix, 0) == 0);
            const std::string envVarRefusal = perms.checkEnvRead("GITHUB_TOKEN", false);
            PCHECK(envVarRefusal.rfind(bronze::embed::kPermissionRevokedPrefix, 0) == 0);
#endif
            ++checksRun;
        }

        // --------------------------------------------------------------------
        // 6. Worker thread, Asker states, ownsConfChange & compartment routing
        // --------------------------------------------------------------------
        {
            const auto s6 = makeSectionSetup("s6", {"net", "mic"}, {});
            engine::AppPermissions perms;
            perms.configure(s6);

            int askerCalls = 0;
            engine::AppPermissions::AskAnswer nextAnswer = engine::AppPermissions::AskAnswer::Pending;
            perms.setAsker([&](std::string_view, const std::string&, const std::string&) {
                ++askerCalls;
                return nextAnswer;
            });

            // Off-main-thread Worker MUST NOT invoke Asker and MUST refuse undecided cap!
            std::string workerRefusal;
            std::thread worker([&]() { workerRefusal = perms.use("net", "worker fetch", true); });
            worker.join();
            PCHECK(!workerRefusal.empty());
            PCHECK(askerCalls == 0);
            PCHECK(perms.state("net") == engine::GrantState::Undecided);

            // Main thread Pending -> asks, refuses, keeps Undecided!
            PCHECK(!perms.use("net", "fetch", true).empty());
            PCHECK(askerCalls == 1);
            PCHECK(perms.state("net") == engine::GrantState::Undecided);

            // Main thread Allow -> asks, grants, caches decision!
            nextAnswer = engine::AppPermissions::AskAnswer::Allow;
            PCHECK(perms.use("net", "fetch", true).empty());
            PCHECK(askerCalls == 2);
            PCHECK(perms.granted("net"));
            // Subsequent use does NOT re-ask.
            PCHECK(perms.use("net", "fetch2", true).empty());
            PCHECK(askerCalls == 2);

            // Main thread Deny -> refuses and keeps nothing; the app's own retry is
            // refused unasked, and once the person has pressed something it asks again.
            nextAnswer = engine::AppPermissions::AskAnswer::Deny;
            PCHECK(!perms.use("mic", "mic", true).empty());
            PCHECK(askerCalls == 3);
            PCHECK(perms.state("mic") == engine::GrantState::Undecided);
            PCHECK(!perms.use("mic", "mic2", true).empty());
            PCHECK(askerCalls == 3);
            engine::notePersonActed();
            PCHECK(!perms.use("mic", "mic3", true).empty());
            PCHECK(askerCalls == 4);
            nextAnswer = engine::AppPermissions::AskAnswer::Allow;
            engine::notePersonActed();
            PCHECK(perms.use("mic", "mic4", true).empty());
            PCHECK(askerCalls == 5);
            PCHECK(perms.granted("mic"));

            // ownsConfChange exact prefix/dot/verb boundary checks.
            PCHECK(perms.ownsConfChange("set " + s6.appId + ".theme"));
            PCHECK(perms.ownsConfChange("reset " + s6.appId + ".theme.dark"));
            PCHECK(!perms.ownsConfChange("set " + s6.appId + "2.theme"));
            PCHECK(!perms.ownsConfChange("set " + s6.appId));
            PCHECK(!perms.ownsConfChange("delete " + s6.appId + ".theme"));
            PCHECK(!perms.ownsConfChange("set other.app.theme"));

            // Compartment resolver routing isolation (distinct appDirs -> distinct grant-store identities!).
            engine::AppPermissions compA, compB;
            compA.configure(makeSectionSetup("comp_a", {"net"}, {"net"}));
            compB.configure(makeSectionSetup("comp_b", {"net"}, {}));
            {
                ScopedResolverReset resetResolver;
                engine::setPermissionsResolver(&testCompartmentResolver);
                gActiveCompartment = &compA;
                PCHECK(&engine::appPermissions() == &compA);
                PCHECK(engine::appPermissions().granted("net"));
                gActiveCompartment = &compB;
                PCHECK(&engine::appPermissions() == &compB);
                PCHECK(!engine::appPermissions().granted("net"));
                gActiveCompartment = nullptr;
                PCHECK(&engine::appPermissions() == &engine::processPermissions());
            }

            // Cross-platform verification of Windows special-prefix normalizer
            // (covering forward, backward, and mixed slashes for \\?\, \??\, UNC, and \\.\).
            {
                auto norm = [](std::string s, bool& okOut) {
                    okOut = engine::detail::normalizeWinPrefix(s);
                    return s;
                };
                bool ok = false;
                PCHECK(norm("\\\\?\\C:\\Users\\me\\grants.json", ok) == "C:\\Users\\me\\grants.json" && ok);
                PCHECK(norm("//?/C:/Users/me/grants.json", ok) == "C:/Users/me/grants.json" && ok);
                PCHECK(norm("\\??\\C:\\secret", ok) == "C:\\secret" && ok);
                PCHECK(norm("/?""?/C:/secret", ok) == "C:/secret" && ok);
                PCHECK(norm("\\\\?\\UNC\\srv\\share\\f.txt", ok) == "\\\\srv\\share\\f.txt" && ok);
                PCHECK(norm("//?/unc/srv/share/f.txt", ok) == "\\\\srv/share/f.txt" && ok);
                PCHECK(norm("/?""?/UNC/srv/share/f.txt", ok) == "\\\\srv/share/f.txt" && ok);
                PCHECK(norm("\\\\?\\C:/mixed/path", ok) == "C:/mixed/path" && ok);
                // Device namespace & opaque NT paths MUST fail closed!
                (void)norm("\\\\.\\PhysicalDrive0", ok);
                PCHECK(!ok);
                (void)norm("//./C:/Users/me/grants.json", ok);
                PCHECK(!ok);
                (void)norm("\\\\?\\Volume{1234}\\secret", ok);
                PCHECK(!ok);
                (void)norm("/?""?/GLOBALROOT/Device/Harddisk0", ok);
                PCHECK(!ok);
            }
            ++checksRun;
        }
    }

#ifdef _WIN32
    PCHECK(checksRun == 5);
#else
    PCHECK(checksRun == 6);
#endif
    std::cout << "  verified " << checksRun
              << " real AppPermissions security-isolation suites (symlink/cache/protected/NUL/lockdown/powerbox/proc/worker/compartment)\n";
    return gPermFailures;
}

}  // namespace bro::perm_conformance
