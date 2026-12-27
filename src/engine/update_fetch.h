#pragma once

// Bringing a published version (update_list.h) into a folder of versions
// (update_layout.h). Two use it: the app updating itself (app_update.cpp), and
// one that keeps other apps for a person (bro.app.versions, VersionFetchJob).

#include "engine/update_layout.h"
#include "engine/update_list.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace bro::engine {

/// A file held open: running.lock by every running copy, shared, and
/// fetching.lock by the one that fetches, alone. The system lets go of it
/// however the process ends.
class HeldFile {
public:
    HeldFile() = default;
    ~HeldFile();
    HeldFile(const HeldFile&) = delete;
    HeldFile& operator=(const HeldFile&) = delete;
    bool hold(const std::filesystem::path& path, bool alone);

private:
#ifdef _WIN32
    void* h_ = nullptr;
#else
    int fd_ = -1;
#endif
};

struct UpdateFetch {
    UpdateSource source;
    std::filesystem::path versions;  // the folder the version goes into
    std::filesystem::path have;      // one whose files are taken where they are the same; may be empty
    std::function<void(uint64_t done, uint64_t total)> progress;  // packed bytes
    std::function<bool()> stopped;

    /// The published list, its signature checked. False with why ("" when stopped).
    bool list(UpdateList& out, std::string& error) const;
    /// Puts the version together as versions/<number>.part and then gives it
    /// its name. `needs`, when given, is a file it must have. What came before
    /// it was cut off is kept for the next try.
    bool version(const UpdateList& list, const std::string& needs, std::string& error) const;

private:
    bool file(const std::string& url, const std::filesystem::path& to, uint64_t size, const std::string& sha256,
              const std::function<void(uint64_t)>& done, std::string& error) const;
    bool bring(const UpdateList& list, const std::filesystem::path& part, std::string& error) const;
};

/// Deletes the versions nothing goes back to, and half-fetched ones: all but
/// `self`, the one before it, and the state's. One whose files are in use stays
/// whole, until another time.
void sweepVersions(const std::filesystem::path& versions, uint64_t self, const UpdateState& state);

/// Fetches the newest version into <dir>/versions and makes it the current one,
/// on a thread of its own. The destructor stops it.
class VersionFetchJob {
public:
    struct Snapshot {
        bool settled = false;
        std::string error;     // "" when it went well
        uint64_t done = 0, total = 0;
        uint64_t number = 0;   // the current version now
        std::string version;   // the published one's name for people
        bool changed = false;  // whether it was fetched just now
    };
    VersionFetchJob(std::filesystem::path dir, UpdateSource source);
    ~VersionFetchJob();
    Snapshot snapshot() const;

private:
    void run();

    std::filesystem::path dir_;
    UpdateSource source_;
    mutable std::mutex mutex_;
    Snapshot now_;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};

}  // namespace bro::engine
