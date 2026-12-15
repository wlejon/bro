#include "util/asset_mounts.h"
#include <filesystem>

namespace bro::util {

static std::string stripTrailingSlash(std::string s) {
    while (!s.empty() && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    return s;
}

void AssetMounts::addMount(const std::string& prefix, const std::string& absPath) {
    if (prefix.empty() || prefix[0] != '/') return;
    mounts_[prefix] = stripTrailingSlash(absPath);
}

bool AssetMounts::isMountedPath(const std::string& path) const {
    if (path.empty() || path[0] != '/') return false;
    for (const auto& [prefix, _] : mounts_) {
        if (path.size() >= prefix.size() &&
            path.compare(0, prefix.size(), prefix) == 0 &&
            (path.size() == prefix.size() || path[prefix.size()] == '/'))
        {
            return true;
        }
    }
    return false;
}

std::string AssetMounts::resolve(const std::string& path) const {
    if (path.empty() || path[0] != '/' || path.find('\0') != std::string::npos) return {};

    // Find the longest matching prefix (so /libfoo doesn't match /lib).
    const std::string* bestPrefix = nullptr;
    const std::string* bestPath = nullptr;
    for (const auto& [prefix, target] : mounts_) {
        if (path.size() >= prefix.size() &&
            path.compare(0, prefix.size(), prefix) == 0 &&
            (path.size() == prefix.size() || path[prefix.size()] == '/'))
        {
            if (!bestPrefix || prefix.size() > bestPrefix->size()) {
                bestPrefix = &prefix;
                bestPath = &target;
            }
        }
    }
    if (!bestPrefix) return {};

    // path begins with *bestPrefix; strip it, normalize remainder, and refuse `..` escape.
    std::string remainder = path.substr(bestPrefix->size());
    while (!remainder.empty() && (remainder.front() == '/' || remainder.front() == '\\')) {
        remainder.erase(0, 1);
    }
    if (remainder.empty()) return *bestPath;
    namespace fs = std::filesystem;
    const fs::path base = fs::path(*bestPath).lexically_normal();
    const fs::path joined = (base / fs::path(remainder)).lexically_normal();
    const fs::path rel = joined.lexically_relative(base);
    if (rel.empty() || *rel.begin() == "..") return {};
    return joined.generic_string();
}

} // namespace bro::util
