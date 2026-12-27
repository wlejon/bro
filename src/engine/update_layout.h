#pragma once

// The folder of an app that updates itself, or of one kept by another (docs/apps.md, "Updates"), as the
// launcher (runtime/update_launcher.cpp) and the engine (app_update.h) share
// it. Header-only and free of bro's other code: the launcher links none.
//
//   <root>/<Name>.exe               the launcher, which starts a version
//   <root>/versions/state.txt       which one (UpdateState)
//   <root>/versions/running.lock    open in every running copy
//   <root>/versions/<number>/       a whole bundle: <Name>.exe, libbro, the app
//   <root>/versions/<number>/started  it has shown its first frame once
//   <root>/versions/<number>.part/  one being fetched, and .packed/ what of it
//                                   has come and is not unpacked yet
//
// A version's folder is never changed once it has its name, so a running copy
// keeps its files whatever is fetched, and starting another version, or the
// one before again, is a matter of the state file.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

namespace bro::engine {

struct UpdateState {
    std::string exe;       // the executable's name in every version, UTF-8; empty without one
    uint64_t current = 0;  // the version to start
    uint64_t ready = 0;    // fetched, and not started yet
    uint64_t refused = 0;  // did not start: neither it nor an older one is taken again
    uint64_t tries = 0;    // starts of `ready` that ended before its first frame, without an error
};

inline constexpr const char* kUpdateVersionsDir = "versions";
inline constexpr const char* kUpdateStateFile = "state.txt";
inline constexpr const char* kUpdateRunningLock = "running.lock";
inline constexpr const char* kUpdateStartedFile = "started";
/// The launcher's own argument: it waits for that process to end first.
inline constexpr const char* kUpdateAfterFlag = "--bro-after";

/// A version's number from its folder's name; 0 for anything else.
inline uint64_t updateNumberOf(const std::string& name) {
    if (name.empty() || name.size() > 18) return 0;
    uint64_t n = 0;
    for (char c : name) {
        if (c < '0' || c > '9') return 0;
        n = n * 10 + static_cast<uint64_t>(c - '0');
    }
    return name[0] == '0' ? 0 : n;
}

inline bool readUpdateState(const std::filesystem::path& versions, UpdateState& out) {
    std::ifstream f(versions / kUpdateStateFile, std::ios::binary);
    if (!f) return false;
    UpdateState s;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "exe") s.exe = value;
        else if (key == "current") s.current = updateNumberOf(value);
        else if (key == "ready") s.ready = updateNumberOf(value);
        else if (key == "refused") s.refused = updateNumberOf(value);
        else if (key == "tries") s.tries = updateNumberOf(value);
    }
    // A name, not a path: it is run. (Empty for an app that another one keeps,
    // which has no executable: update_fetch.h.)
    if (s.exe.find_first_of("/\\:") != std::string::npos) return false;
    out = s;
    return true;
}

/// Whole or not at all: written beside it and renamed over it.
inline bool writeUpdateState(const std::filesystem::path& versions, const UpdateState& s) {
    const std::filesystem::path tmp = versions / "state.new";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << "exe=" << s.exe << "\ncurrent=" << s.current << "\nready=" << s.ready << "\nrefused=" << s.refused
          << "\ntries=" << s.tries << "\n";
        f.flush();
        if (!f) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, versions / kUpdateStateFile, ec);
    return !ec;
}

}  // namespace bro::engine
