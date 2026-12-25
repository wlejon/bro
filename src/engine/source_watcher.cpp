#include "engine/source_watcher.h"

#include "util/asset_mounts.h"
#include "util/log.h"

#include "api/fs_watch.h"

#include <algorithm>
#include <filesystem>

namespace bro::engine {

SourceWatcher::SourceWatcher() = default;
SourceWatcher::~SourceWatcher() = default;

bool SourceWatcher::isSource(std::string_view relPath) {
    size_t start = 0;
    while (start < relPath.size()) {
        size_t slash = relPath.find('/', start);
        if (slash == std::string_view::npos) slash = relPath.size();
        if (slash > start && relPath[start] == '.') return false;
        start = slash + 1;
    }
    const size_t dot = relPath.rfind('.');
    if (dot == std::string_view::npos) return false;
    const std::string_view ext = relPath.substr(dot);
    return ext == ".js" || ext == ".mjs" || ext == ".cjs" ||
           ext == ".ts" || ext == ".mts" || ext == ".cts" ||
           ext == ".jsx" || ext == ".tsx" ||
           ext == ".html" || ext == ".htm" || ext == ".xhtml" || ext == ".css" || ext == ".bk";
}

void SourceWatcher::watch(const std::string& appDir, const util::AssetMounts& mounts) {
    stop();
    appDir_ = appDir;
    std::error_code ec;
    appRoot_ = std::filesystem::absolute(appDir, ec).string();
    // The app dir, and the project's shared /lib when it is not already
    // inside it: the code an app imports from `/lib/...` is edited in the
    // same loop as its own.
    dirs_ = {appRoot_};
    if (auto lib = mounts.mounts().find("/lib"); lib != mounts.mounts().end()) {
        const auto rel = std::filesystem::relative(lib->second, appRoot_, ec);
        const bool insideApp = !ec && !rel.empty() && rel.native()[0] != '.';
        if (!insideApp && std::filesystem::is_directory(lib->second, ec)) dirs_.push_back(lib->second);
    }
    openWatchers();
}

void SourceWatcher::stop() {
    watchers_.clear();
    dirs_.clear();
    pending_ = false;
    changed_.clear();
    changedUnknown_ = false;
    rearm_ = false;
}

void SourceWatcher::openWatchers() {
    watchers_.clear();
    for (const auto& dir : dirs_) {
        std::string err;
        auto watcher = brokit::api::FsWatcher::create(dir, /*recursive=*/true, &err);
        if (!watcher) {
            LOG_WARN("Not watching '%s' for source changes: %s", dir.c_str(), err.c_str());
            continue;
        }
        LOG_INFO("Watching '%s' for source changes (F5 reloads too)", dir.c_str());
        watchers_.push_back(std::move(watcher));
    }
}

std::optional<SourceWatcher::Change> SourceWatcher::poll(double nowMs) {
    if (watchers_.empty() && !rearm_) return std::nullopt;
    std::vector<brokit::api::FsWatcher::Event> events;
    auto markChanged = [&](const std::string& what) {
        if (!pending_) LOG_INFO("Source changed: %s", what.c_str());
        pending_ = true;
        lastChangeMs_ = nowMs;
    };
    auto markUnknown = [&](const std::string& what) {
        changedUnknown_ = true;
        markChanged(what);
    };
    for (auto it = watchers_.begin(); it != watchers_.end();) {
        events.clear();
        (*it)->drain(events);
        const std::string prefix = (*it)->path() == appRoot_ ? "" : "/lib/";
        bool failed = false;
        for (const auto& ev : events) {
            if (ev.type == brokit::api::FsWatcher::EventType::Error) {
                // A burst bigger than the watcher's ring (a checkout of the
                // whole tree) drops events but leaves the watcher running:
                // that is a change of unknown files, not a dead watcher.
                if (ev.filename.rfind("fs.watch ring overflow", 0) == 0) {
                    markUnknown("(many files)");
                    continue;
                }
                LOG_WARN("Source watcher on '%s' stopped: %s (re-watching)", (*it)->path().c_str(),
                         ev.filename.c_str());
                failed = true;
                break;
            }
            if (ev.filename.empty()) {
                // The watched dir itself was removed or moved away (a deploy
                // step that replaces the folder): this watcher is done, and a
                // fresh one goes on the folder once it is back.
                failed = true;
                markUnknown("(the app folder was replaced)");
                break;
            }
            if (!isSource(ev.filename)) continue;
            std::string file = prefix + ev.filename;
            if (std::find(changed_.begin(), changed_.end(), file) == changed_.end())
                changed_.push_back(file);
            markChanged(file);
        }
        if (failed) {
            rearm_ = true;
            it = watchers_.erase(it);
        } else {
            ++it;
        }
    }
    if (rearm_ && nowMs - lastChangeMs_ >= kSettleMs) {
        std::error_code ec;
        if (!std::filesystem::is_directory(appDir_, ec)) return std::nullopt;   // not back yet
        rearm_ = false;
        openWatchers();
        if (watchers_.empty()) return std::nullopt;
    }
    if (!pending_ || nowMs - lastChangeMs_ < kSettleMs) return std::nullopt;
    pending_ = false;
    Change change;
    change.files = std::move(changed_);
    changed_.clear();
    change.unknown = changedUnknown_;
    changedUnknown_ = false;
    return change;
}

bool SourceWatcher::noteDeferred(std::string why) {
    if (why == deferReason_) return false;
    deferReason_ = std::move(why);
    return true;
}

} // namespace bro::engine
