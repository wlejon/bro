#include "engine/app_permissions.h"
#include "engine/app_permissions_internal.h"

#include "engine/capabilities.h"
#include "engine/install_record.h"
#include "platform/dialogs.h"
#include "platform/desktop_platform.h"
#include "platform/permission_prompts.h"
#include "util/exe_dir.h"
#include "util/log.h"
#include "util/main_loop_wake.h"

#include "embed/embed_access.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace bro::engine {

namespace fs = std::filesystem;
using detail::canonicalDisplay;
using detail::checkedPath;
using detail::clearDirCache;
using detail::forgetDirsUnder;
using detail::homeDir;
using detail::procEntry;
using detail::protectedCompareForm;
using detail::u8path;
using detail::u8str;

namespace {

// Where a person changes an answer they gave: the preferences' Privacy panel.
#ifdef __APPLE__
constexpr const char* kWhereToChange = "You can change it in Preferences, under Privacy (Cmd+, in most apps).";
#else
constexpr const char* kWhereToChange = "You can change it in Preferences, under Privacy (Ctrl+, in most apps).";
#endif

// How often the person has pressed something (notePersonActed).
std::atomic<uint64_t> g_personActs{0};

double epochMs() {
    return static_cast<double>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
}

bool contains(const std::vector<std::string>& list, std::string_view s) {
    return std::find(list.begin(), list.end(), s) != list.end();
}

void addRoot(std::vector<std::string>& roots, const std::string& path) {
    if (path.empty()) return;
    const std::string c = canonicalPath(path);
    if (!c.empty() && !contains(roots, c)) roots.push_back(c);
}

}  // namespace

AppPermissions& processPermissions() {
    static AppPermissions s;
    return s;
}

namespace {
std::atomic<PermissionsResolver> g_permissionsResolver{nullptr};
}

void setPermissionsResolver(PermissionsResolver resolver) {
    g_permissionsResolver.store(resolver, std::memory_order_release);
}

AppPermissions& appPermissions() {
    if (PermissionsResolver r = g_permissionsResolver.load(std::memory_order_acquire))
        if (AppPermissions* p = r()) return *p;
    return processPermissions();
}

namespace {

// A Worker's use of an undecided capability, waiting for the main thread to
// ask the user. Its fields are written under g_askMu.
struct WaitingAsk {
    AppPermissions* who = nullptr;
    std::shared_ptr<AppPermissions> keep;   // `who`, when an appview's own
    std::string cap, what;
    std::optional<std::string> answer;
};
std::mutex g_askMu;
std::condition_variable g_askCv;
std::vector<std::shared_ptr<WaitingAsk>> g_asks;

struct AskingThread {
    std::function<bool()> stopped;
    std::shared_ptr<AppPermissions> grants;
};
thread_local AskingThread t_asking;

// The main thread's answer to this thread's use of `cap` (what use() gives
// there); nothing when this thread may not wait for one, or was stopped.
std::optional<std::string> askOnMainThread(AppPermissions& who, std::string_view cap, const std::string& what) {
    if (!t_asking.stopped || t_asking.stopped()) return std::nullopt;
    auto ask = std::make_shared<WaitingAsk>();
    ask->who = &who;
    ask->keep = t_asking.grants;
    ask->cap = std::string(cap);
    ask->what = what;
    std::unique_lock<std::mutex> lock(g_askMu);
    g_asks.push_back(ask);
    lock.unlock();
    util::wakeMainLoop();
    lock.lock();
    // The wait is bounded so that a stop, which has no hand in this queue, is seen.
    while (!ask->answer && !t_asking.stopped()) g_askCv.wait_for(lock, std::chrono::milliseconds(20));
    std::erase(g_asks, ask);
    return ask->answer;
}

}  // namespace

void setThreadMayAsk(std::function<bool()> stopped, std::shared_ptr<AppPermissions> grants) {
    t_asking.stopped = std::move(stopped);
    t_asking.grants = std::move(grants);
}

void answerWaitingAsks() {
    // A prompt runs a loop of its own, which may come by here again.
    static bool answering = false;
    if (answering) return;
    answering = true;
    for (;;) {
        std::shared_ptr<WaitingAsk> ask;
        {
            std::lock_guard<std::mutex> lock(g_askMu);
            if (g_asks.empty()) break;
            ask = g_asks.front();
            g_asks.erase(g_asks.begin());
        }
        std::string answer = ask->who->use(ask->cap, ask->what);
        {
            std::lock_guard<std::mutex> lock(g_askMu);
            ask->answer = std::move(answer);
        }
        g_askCv.notify_all();
    }
    answering = false;
}

AppPermissions::StoreStamp AppPermissions::stampStore() {
    StoreStamp s;
    std::error_code ec;
    const fs::path file = u8path(grantStorePath());
    const auto t = fs::last_write_time(file, ec);
    s.mtime = ec ? -1 : static_cast<long long>(t.time_since_epoch().count());
    const auto size = fs::file_size(file, ec);
    s.size = ec ? -1 : static_cast<long long>(size);
    return s;
}

void AppPermissions::applyStore(const GrantStoreData& store, const StoreStamp& stamp) {
    decisions_.clear();
    picked_.clear();
    devMode_ = store.devMode;
    if (auto it = store.apps.find(identity_); it != store.apps.end()) {
        decisions_ = it->second.decisions;
        for (const std::string& p : it->second.picked) addRoot(picked_, p);
    }
    store_ = stamp;
}

void AppPermissions::configure(const PermissionsSetup& setup) {
    // An installed app's grants are for the content that was installed
    // (install_record.h): a stat of each file, and a hash only if one moved.
    std::string identity = appIdentityFor(setup.appDir);
    std::string installedDir = setup.appDir;
    if (identity.rfind("path:", 0) == 0 && isValidAppId(setup.appId)) {
        // A --link install's folder is a symlink in the install root, and the
        // launcher may have resolved it to the checkout it points at (realpath
        // on POSIX): that checkout is the linked install.
        const std::string link = findInstalledApp(setup.appId);
        std::error_code ec;
        if (!link.empty() && fs::is_symlink(u8path(link), ec)) {
            const std::string cLink = canonicalPath(link);
            const std::string cApp = canonicalPath(setup.appDir);
            if (!cLink.empty() && cLink == cApp) {
                identity = "install:" + setup.appId;
                installedDir = link;
            }
        }
    }
    std::string installHash;
    if (identity.rfind("install:", 0) == 0) {
        const InstallCheck check = checkInstall(installedDir);
        installHash = check.hash;
        LOG_INFO("permissions: install record of %s: %s%s (%.2f ms)", identity.c_str(),
                 !check.recorded ? "none" : check.matches ? "matches" : "DIFFERS",
                 check.hashed ? ", content hashed" : "", check.ms);
        std::string err;
        updateGrantStore([&](GrantStoreData& data) {
            auto it = data.apps.find(identity);
            if (it == data.apps.end() || it->second.installHash == installHash) return;
            AppGrantRecord& rec = it->second;
            if (!rec.decisions.empty() || !rec.picked.empty())
                LOG_WARN("permissions: %s is not what its permissions were decided for (installed %s, decided "
                         "for %s): it asks again",
                         identity.c_str(), installHash.c_str(),
                         rec.installHash.empty() ? "(unknown)" : rec.installHash.c_str());
            rec.decisions.clear();
            rec.picked.clear();
            rec.installHash = installHash;
        }, &err);
    }

    // Stamped before it is read: a change landing after the stamp is a change
    // the next poll sees (storeChanged).
    StoreStamp stamp = stampStore();
    bool readOk = true;
    const GrantStoreData store = loadGrantStore(&readOk);
    if (!readOk) stamp = StoreStamp{};  // read again at the first poll
    clearDirCache();
    std::lock_guard<std::mutex> lock(mu_);
    lockedDenied_ = false;
    mainThread_ = std::this_thread::get_id();
    appDir_ = setup.appDir;
    appId_ = setup.appId;
    appName_ = setup.appName.empty() ? setup.appId : setup.appName;
    identity_ = identity;
    installHash_ = installHash;
    declared_ = setup.declared;
    hostGrants_.clear();
    for (const std::string& g : setup.hostGrants) {
        if (g == "declared") {
            for (const std::string& d : declared_)
                if (!contains(hostGrants_, d)) hostGrants_.push_back(d);
        } else if (findCapability(g)) {
            if (!contains(hostGrants_, g)) hostGrants_.push_back(g);
        } else {
            LOG_ERROR("permissions: the host grants \"%s\", which is not a capability (they are: %s)",
                      g.c_str(), capabilityNameList().c_str());
        }
    }
    if (!setup.appDir.empty()) {
        const std::string target = canonicalPath(setup.appDir);
        const fs::path res = u8path(util::engineResourceDir());
        bool isBuiltInProjects = false;
        if (!target.empty()) {
            for (const fs::path& base : {res, res.parent_path(), res.parent_path().parent_path()}) {
                std::error_code ec;
                const fs::path cand = base / "system" / "projects";
                if (fs::is_directory(cand, ec) && canonicalPath(u8str(cand)) == target) {
                    isBuiltInProjects = true;
                    break;
                }
            }
        }
        if (isBuiltInProjects) {
            for (const char* cap : {"files", "spawn"})
                if (!contains(hostGrants_, cap)) hostGrants_.push_back(cap);
            std::error_code dirEc;
            fs::create_directories(u8path(grantStorePath()).parent_path(), dirEc);
        }
    }
    applyStore(store, stamp);
    everGranted_.clear();
    refusedAt_.clear();
    lastUsed_.clear();

    const std::string rawHome = setup.hasHomeDir ? setup.homeDir : detail::homeDir();
    home_ = rawHome.empty() ? std::string() : canonicalPath(rawHome);
    writeRoots_.clear();
    readRoots_.clear();
    protected_.clear();
    derived_.clear();
    std::error_code ec;
    const std::string temp = u8str(fs::temp_directory_path(ec));
    for (const std::string& d : {setup.dirs.config, setup.dirs.data, setup.dirs.cache, setup.dirs.logDir, setup.dirs.shared, temp})
        addRoot(writeRoots_, d);
    readRoots_ = writeRoots_;
    addRoot(readRoots_, setup.appDir);
    addRoot(readRoots_, util::engineResourceDir());
    addRoot(readRoots_, util::engineDir());
    for (const std::string& r : setup.readRoots) addRoot(readRoots_, r);
    // bro's own state: what decides every app's powers, and the code other
    // apps (with other powers) run from.
    // The grant store's file and its temporary siblings (grants.json.<pid>.tmp),
    // and the usage file beside it, not their whole directory: bro's config
    // directory also holds the config directories of apps without an id
    // (apps/<name>), which are theirs.
    storeFile_ = canonicalPath(grantStorePath());
    usageFile_ = canonicalPath(grantUsagePath());
    addRoot(protected_, storeFile_);
    addRoot(protected_, usageFile_);
    for (const std::string& root : installedAppRoots()) {
        addRoot(protected_, root);
        addRoot(protected_, u8str(u8path(root).parent_path() / "bin"));
    }
    addRoot(protected_, util::engineDir());
    addRoot(protected_, util::engineResourceDir());
#ifdef __linux__
    procSelf_ = "/proc/" + std::to_string(static_cast<long long>(getpid()));
#endif
    configured_ = true;

    // Said loudly: each is a grant nobody was asked for.
    std::string hostList;
    for (const std::string& g : hostGrants_) hostList += (hostList.empty() ? "" : ", ") + g;
    if (!hostList.empty())
        LOG_WARN("permissions: the host grants %s: %s", appName_.c_str(), hostList.c_str());
    if (devMode_)
        LOG_WARN("permissions: DEV MODE is on (%s): every app is granted every capability it declares "
                 "(`bro --dev-mode off` to end it)", grantStorePath().c_str());
    LOG_INFO("permissions: %s is %s", appName_.c_str(), identity_.c_str());
}

void AppPermissions::configureDenied(std::string appName) {
    std::lock_guard<std::mutex> lock(mu_);
    mainThread_ = std::this_thread::get_id();
    configured_ = true;
    lockedDenied_ = true;
    devMode_ = false;
    appName_ = appName.empty() ? std::string("(stopped)") : std::move(appName);
    appId_.clear();
    appDir_.clear();
    identity_.clear();
    installHash_.clear();
    declared_.clear();
    hostGrants_.clear();
    decisions_.clear();
    everGranted_.clear();
    writeRoots_.clear();
    readRoots_.clear();
    picked_.clear();
    protected_.clear();
    derived_.clear();
    lastUsed_.clear();
    asker_ = nullptr;
}

void AppPermissions::lockDenied() {
    std::lock_guard<std::mutex> lock(mu_);
    lockedDenied_ = true;
    asker_ = nullptr;
}

AppPermissions::Judgement AppPermissions::judge(std::string_view cap) const {
    if (lockedDenied_) return {GrantState::Denied, "the app was stopped"};
    const Capability* c = findCapability(cap);
    if (!c) return {GrantState::Denied, "there is no such capability"};
    if (contains(hostGrants_, cap)) return {GrantState::Granted, {}};
    if (c->kind == CapabilityKind::Shell)
        return {GrantState::Denied, "it is granted only by the host executable (the desktop shell), never asked for"};
    if (!contains(declared_, cap))
        return {GrantState::Denied, "its bro.json does not declare it in \"permissions\""};
    if (devMode_) return {GrantState::Granted, {}};
    auto it = decisions_.find(std::string(cap));
    if (it != decisions_.end() && it->second == Decision::Allow) return {GrantState::Granted, {}};
    const bool revoked = contains(everGranted_, cap);
    if (it != decisions_.end() && it->second == Decision::Deny)
        return {GrantState::Denied, revoked ? "it was revoked while the app ran" : "it was denied"};
    if (refusedAt_.contains(std::string(cap))) return {GrantState::Undecided, "it was denied"};
    return {GrantState::Undecided,
            revoked ? "it was revoked while the app ran (it asks again)" : "it has not been granted yet"};
}

bool AppPermissions::hostGranted(std::string_view cap) const {
    std::lock_guard<std::mutex> lock(mu_);
    return contains(hostGrants_, cap);
}

GrantState AppPermissions::state(std::string_view cap) const {
    std::lock_guard<std::mutex> lock(mu_);
    return judge(cap).state;
}

std::string AppPermissions::refusal(std::string_view cap, const std::string& what, const std::string& reason) const {
    const Capability* c = findCapability(cap);
    std::string s = appName_ + " may not " + (c ? c->summary : "do that") + " (" + std::string(cap) +
                    "): " + reason;
    if (!what.empty()) s += ", so " + what + " is refused";
    const auto decided = decisions_.find(std::string(cap));
    if (!lockedDenied_ && decided != decisions_.end() && decided->second == Decision::Deny)
        s += std::string(". ") + kWhereToChange;
    else if (!lockedDenied_ && refusedAt_.contains(std::string(cap)))
        s += ". It asks again when you next try";
    // Granted earlier in this run: the program's error is a PermissionRevoked.
    if (contains(everGranted_, cap)) return std::string(bronze::embed::kPermissionRevokedPrefix) + s;
    return s;
}

void AppPermissions::persist(std::string_view cap, Decision d) {
    const std::string capName(cap);
    std::string identity, appId, appDir, installHash;
    {
        std::lock_guard<std::mutex> lock(mu_);
        identity = identity_;
        appId = appId_;
        appDir = appDir_;
        installHash = installHash_;
    }
    std::string err;
    const bool ok = updateGrantStore([&](GrantStoreData& data) {
        AppGrantRecord& rec = data.apps[identity];
        rec.id = appId;
        rec.dir = appDir;
        rec.installHash = installHash;
        rec.decisions[capName] = d;
    }, &err);
    if (!ok) LOG_WARN("permissions: %s; the answer holds for this run only", err.c_str());
}

void AppPermissions::noteUse(std::string_view cap) {
    const std::string key(cap);
    if (!contains(everGranted_, key)) everGranted_.push_back(key);
    // A host's grant is the host's business, not the user's to review.
    if (contains(hostGrants_, cap)) return;
    auto [it, fresh] = lastUsed_.try_emplace(key, 0.0);
    it->second = epochMs();
    usagePending_ = true;
    if (fresh) usageUrgent_ = true;
}

std::string AppPermissions::use(std::string_view cap, const std::string& what, bool mayAsk) {
    std::unique_lock<std::mutex> lock(mu_);
    if (!configured_) return {};   // no app (a bare engine, a tool): nothing to protect
    Judgement j = judge(cap);
    if (j.state == GrantState::Granted) {
        noteUse(cap);
        return {};
    }
    if (j.state == GrantState::Denied) return refusal(cap, what, j.reason);
    if (!mayAsk) return refusal(cap, what, j.reason);
    // Refused a moment ago, and the person has pressed nothing since: the
    // app tries again by itself (a retry, a second Worker), which is no
    // reason to ask them again.
    if (const auto no = refusedAt_.find(std::string(cap)); no != refusedAt_.end() && no->second == g_personActs.load())
        return refusal(cap, what, j.reason);
    if (std::this_thread::get_id() != mainThread_) {
        lock.unlock();
        if (std::optional<std::string> answered = askOnMainThread(*this, cap, what)) return *answered;
        lock.lock();
        return refusal(cap, what,
                       "it has not been granted yet, and this thread cannot ask: ask on the main thread first "
                       "(bro.app.requestPermission('" + std::string(cap) + "'))");
    }
    // The dialog is modal; nothing else takes the lock meanwhile but other
    // threads' checks, which must not wait on the user. Copy fields needed
    // while unlocked so concurrent reconfig/workers cannot race on them.
    Asker asker = asker_;
    const std::string appNameCopy = appName_;
    const std::string appIdCopy = appId_;
    const std::string identityCopy = identity_;
    const std::string appDirCopy = appDir_;
    lock.unlock();
    const Capability* c = findCapability(cap);
    const std::string question = appNameCopy + " wants to " + c->summary + ".\n\n" +
                                 (what.empty() ? std::string() : "Now: " + what + "\n\n") +
                                 "If you say no, it asks again when you next try. If you allow it, it stays allowed. " +
                                 kWhereToChange;
    std::optional<bool> answer;
    bool cancelled = false;   // closed from the control socket, not by the user
    const AskAnswer hosted = asker ? asker(cap, question, what) : AskAnswer::Unhandled;
    if (hosted == AskAnswer::Allow) answer = true;
    else if (hosted == AskAnswer::Deny) answer = false;
    else if (hosted == AskAnswer::Pending) {
        lock.lock();
        return refusal(cap, what, "its host page is asking for it; try again once it is answered");
    } else {
        // The desktop shell's prompt when one serves this session (or this
        // scratch profile), else the platform's dialog. The shell answers
        // allow or deny; what is kept is kept below, for this app's own
        // identity, whoever answered.
        // A headless run (a test harness) reaches a shell only in a scratch
        // profile, where the shell is another run of the same test: never the
        // user's desktop, where nobody is waiting for it.
        platform::prompts::Question q;
        q.appName = appNameCopy;
        q.appId = appIdCopy;
        q.identity = identityCopy;
        q.dir = appDirCopy;
        q.capability = std::string(cap);
        q.what = what;
        const std::string scratch = scratchProfileHome();
        const bool mayReachShell = !scratch.empty() || !platform::desktop::isHeadless();
        switch (mayReachShell ? platform::prompts::ask(platform::prompts::endpointName(scratch), q)
                              : platform::prompts::AskResult::NoShell) {
            case platform::prompts::AskResult::Allow: answer = true; break;
            case platform::prompts::AskResult::Deny: answer = false; break;
            case platform::prompts::AskResult::NoAnswer: break;
            case platform::prompts::AskResult::NoShell:
                answer = platform::Dialogs::askPermission(question);
                cancelled = !answer && platform::Dialogs::blockingCancelRequested();
                break;
        }
    }
    lock.lock();
    // Answered in the meantime (another prompt for the same capability).
    j = judge(cap);
    if (j.state != GrantState::Undecided) {
        if (j.state == GrantState::Granted) {
            noteUse(cap);
            return {};
        }
        return refusal(cap, what, j.reason);
    }
    if (!answer) {
        // Nobody said anything: the next use asks again, a cancelled one's
        // once the person has pressed something, as after a no.
        if (cancelled) refusedAt_[std::string(cap)] = g_personActs.load();
        return refusal(cap, what, "nobody answered the prompt for it");
    }
    if (!*answer) {
        // A no is for this try and never kept; only Preferences (or the
        // command line) denies for good.
        refusedAt_[std::string(cap)] = g_personActs.load();
        LOG_INFO("permissions: %s was denied %s", appNameCopy.c_str(), std::string(cap).c_str());
        return refusal(cap, what, "it was denied");
    }
    decisions_[std::string(cap)] = Decision::Allow;
    refusedAt_.erase(std::string(cap));
    noteUse(cap);
    lock.unlock();
    persist(cap, Decision::Allow);
    LOG_INFO("permissions: %s was granted %s", appNameCopy.c_str(), std::string(cap).c_str());
    return {};
}

void notePersonActed() { g_personActs.fetch_add(1); }

void AppPermissions::setAsker(Asker asker) {
    std::lock_guard<std::mutex> lock(mu_);
    asker_ = std::move(asker);
}

void AppPermissions::decide(std::string_view cap, bool allow) {
    const std::string capName(cap);
    std::string appNameCopy;
    bool wasGranted = false;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const Capability* c = findCapability(cap);
        if (!configured_ || lockedDenied_ || !c || c->kind == CapabilityKind::Shell || !contains(declared_, cap)) return;
        wasGranted = judge(cap).state == GrantState::Granted;
        if (allow) {
            decisions_[capName] = Decision::Allow;
            refusedAt_.erase(capName);
        } else {
            // A no, as a dialog's: it takes back an allow and asks again; a
            // denial made in Preferences stays one.
            if (const auto it = decisions_.find(capName); it != decisions_.end() && it->second == Decision::Allow)
                decisions_.erase(it);
            refusedAt_[capName] = g_personActs.load();
            if (wasGranted && !contains(everGranted_, cap)) everGranted_.push_back(capName);
        }
        appNameCopy = appName_;
    }
    clearDirCache();
    if (allow) persist(cap, Decision::Allow);
    else if (wasGranted) persist(cap, Decision::Undecided);
    LOG_INFO("permissions: %s %s %s (its host page asked)", appNameCopy.c_str(), allow ? "was granted" : "was denied",
             std::string(cap).c_str());
}

bool AppPermissions::request(std::string_view cap) {
    if (state(cap) == GrantState::Undecided) use(cap, {});
    return granted(cap);
}

bool AppPermissions::underAny(const std::string& p, const std::vector<std::string>& roots) const {
    for (const std::string& r : roots)
        if (pathWithin(p, r)) return true;
    return false;
}

std::string AppPermissions::checkFs(const std::string& path, bool write, bool mayAsk) {
    // Reject embedded NUL bytes unconditionally: POSIX syscalls truncate at '\0',
    // which would otherwise allow a path like "/granted/dir/..\0" to bypass
    // path resolution and escape the granted root.
    if (path.find('\0') != std::string::npos) {
        std::lock_guard<std::mutex> lock(mu_);
        return refusal("files", path, "path contains an embedded NUL byte");
    }
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (lockedDenied_) return refusal("files", path, "the app was stopped");
        if (!configured_) return {};
    }
    // Resolved outside the lock: no filesystem call is made holding it.
    bool resolveOk = true;
    const std::string p = checkedPath(path, &resolveOk);
    if (!resolveOk || p.empty()) {
        std::lock_guard<std::mutex> lock(mu_);
        return refusal("files", path, "path could not be canonicalized safely");
    }
    // What this write replaces is resolved afresh from now on.
    if (write) forgetDirsUnder(p);
    {
        std::lock_guard<std::mutex> lock(mu_);
        // Linux's view of processes as files: this process's own memory and
        // state are bro's (they hold every app's secrets in a shell, and
        // writing them is running any code); any process's environment is
        // `env`'s, the same as process.env.
        std::string pid, entry;
        if (procEntry(p, pid, entry)) {
            const bool self = pid == "self" || pid == "thread-self" || "/proc/" + pid == procSelf_;
            std::string_view sub = entry;
            if (sub.rfind("task/", 0) == 0) {
                const size_t slash = sub.find('/', 5);
                sub = (slash == std::string_view::npos) ? std::string_view() : sub.substr(slash + 1);
            }
            const bool memory = sub == "mem";
            const bool magicLink = sub == "fd" || sub.rfind("fd/", 0) == 0 ||
                                   sub == "map_files" || sub.rfind("map_files/", 0) == 0 ||
                                   sub == "root" || sub.rfind("root/", 0) == 0 ||
                                   sub == "cwd" || sub.rfind("cwd/", 0) == 0 ||
                                   sub == "exe";
            if (write && self)
                return appName_ + " may not write " + p + ": it is this process's own state, which no app writes";
            if (memory || magicLink)
                return appName_ + (write ? " may not write " : " may not read ") + p +
                       ": a process's memory and file descriptors are never an app's to access";
        }
        if (write) {
            const std::string pCmp = protectedCompareForm(p);
            const std::string storeCmp = protectedCompareForm(storeFile_);
            const std::string usageCmp = protectedCompareForm(usageFile_);
            const bool storeSibling =
                (!storeCmp.empty() && pCmp.compare(0, storeCmp.size(), storeCmp) == 0) ||
                (!usageCmp.empty() && pCmp.compare(0, usageCmp.size(), usageCmp) == 0);
            for (const std::string& r : protected_) {
                const std::string rCmp = protectedCompareForm(r);
                // Within one, or above one (removing or renaming an ancestor
                // takes it along).
                if (storeSibling || pathWithin(pCmp, rCmp) || pathWithin(rCmp, pCmp))
                    return appName_ + " may not write " + canonicalDisplay(path) +
                           ": it is bro's own state (grants, installed apps or the engine), which no app writes";
            }
            if (underAny(p, writeRoots_) || underAny(p, picked_)) return {};
        } else {
            std::string pid2, entry2;
            const bool environFile =
                procEntry(p, pid2, entry2) && (entry2 == "environ" || entry2.ends_with("/environ"));
            if (!environFile) {
                if (!home_.empty() && !pathWithin(p, home_)) return {};
                if (underAny(p, readRoots_) || underAny(p, picked_) || derived_.count(p)) return {};
            }
        }
    }
    {
        std::string pid, entry;
        if (!write && procEntry(p, pid, entry) && (entry == "environ" || entry.ends_with("/environ")))
            return use("env", "read " + p, mayAsk);
    }
    const std::string what = std::string(write ? "writing " : "reading ") + canonicalDisplay(path);
    const std::string refused = use("files", what, mayAsk);
    if (refused.empty()) return {};
    return refused + (write ? " (without it an app writes only its own folders, the temp folder and files "
                              "picked in a dialog)"
                            : " (without it an app reads only its own folders and files picked in a dialog "
                              "in your home folder)");
}

bool AppPermissions::ownsConfChange(std::string_view subject) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (lockedDenied_ || appId_.empty()) return false;
    for (std::string_view verb : {std::string_view("set "), std::string_view("reset ")}) {
        if (subject.substr(0, verb.size()) != verb) continue;
        const std::string_view rest = subject.substr(verb.size());
        if (rest.size() > appId_.size() && rest.substr(0, appId_.size()) == appId_ && rest[appId_.size()] == '.')
            return true;
    }
    return false;
}

std::string AppPermissions::checkEnvRead(const std::string& name, bool mayAsk) {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (lockedDenied_) {
            return refusal("env",
                           name.empty() ? std::string("list the environment variables") : "read $" + name,
                           "the app was stopped");
        }
    }
    if (!name.empty() && envAlwaysVisible(name)) return {};
    return use("env", name.empty() ? std::string("list the environment variables") : "read $" + name, mayAsk);
}

std::string AppPermissions::checkEnvWrite(const std::string& name) {
    // Even a variable every app may read: changing where the standard folders
    // are, or PATH, changes what bro itself and every library in the process
    // find.
    return use("env", "set $" + name, /*mayAsk=*/false);
}

void AppPermissions::grantPicked(const std::vector<std::string>& paths) {
    std::vector<std::string> added;
    std::string identity, appId, appDir, installHash;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!configured_ || lockedDenied_) return;
        identity = identity_;
        appId = appId_;
        appDir = appDir_;
        installHash = installHash_;
        for (const std::string& path : paths) {
            if (path.empty()) continue;
            const std::string c = canonicalPath(path);
            if (c.empty() || contains(picked_, c)) continue;
            picked_.push_back(c);
            added.push_back(canonicalDisplay(path));
        }
    }
    if (added.empty()) return;
    std::string err;
    const bool ok = updateGrantStore([&](GrantStoreData& data) {
        AppGrantRecord& rec = data.apps[identity];
        rec.id = appId;
        rec.dir = appDir;
        rec.installHash = installHash;
        for (const std::string& a : added)
            if (!contains(rec.picked, a)) rec.picked.push_back(a);
    }, &err);
    // Our own write is read back at the next poll like anyone's (stamping it
    // here could pass over another process's write landing just after), and
    // changes nothing.
    if (!ok) LOG_WARN("permissions: %s; the picked files are the app's for this run only", err.c_str());
}

void AppPermissions::grantDerivedRead(const std::string& path) {
    if (path.empty()) return;
    bool ok = true;
    const std::string p = checkedPath(path, &ok);  // as checkFs compares it
    if (!ok || p.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    if (configured_ && !lockedDenied_) derived_.insert(p);
}

bool AppPermissions::storeChanged() {
    const StoreStamp now = stampStore();
    std::lock_guard<std::mutex> lock(mu_);
    return configured_ && !lockedDenied_ && (now.mtime != store_.mtime || now.size != store_.size);
}

bool AppPermissions::reload() {
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (lockedDenied_) return false;
    }
    // Stamped before it is read (see configure); a store caught mid-replace
    // is read again at the next poll, the copy in hand kept meanwhile.
    const StoreStamp stamp = stampStore();
    bool readOk = true;
    const GrantStoreData store = loadGrantStore(&readOk);
    if (!readOk) return false;
    clearDirCache();
    std::lock_guard<std::mutex> lock(mu_);
    if (!configured_) return false;
    // What every capability and the picked paths were, to say what changed.
    std::vector<std::string> all = declared_;
    std::map<std::string, GrantState> before;
    for (const std::string& cap : all) before[cap] = judge(cap).state;
    const std::vector<std::string> pickedBefore = picked_;
    applyStore(store, stamp);
    bool changed = picked_ != pickedBefore;
    for (const std::string& cap : all) {
        const GrantState now = judge(cap).state;
        if (now == before[cap]) continue;
        changed = true;
        if (before[cap] == GrantState::Granted) {
            if (!contains(everGranted_, cap)) everGranted_.push_back(cap);
            LOG_WARN("permissions: %s's %s was revoked while it runs", appName_.c_str(), cap.c_str());
        } else if (now == GrantState::Granted) {
            LOG_INFO("permissions: %s was granted %s while it runs", appName_.c_str(), cap.c_str());
        }
    }
    return changed;
}

void AppPermissions::installChanged(const std::string& actualHash) {
    std::string identity;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!configured_ || lockedDenied_ || actualHash == installHash_) return;
        LOG_WARN("permissions: %s's installed files are not what was installed (%s, recorded %s): "
                 "its permissions are taken back and it asks again",
                 appName_.c_str(), actualHash.c_str(), installHash_.c_str());
        // Always revoke in memory immediately (even if persisting the cleared store fails
        // due to a read-only filesystem or disk error), recording previously granted
        // capabilities in everGranted_ so subsequent uses report PermissionRevoked.
        for (const std::string& cap : declared_) {
            if (judge(cap).state == GrantState::Granted && !contains(everGranted_, cap)) {
                everGranted_.push_back(cap);
            }
        }
        decisions_.clear();
        picked_.clear();
        derived_.clear();
        installHash_ = actualHash;
        identity = identity_;
    }
    clearDirCache();
    std::string err;
    const bool persisted = updateGrantStore([&](GrantStoreData& data) {
        auto it = data.apps.find(identity);
        if (it == data.apps.end()) return;
        it->second.decisions.clear();
        it->second.picked.clear();
        it->second.installHash = actualHash;
    }, &err);
    if (persisted) {
        reload();
    } else {
        LOG_WARN("permissions: failed to persist revocation after installChanged (%s); "
                 "permissions remain revoked in memory for this run",
                 err.c_str());
    }
}

void AppPermissions::flushUsage(bool force, double minIntervalMs) {
    std::map<std::string, double> pending;
    std::string identity;
    {
        std::lock_guard<std::mutex> lock(mu_);
        if (!configured_ || !usagePending_) return;
        const double now = epochMs();
        if (!force && !usageUrgent_ && now - usageWrittenAt_ < minIntervalMs) return;
        pending = lastUsed_;
        identity = identity_;
        usagePending_ = usageUrgent_ = false;
        usageWrittenAt_ = now;
    }
    std::string err;
    if (!mergeGrantUsage(identity, pending, &err)) LOG_WARN("permissions: last use not recorded: %s", err.c_str());
}

PermissionsReport AppPermissions::report() const {
    std::lock_guard<std::mutex> lock(mu_);
    PermissionsReport r;
    r.declared = declared_;
    // Every capability the app has or could have: the declared ones and the
    // host's grants.
    std::vector<std::string> all = declared_;
    for (const std::string& g : hostGrants_)
        if (!contains(all, g)) all.push_back(g);
    for (const std::string& cap : all) {
        switch (judge(cap).state) {
            case GrantState::Granted: r.granted.push_back(cap); break;
            case GrantState::Denied: r.denied.push_back(cap); break;
            case GrantState::Undecided: r.undecided.push_back(cap); break;
        }
    }
    return r;
}

}  // namespace bro::engine
