#include "engine/update_fetch.h"

#include "api/download_core.h"
#include "util/log.h"

#include <fstream>
#include <sstream>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace bro::engine {

namespace fs = std::filesystem;

namespace {

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string u8str(const fs::path& p) {
    const std::u8string u = p.u8string();
    return {u.begin(), u.end()};
}

}  // namespace

#ifdef _WIN32
bool HeldFile::hold(const fs::path& path, bool alone) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, alone ? 0 : FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    h_ = h;
    return true;
}
HeldFile::~HeldFile() {
    if (h_) CloseHandle(h_);
}
#else
bool HeldFile::hold(const fs::path& path, bool alone) {
    fd_ = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    return fd_ >= 0 && flock(fd_, (alone ? LOCK_EX : LOCK_SH) | LOCK_NB) == 0;
}
HeldFile::~HeldFile() {
    if (fd_ >= 0) close(fd_);
}
#endif

bool UpdateFetch::file(const std::string& url, const fs::path& to, uint64_t size, const std::string& sha256,
                       const std::function<void(uint64_t)>& done, std::string& error) const {
    brokit::api::DownloadSpec spec;
    spec.url = url;
    spec.dest = u8str(to);
    spec.sha256 = sha256;
    if (!sha256.empty()) spec.size = static_cast<int64_t>(size);
    else spec.resume = false;
    spec.retries = 2;
    spec.userAgent = "bro-update";
    brokit::api::FileDownload d(spec);
    while (!d.waitFor(100)) {
        if (stopped()) return false;
        if (done) done(d.snapshot().done);
    }
    const auto end = d.snapshot();
    if (end.state == brokit::api::FileDownload::State::Done) return true;
    error = end.error.empty() ? "the download ended" : end.error;
    return false;
}

bool UpdateFetch::list(UpdateList& out, std::string& error) const {
    const fs::path at = versions / "update.json";
    if (!file(source.url + "update.json", at, 0, {}, nullptr, error)) return false;
    std::ostringstream text;
    {
        std::ifstream f(at, std::ios::binary);
        text << f.rdbuf();
    }
    std::error_code ec;
    fs::remove(at, ec);
    return openUpdateList(text.str(), source, out, error);
}

// A file that is there already and right (an earlier try's) stays, one that
// `have` has the same is linked or copied, and the rest is fetched.
bool UpdateFetch::bring(const UpdateList& list, const fs::path& part, std::string& error) const {
    std::error_code ec;
    auto same = [](const fs::path& p, const UpdateFile& f) {
        std::error_code e;
        return fs::is_regular_file(p, e) && fs::file_size(p, e) == f.size && !e && hashFile(p) == f.sha256;
    };
    std::vector<const UpdateFile*> wanted;
    uint64_t total = 0;
    for (const UpdateFile& f : list.files) {
        if (stopped()) return false;
        const fs::path to = part / u8path(f.path);
        if (same(to, f)) continue;
        fs::create_directories(to.parent_path(), ec);
        fs::remove(to, ec);
        const fs::path old = have / u8path(f.path);
        if (!have.empty() && same(old, f)) {
            fs::create_hard_link(old, to, ec);
            if (ec) fs::copy_file(old, to, ec);
            if (!ec) continue;
        }
        wanted.push_back(&f);
        total += f.packedSize;
    }
    progress(0, total);
    LOG_INFO("update: fetching %zu of %zu files of %s, %.1f MB", wanted.size(), list.files.size(), list.app.c_str(),
             static_cast<double>(total) / 1e6);
    uint64_t before = 0;
    fs::path packs = part;
    packs.replace_extension(".packed");
    fs::create_directories(packs, ec);
    for (const UpdateFile* f : wanted) {
        const fs::path packed = packs / u8path(f->sha256 + ".z");
        if (!file(source.url + "files/" + f->sha256 + ".z", packed, f->packedSize, f->packedSha256,
                  [&](uint64_t done) { progress(before + done, total); }, error))
            return false;
        const bool good = unpackFile(packed, part / u8path(f->path), *f, stopped, error);
        fs::remove(packed, ec);
        if (!good) return false;
        before += f->packedSize;
        progress(before, total);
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

bool UpdateFetch::version(const UpdateList& list, const std::string& needs, std::string& error) const {
    std::error_code ec;
    const std::string name = std::to_string(list.number);
    const fs::path part = versions / (name + ".part");
    fs::create_directories(part, ec);
    if (ec) {
        error = "cannot write the folder of versions: " + ec.message();
        return false;
    }
    if (!bring(list, part, error)) return false;
    if (!needs.empty() && !fs::is_regular_file(part / u8path(needs), ec)) {
        error = "the newer version has no " + needs;
        return false;
    }
    fs::rename(part, versions / name, ec);
    if (ec) error = "cannot name the newer version: " + ec.message();
    return !ec;
}

void sweepVersions(const fs::path& versions, uint64_t self, const UpdateState& state) {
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
        const size_t dot = name.find('.');
        const uint64_t n = updateNumberOf(name.substr(0, dot));
        if (!n) continue;
        fs::path gone = d;
        if (dot == std::string::npos) {
            if (n == self || n == before || n == state.ready || n == state.current) continue;
            // Whole or not at all: a folder with a file in use is not renamed.
            gone = versions / (name + ".gone");
            fs::rename(d, gone, ec);
            if (ec) continue;
        } else if (n > self && !name.ends_with(".gone")) {
            continue;  // being fetched, or to be gone on with
        }
        fs::remove_all(gone, ec);
    }
}

VersionFetchJob::VersionFetchJob(fs::path dir, UpdateSource source) : dir_(std::move(dir)), source_(std::move(source)) {
    thread_ = std::thread([this] {
        std::string error;
        try {
            run();
        } catch (const std::exception& e) {
            error = e.what();
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (!error.empty()) now_.error = error;
        now_.settled = true;
    });
}

VersionFetchJob::~VersionFetchJob() {
    stopping_ = true;
    thread_.join();
}

VersionFetchJob::Snapshot VersionFetchJob::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return now_;
}

void VersionFetchJob::run() {
    auto fail = [&](const std::string& why) {
        std::lock_guard<std::mutex> lock(mutex_);
        now_.error = why.empty() ? "stopped" : why;
    };
    UpdateFetch fetch;
    fetch.source = source_;
    fetch.versions = dir_ / kUpdateVersionsDir;
    fetch.stopped = [this] { return stopping_.load(); };
    fetch.progress = [this](uint64_t done, uint64_t total) {
        std::lock_guard<std::mutex> lock(mutex_);
        now_.done = done;
        now_.total = total;
    };
    std::error_code ec;
    fs::create_directories(fetch.versions, ec);
    HeldFile alone;
    if (!alone.hold(fetch.versions / "fetching.lock", true)) return fail("it is being fetched already, or its folder cannot be written");
    UpdateState state;
    readUpdateState(fetch.versions, state);  // none before the first
    if (state.current) fetch.have = fetch.versions / std::to_string(state.current);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        now_.number = state.current;
    }
    std::string error;
    UpdateList list;
    if (!fetch.list(list, error)) return fail(error);
    // An older list may be an old one sent again.
    const bool newer = list.number > state.current;
    if (newer) {
        if (!fetch.version(list, "bro.json", error)) return fail(error);
        state.current = list.number;
        if (!writeUpdateState(fetch.versions, state)) return fail("cannot write which version is the current one");
        sweepVersions(fetch.versions, state.current, state);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    now_.number = state.current;
    if (list.number == state.current) now_.version = list.version;
    now_.changed = newer;
}

}  // namespace bro::engine
