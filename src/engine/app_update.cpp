#include "engine/app_update.h"

#include "api/download_core.h"
#include "engine/app_runtime.h"
#include "engine/update_layout.h"
#include "engine/update_list.h"
#include "util/exe_dir.h"
#include "util/log.h"
#include "util/process_spawn.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <sstream>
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

// A file held open: running.lock by every running copy, shared, and
// fetching.lock by the one that fetches, alone. The system lets go of it
// however the process ends.
class HeldFile {
public:
    bool hold(const fs::path& path, bool alone) {
#ifdef _WIN32
        h_ = CreateFileW(path.c_str(), GENERIC_READ, alone ? 0 : FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
        return h_ != INVALID_HANDLE_VALUE;
#else
        (void)path, (void)alone;
        return false;  // no launcher there
#endif
    }
    ~HeldFile() {
#ifdef _WIN32
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
#endif
    }
    HeldFile() = default;
    HeldFile(const HeldFile&) = delete;
    HeldFile& operator=(const HeldFile&) = delete;

private:
#ifdef _WIN32
    HANDLE h_ = INVALID_HANDLE_VALUE;
#endif
};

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
    bool fetch(const std::string& url, const fs::path& to, uint64_t size, const std::string& sha256, uint64_t before,
               std::string& error);
    bool bring(const UpdateList& list, const fs::path& part, std::string& error);
    void sweep(const UpdateState& state);
};

// Made at launch and kept to the process's end.
Updater*& updater() {
    static Updater* u = nullptr;
    return u;
}

bool isNumberDir(const fs::path& dir) {
    return dir.parent_path().filename() == kUpdateVersionsDir && updateNumberOf(u8str(dir.filename())) != 0;
}

bool Updater::fetch(const std::string& url, const fs::path& to, uint64_t size, const std::string& sha256, uint64_t before,
                    std::string& error) {
    brokit::api::DownloadSpec spec;
    spec.url = url;
    spec.dest = u8str(to);
    spec.sha256 = sha256;
    if (!sha256.empty()) spec.size = static_cast<int64_t>(size);
    else spec.resume = false;
    spec.retries = 2;
    spec.userAgent = "bro-update";
    brokit::api::FileDownload d(spec);
    while (!d.waitFor(200)) {
        if (stopping) return false;
        if (!sha256.empty()) {
            const uint64_t done = before + d.snapshot().done;
            set([&](AppUpdateStatus& s) { s.done = done; });
        }
    }
    const auto end = d.snapshot();
    if (end.state == brokit::api::FileDownload::State::Done) return true;
    error = end.error.empty() ? "the download ended" : end.error;
    return false;
}

// Puts the version together in `part`. A file that is there already and right
// (an earlier try's) stays, one this version has the same is linked or copied,
// and the rest is fetched.
bool Updater::bring(const UpdateList& list, const fs::path& part, std::string& error) {
    std::error_code ec;
    auto same = [&](const fs::path& p, const UpdateFile& f) {
        std::error_code e;
        return fs::is_regular_file(p, e) && fs::file_size(p, e) == f.size && !e && hashFile(p) == f.sha256;
    };
    std::vector<const UpdateFile*> wanted;
    uint64_t total = 0;
    for (const UpdateFile& f : list.files) {
        if (stopping) return false;
        const fs::path to = part / u8path(f.path);
        if (same(to, f)) continue;
        fs::create_directories(to.parent_path(), ec);
        fs::remove(to, ec);
        const fs::path have = mine / u8path(f.path);
        if (same(have, f)) {
            fs::create_hard_link(have, to, ec);
            if (ec) fs::copy_file(have, to, ec);
            if (!ec) continue;
        }
        wanted.push_back(&f);
        total += f.packedSize;
    }
    set([&](AppUpdateStatus& s) {
        s.state = "downloading";
        s.done = 0;
        s.total = total;
    });
    LOG_INFO("update: fetching %zu of %zu files, %.1f MB", wanted.size(), list.files.size(), static_cast<double>(total) / 1e6);
    uint64_t done = 0;
    fs::path packs = part;
    packs.replace_extension(".packed");
    fs::create_directories(packs, ec);
    for (const UpdateFile* f : wanted) {
        const fs::path to = part / u8path(f->path), packed = packs / u8path(f->sha256 + ".z");
        if (!fetch(source.url + "files/" + f->sha256 + ".z", packed, f->packedSize, f->packedSha256, done, error)) return false;
        const bool good = unpackFile(packed, to, *f, [this] { return stopping.load(); }, error);
        fs::remove(packed, ec);
        if (!good) return false;
        done += f->packedSize;
    }
    fs::remove_all(packs, ec);
    // What an earlier try for this number left that the list does not name.
    UpdateList there;
    if (!listUpdateFiles(part, there, error)) return false;
    if (there.files.size() != list.files.size()) {
        error = "the fetched folder holds other files than the list names";
        fs::remove_all(part, ec);
        return false;
    }
    return true;
}

// Versions that nothing goes back to, and half-fetched ones. One a program
// still runs from does not go, and is tried again another time.
void Updater::sweep(const UpdateState& state) {
    const uint64_t self = updateNumberOf(u8str(mine.filename()));
    uint64_t before = 0;
    std::vector<fs::path> dirs;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(versions, ec)) {
        if (!e.is_directory(ec)) continue;
        dirs.push_back(e.path());
        const uint64_t n = updateNumberOf(u8str(e.path().filename()));
        if (n < self && n > before) before = n;
    }
    for (const fs::path& d : dirs) {
        const std::string name = u8str(d.filename());
        const uint64_t n = updateNumberOf(name);
        const uint64_t half = name.ends_with(".part") || name.ends_with(".packed") ? updateNumberOf(name.substr(0, name.find('.'))) : 0;
        if (half ? half > self
                 : !n || n == self || n == before || n == state.ready || n == state.current)
            continue;
        fs::remove_all(d, ec);
    }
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
    sweep(state);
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
    const fs::path listFile = versions / "update.json";
    if (!fetch(source.url + "update.json", listFile, 0, {}, 0, error)) return stopping ? void() : fail(error);
    std::string text;
    {
        std::ifstream f(listFile, std::ios::binary);
        std::ostringstream ss;
        ss << f.rdbuf();
        text = ss.str();
    }
    fs::remove(listFile, ec);
    UpdateList list;
    if (!openUpdateList(text, source, list, error)) return fail(error);
    // An older list may be an old one sent again: it is no news.
    if (list.number <= self || list.number <= state.refused) {
        LOG_INFO("update: nothing newer than %llu", static_cast<unsigned long long>(self));
        return set([](AppUpdateStatus& s) { s.state = "current"; });
    }
    set([&](AppUpdateStatus& s) {
        s.newNumber = list.number;
        s.newVersion = list.version;
    });
    const std::string name = std::to_string(list.number);
    const fs::path part = versions / (name + ".part");
    fs::create_directories(part, ec);
    if (ec) return fail("cannot write beside the app: " + ec.message());
    if (!bring(list, part, error)) return stopping ? void() : fail(error);
    if (!fs::is_regular_file(part / u8path(exe), ec)) return fail("the newer version has no " + exe);
    fs::rename(part, versions / name, ec);
    if (ec) return fail("cannot name the newer version: " + ec.message());
    state.ready = list.number;
    state.tries = 0;
    if (!writeUpdateState(versions, state)) return fail("cannot write which version is ready");
    LOG_INFO("update: version %s is ready", name.c_str());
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

}  // namespace

void startAppUpdates() {
    const fs::path mine = u8path(util::executableDir()).lexically_normal();
    if (updater() || !isNumberDir(mine)) return;
    UpdateState state;
    if (!readUpdateState(mine.parent_path(), state)) return;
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
