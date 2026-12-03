#pragma once
// The edit loop's eyes: file watchers on an app's folder (and the project's
// /lib when it lies outside it) that report a change of the app's source once
// the writing has settled. Editors save in bursts and a checkout writes a
// whole tree, so changes are gathered until kSettleMs of quiet; a watcher
// whose folder was removed or replaced (a deploy step) is put back on it once
// it is there again. What a settled change does to the page is the engine's
// (Engine::pollAppWatcher).

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace brokit::api { class FsWatcher; }
namespace bro::util { class AssetMounts; }

namespace bro::engine {

class SourceWatcher {
public:
    static constexpr double kSettleMs = 300.0;

    SourceWatcher();
    ~SourceWatcher();

    // Watch `appDir` and, when it is outside it, the /lib mount. Replaces
    // what was watched; changes not yet reported are dropped.
    void watch(const std::string& appDir, const util::AssetMounts& mounts);
    void stop();

    struct Change {
        std::vector<std::string> files;  // app-relative, /lib/... for the shared lib
        bool unknown = false;            // files were missed (overflow, folder replaced)
    };
    // Take what the watchers saw. Returns the change once it has settled
    // (kSettleMs since its last file), then starts gathering afresh.
    std::optional<Change> poll(double nowMs);
    // The page reloaded: the files gathered so far are in it.
    void forgetChanges() { changed_.clear(); changedUnknown_ = false; }

    // A reload held back because the source looked incomplete: the reason,
    // so the same one is logged once. True when it differs from the last.
    bool noteDeferred(std::string why);
    void clearDeferred() { deferReason_.clear(); }

    // A code or markup file (not a save, a settings file, an asset, nor
    // anything in a dot directory such as .git).
    static bool isSource(std::string_view relPath);

private:
    void openWatchers();

    std::string appDir_;
    std::string appRoot_;               // appDir_, absolute
    std::vector<std::string> dirs_;     // what is watched: appRoot_, then /lib
    std::vector<std::unique_ptr<brokit::api::FsWatcher>> watchers_;
    bool pending_ = false;
    double lastChangeMs_ = 0.0;
    std::vector<std::string> changed_;
    bool changedUnknown_ = false;
    bool rearm_ = false;                // a watcher died; re-create it once the dir is back
    std::string deferReason_;
};

} // namespace bro::engine
