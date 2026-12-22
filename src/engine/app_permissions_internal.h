#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace bro::engine::detail {

std::filesystem::path u8path(const std::string& s);
std::string u8str(const std::filesystem::path& p);
std::string homeDir();

// Resolves all symlinks (including dangling, relative, and chained symlinks,
// with a cycle limit) and returns the canonical display path.
// When `okOut` is non-null, sets `*okOut = false` and returns "" on OS errors,
// symlink loops, or unsafe device/drive-relative paths (strict fail-closed).
// When `okOut` is null, falls back to normalized absolute path on error so
// root-registration callers never receive "" silently.
// When `sawSymlinkOut` is non-null, sets `*sawSymlinkOut = true` if any
// symlink or Windows junction was traversed.
std::string canonicalDisplay(const std::string& path, bool* okOut = nullptr, bool* sawSymlinkOut = nullptr);

// Cached fast-path canonicalizer for checkFs (never caches symlink-traversing dirs).
std::string checkedPath(const std::string& path, bool* okOut = nullptr);
void clearDirCache();
void forgetDirsUnder(const std::string& checked);

// Case-folds on macOS/Windows for protected-path comparisons.
std::string protectedCompareForm(const std::string& p);

// Linux's /proc/<pid>/<what>: extracts pid ("self", "thread-self", or digits) and entry.
bool procEntry(const std::string& p, std::string& pid, std::string& entry);

// Slash-agnostic Windows special-prefix normalizer (`\\?\`, `//?/`, `\\?\UNC\`,
// `\??\`, `/??/`, `\??\UNC\`, rejecting Win32 device namespace `\\.\` / `//./`
// and opaque NT paths). Exposed for cross-platform unit testing.
bool hasWinSpecialPrefix(std::string_view s);
bool normalizeWinPrefix(std::string& s);

}  // namespace bro::engine::detail
