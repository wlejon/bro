#include "engine/app_update.h"

#include "engine/app_runtime.h"
#include "engine/update_fetch.h"
#include "util/exe_dir.h"
#include "util/log.h"
#include "util/process_spawn.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace bro::engine {

namespace fs = std::filesystem;

namespace {

constexpr auto kFirstLook = std::chrono::seconds(3);  // after the first frame
constexpr auto kLookAgain = std::chrono::hours(6);

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string u8str(const fs::path& p) {
    const std::u8string u = p.u8string();
    return {u.begin(), u.end()};
}

struct Updater {
    fs::path versions;  // <root>/versions
    fs::path mine;      // <root>/versions/<number>
    std::string exe;
    UpdateSource source;
    HeldFile running;

    std::mutex mutex;
    std::condition_variable wake;
    AppUpdateStatus status;
    std::function<void()> changed;
    bool asked = false;
    std::atomic<bool> stopping{false};
    std::thread thread;

    void set(const std::function<void(AppUpdateStatus&)>& change) {
        std::function<void()> tell;
        {
            std::lock_guard<std::mutex> lock(mutex);
            change(status);
            tell = changed;
        }
        if (tell) tell();
    }
    void run();
    void look();
};

// Made at launch and kept to the process's end.
Updater*& updater() {
    static Updater* u = nullptr;
    return u;
}

bool isNumberDir(const fs::path& dir) {
    return dir.parent_path().filename() == kUpdateVersionsDir && updateNumberOf(u8str(dir.filename())) != 0;
}

void Updater::look() {
    HeldFile alone;
    std::error_code ec;
    UpdateState state;
    auto fail = [&](const std::string& why) {
        LOG_WARN("update: %s", why.c_str());
        set([&](AppUpdateStatus& s) {
            s.state = "failed";
            s.error = why;
        });
    };
    if (!alone.hold(versions / "fetching.lock", true)) return fail("another copy is fetching, or the folder cannot be written");
    const uint64_t self = updateNumberOf(u8str(mine.filename()));
    if (!readUpdateState(versions, state) || state.current != self)
        return fail("another version has been chosen");  // or the launcher still watches this one start
    sweepVersions(versions, self, state);
    if (state.ready > self) {
        set([&](AppUpdateStatus& s) {
            s.state = "ready";
            s.newNumber = state.ready;
            s.error.clear();
        });
        // (Something newer still is looked for when that one runs.)
        return;
    }
    set([](AppUpdateStatus& s) {
        s.state = "checking";
        s.error.clear();
    });
    std::string error;
    UpdateFetch fetch;
    fetch.source = source;
    fetch.versions = versions;
    fetch.have = mine;
    fetch.stopped = [this] { return stopping.load(); };
    fetch.progress = [this](uint64_t done, uint64_t total) {
        set([&](AppUpdateStatus& s) {
            s.state = "downloading";
            s.done = done;
            s.total = total;
        });
    };
    UpdateList list;
    if (!fetch.list(list, error)) return stopping ? void() : fail(error);
    // An older list may be an old one sent again: it is no news.
    if (list.number <= self || list.number <= state.refused) {
        LOG_INFO("update: nothing newer than %llu", static_cast<unsigned long long>(self));
        return set([](AppUpdateStatus& s) { s.state = "current"; });
    }
    set([&](AppUpdateStatus& s) {
        s.newNumber = list.number;
        s.newVersion = list.version;
    });
    if (!fetch.version(list, exe, error)) return stopping ? void() : fail(error);
    state.ready = list.number;
    state.tries = 0;
    if (!writeUpdateState(versions, state)) return fail("cannot write which version is ready");
    LOG_INFO("update: version %llu is ready", static_cast<unsigned long long>(list.number));
    set([](AppUpdateStatus& s) { s.state = "ready"; });
}

void Updater::run() {
    auto next = std::chrono::steady_clock::time_point::max();
    std::unique_lock<std::mutex> lock(mutex);
    while (!stopping) {
        // (Before the first frame there is nothing to wait for but to ask again.)
        if (next == std::chrono::steady_clock::time_point::max() && firstFrameMs() >= 0) next = std::chrono::steady_clock::now() + kFirstLook;
        if (asked || std::chrono::steady_clock::now() >= next) {
            asked = false;
            lock.unlock();
            try {
                look();
            } catch (const std::exception& e) {
                LOG_WARN("update: %s", e.what());
                const std::string why = e.what();
                set([&](AppUpdateStatus& s) {
                    s.state = "failed";
                    s.error = why;
                });
            }
            lock.lock();
            next = std::chrono::steady_clock::now() + kLookAgain;
            continue;
        }
        wake.wait_for(lock, std::chrono::seconds(1));
    }
}

// The state of the folder of versions this executable is the app of. Another
// executable in a version's folder, as a plain bro, is not.
bool launchedVersion(UpdateState& state) {
    const fs::path exe = u8path(util::executablePath()).lexically_normal();
    return isNumberDir(exe.parent_path()) && readUpdateState(exe.parent_path().parent_path(), state) &&
           u8str(exe.filename()) == state.exe;
}

}  // namespace

bool isLauncherVersion() {
    UpdateState state;
    return launchedVersion(state);
}

void startAppUpdates() {
    UpdateState state;
    if (updater() || !launchedVersion(state)) return;
    const fs::path mine = u8path(util::executablePath()).lexically_normal().parent_path();
    auto u = std::make_unique<Updater>();
    u->mine = mine;
    u->versions = mine.parent_path();
    u->exe = state.exe;
    u->status.number = updateNumberOf(u8str(mine.filename()));
    std::string error;
    if (!u->running.hold(u->versions / kUpdateRunningLock, false)) error = "the app's folder cannot be written";
    else if (!readUpdateSource(mine, u->source, error) && error.empty()) error = "bro.json names no updates";
    updater() = u.release();
    if (!error.empty()) {
        LOG_WARN("update: %s", error.c_str());
        updater()->status.error = error;
        return;
    }
    updater()->status.state = "idle";
    updater()->thread = std::thread([] { updater()->run(); });
}

void stopAppUpdates() {
    Updater* u = updater();
    if (!u || !u->thread.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(u->mutex);
        u->stopping = true;
        u->changed = nullptr;
    }
    u->wake.notify_all();
    u->thread.join();
}

void noteUpdateStarted() {
    Updater* u = updater();
    if (!u) return;
    std::error_code ec;
    const fs::path mark = u->mine / kUpdateStartedFile;
    if (!fs::exists(mark, ec)) std::ofstream(mark) << "yes\n";
}

AppUpdateStatus appUpdateStatus() {
    Updater* u = updater();
    if (!u) return {};
    std::lock_guard<std::mutex> lock(u->mutex);
    return u->status;
}

bool checkAppUpdate() {
    Updater* u = updater();
    if (!u || !u->thread.joinable()) return false;
    {
        std::lock_guard<std::mutex> lock(u->mutex);
        u->asked = true;
    }
    u->wake.notify_all();
    return true;
}

void onAppUpdate(std::function<void()> changed) {
    Updater* u = updater();
    if (!u) return;
    std::lock_guard<std::mutex> lock(u->mutex);
    u->changed = std::move(changed);
}

std::string appLauncherPath() {
    Updater* u = updater();
    if (!u) return {};
    const fs::path exe = u->versions.parent_path() / u8path(u->exe);
    std::error_code ec;
    return fs::is_regular_file(exe, ec) ? u8str(exe) : std::string();
}

bool relaunchThroughLauncher(const std::vector<std::string>& args, std::string& error) {
    const std::string launcher = appLauncherPath();
    if (launcher.empty()) {
        error = "this copy has no launcher";
        return false;
    }
#ifdef _WIN32
    const unsigned long pid = GetCurrentProcessId();
#else
    const long pid = getpid();
#endif
    std::vector<std::string> argv{launcher, kUpdateAfterFlag, std::to_string(pid)};
    argv.insert(argv.end(), args.begin(), args.end());
    return util::spawnDetached(argv, currentApp().cwd, error);
}

std::string withoutUpdateVersion(const std::string& dir) {
    fs::path rest;
    for (fs::path p = u8path(dir); p.has_relative_path(); p = p.parent_path()) {
        if (isNumberDir(p)) {
            UpdateState state;
            if (!readUpdateState(p.parent_path(), state)) return dir;
            const fs::path root = p.parent_path().parent_path();
            const std::u8string u = (rest.empty() ? root : root / rest).generic_u8string();
            return {u.begin(), u.end()};
        }
        rest = rest.empty() ? p.filename() : p.filename() / rest;
    }
    return dir;
}

}  // namespace bro::engine
