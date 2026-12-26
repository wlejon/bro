#include "engine/app_permissions.h"
#include "engine/app_permissions_internal.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <mutex>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace bro::engine {

namespace fs = std::filesystem;

namespace detail {

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string u8str(const fs::path& p) {
    std::u8string u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

std::string homeDir() {
#ifdef _WIN32
    const wchar_t* w = _wgetenv(L"USERPROFILE");
    return w && *w ? u8str(fs::path(w)) : std::string();
#else
    const char* h = std::getenv("HOME");
    return h && *h ? std::string(h) : std::string();
#endif
}

namespace {

constexpr int kMaxSymlinkHops = 40;

#if defined(__APPLE__) || defined(_WIN32)
std::string asciiLower(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}
#endif

// Push the relative components of `p` onto the front of `queue` (in order).
void prependRelativeComponents(const fs::path& p, std::deque<fs::path>& queue) {
    std::vector<fs::path> parts;
    for (const fs::path& part : p.relative_path()) {
        if (!part.empty() && part != ".") parts.push_back(part);
    }
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        queue.push_front(*it);
    }
}

bool isWinSlash(char c) { return c == '\\' || c == '/'; }

bool isReparseOrSymlink(fs::file_type ft) {
    if (ft == fs::file_type::symlink) return true;
#ifdef _WIN32
    if (ft == fs::file_type::junction) return true;
#endif
    return false;
}

#if !defined(_WIN32)
bool isDigits(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}

bool isProcMagicLink(const fs::path& p) {
    std::vector<std::string> parts;
    for (const fs::path& c : p.relative_path()) {
        if (!c.empty() && c != ".") parts.push_back(u8str(c));
    }
    if (parts.size() < 3 || parts[0] != "proc") return false;
    if (parts[1] != "self" && parts[1] != "thread-self" && !isDigits(parts[1])) return false;
    size_t idx = 2;
    if (parts[idx] == "task" && parts.size() >= 5 && isDigits(parts[idx + 1])) idx += 2;
    if (idx >= parts.size()) return false;
    const std::string& e = parts[idx];
    if (e == "exe") return idx + 1 == parts.size();
    if (e == "root" || e == "cwd") return idx < parts.size();
    if (e == "fd" || e == "map_files") return idx + 1 < parts.size();
    return false;
}
#endif

}  // namespace

bool hasWinSpecialPrefix(std::string_view s) {
    if (s.size() < 4) return false;
    // \\?\  or //?/  or \\.\  or //./  (any slash mix)
    if (isWinSlash(s[0]) && isWinSlash(s[1]) && (s[2] == '?' || s[2] == '.') && isWinSlash(s[3])) {
        return true;
    }
    // \??\  or /??/  (any slash mix)
    if (isWinSlash(s[0]) && s[1] == '?' && s[2] == '?' && isWinSlash(s[3])) {
        return true;
    }
    return false;
}

bool normalizeWinPrefix(std::string& s) {
    if (!hasWinSpecialPrefix(s)) return true;
    // Reject Win32 device namespace (`\\.\`, `//./`, mixed slashes).
    if (s[2] == '.') return false;
    // Remaining cases: `\\?\...` / `//?/...` or `\??\...` / `/??/...`.
    const std::string rest = s.substr(4);
    auto ieq = [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    };
    if (rest.size() >= 4 && ieq(rest[0], 'u') && ieq(rest[1], 'n') && ieq(rest[2], 'c') && isWinSlash(rest[3])) {
        s = "\\\\" + rest.substr(4);
        return true;
    }
    if (rest.size() >= 3 && std::isalpha(static_cast<unsigned char>(rest[0])) && rest[1] == ':' && isWinSlash(rest[2])) {
        s = rest;
        return true;
    }
    // Opaque NT object path (e.g. `\\?\Volume{...}` or `\??\GLOBALROOT\...`): fail closed.
    return false;
}

namespace {

// Walk `abs` component-by-component following EVERY symlink (and NTFS junction
// on Windows), INCLUDING dangling symlinks (which std::filesystem::weakly_canonical
// leaves unresolved because fs::exists() returns false on a dangling symlink!).
// Failing to follow a dangling symlink would let a sandboxed app create
// `appData/pwn -> grants.json` before grants.json exists and bypass
// protected-path / $HOME checks on O_CREAT.
fs::path resolveAllSymlinks(const fs::path& abs, bool& ok, bool* sawSymlinkOut) {
    fs::path cur = abs.root_path();
    std::deque<fs::path> pending;
    prependRelativeComponents(abs, pending);

    int hops = 0;
    while (!pending.empty()) {
        fs::path comp = std::move(pending.front());
        pending.pop_front();
        if (comp.empty() || comp == ".") continue;
        if (comp == "..") {
            if (cur != cur.root_path() && cur.has_parent_path()) {
                cur = cur.parent_path();
            }
            continue;
        }
        cur /= comp;
#if !defined(_WIN32)
        if (isProcMagicLink(cur)) continue;
#endif
        std::error_code stEc;
        const fs::file_status st = fs::symlink_status(cur, stEc);
        if (stEc && st.type() != fs::file_type::not_found) {
            if (stEc != std::errc::not_a_directory) {
                ok = false;
                return {};
            }
            continue;
        }
        if (isReparseOrSymlink(st.type())) {
            if (sawSymlinkOut) *sawSymlinkOut = true;
            if (++hops > kMaxSymlinkHops) {
                ok = false;
                return {};
            }
            std::error_code rlEc;
            fs::path target = fs::read_symlink(cur, rlEc);
            if (rlEc) {
                ok = false;
                return {};
            }
#ifdef _WIN32
            std::string targetStr = u8str(target);
            if (hasWinSpecialPrefix(targetStr)) {
                if (!normalizeWinPrefix(targetStr)) {
                    ok = false;
                    return {};
                }
                target = u8path(targetStr);
            }
            if (target.has_root_name() && target.has_root_directory()) {
                cur = target.root_path();
            } else if (target.has_root_directory() && !target.has_root_name()) {
                // Root-relative target (\Users\victim): anchor on current drive root, never appData.
                cur = cur.root_name() / target.root_directory();
            } else if (target.has_root_name() && !target.has_root_directory()) {
                // Drive-relative target (D:secret): fail closed.
                ok = false;
                return {};
            } else {
                cur = cur.parent_path();
            }
#else
            if (target.is_absolute()) {
                cur = target.root_path();
            } else {
                cur = cur.parent_path();
            }
#endif
            prependRelativeComponents(target, pending);
        }
    }
    return cur;
}

std::mutex g_dirCacheMu;
std::unordered_map<std::string, std::string>& dirCache() {
    static auto* m = new std::unordered_map<std::string, std::string>();
    return *m;
}

}  // namespace

std::string canonicalDisplay(const std::string& path, bool* okOut, bool* sawSymlinkOut) {
    if (sawSymlinkOut) *sawSymlinkOut = false;
    bool ok = true;
    std::string input = path;
#ifdef _WIN32
    if (!normalizeWinPrefix(input)) {
        if (okOut) {
            *okOut = false;
            return {};
        }
        ok = false;
    }
#endif
    std::error_code ec;
    fs::path p = u8path(input);
    fs::path abs = fs::absolute(p, ec);
    if (ec) {
        ok = false;
        abs = p;
    }
    fs::path resolved = ok ? resolveAllSymlinks(abs, ok, sawSymlinkOut) : abs;
    if (!ok) {
        if (okOut) {
            *okOut = false;
            return {};
        }
        std::string fallback = u8str(abs.lexically_normal());
        while (fallback.size() > 1 && fallback.back() == '/' && !(fallback.size() == 3 && fallback[1] == ':'))
            fallback.pop_back();
        return fallback;
    }
#if !defined(_WIN32)
    // Do not call weakly_canonical on Linux /proc magic links (fd/*, map_files/*,
    // root, cwd, exe): realpath() would re-expand them and hide the /proc origin
    // from AppPermissions::checkFs.
    if (isProcMagicLink(resolved)) {
        std::string s = u8str(resolved.lexically_normal());
        while (s.size() > 1 && s.back() == '/') s.pop_back();
        if (okOut) *okOut = true;
        return s;
    }
#endif
    std::error_code canEc;
    fs::path c = fs::weakly_canonical(resolved, canEc);
    if (canEc && okOut) {
        *okOut = false;
        return {};
    }
    std::string s = u8str((canEc ? resolved : c).lexically_normal());
    while (s.size() > 1 && s.back() == '/' && !(s.size() == 3 && s[1] == ':')) s.pop_back();
    if (okOut) *okOut = true;
    return s;
}

std::string protectedCompareForm(const std::string& p) {
#if defined(__APPLE__) || defined(_WIN32)
    return asciiLower(p);
#else
    return p;
#endif
}

bool procEntry(const std::string& p, std::string& pid, std::string& entry) {
#ifdef __linux__
    if (p.rfind("/proc/", 0) != 0) return false;
    const size_t slash = p.find('/', 6);
    pid = p.substr(6, slash == std::string::npos ? std::string::npos : slash - 6);
    if (pid.empty() || !(pid == "self" || pid == "thread-self" ||
                         std::all_of(pid.begin(), pid.end(), [](char c) { return c >= '0' && c <= '9'; })))
        return false;
    entry = slash == std::string::npos ? std::string() : p.substr(slash + 1);
    return true;
#else
    (void)p;
    (void)pid;
    (void)entry;
    return false;
#endif
}

std::string checkedPath(const std::string& path, bool* okOut) {
    auto fullResolve = [&]() -> std::string {
        bool ok = true;
        std::string s = canonicalDisplay(path, &ok);
        if (okOut) *okOut = ok;
#ifdef _WIN32
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
#endif
        return s;
    };
#ifdef _WIN32
    if (hasWinSpecialPrefix(path)) {
        return fullResolve();
    }
#endif
    std::error_code ec;
    fs::path abs = fs::absolute(u8path(path), ec);
    if (ec) return fullResolve();
    for (const fs::path& part : abs) {
        if (part == "..") return fullResolve();
    }
    abs = abs.lexically_normal();
    if (!abs.has_filename()) return fullResolve();
    // Anything but a plain file, a folder or nothing (a symlink — including a
    // dangling symlink — a junction, a device) is resolved in full.
    const fs::file_type leaf = fs::symlink_status(abs, ec).type();
    if ((ec && leaf != fs::file_type::not_found) ||
        (leaf != fs::file_type::regular && leaf != fs::file_type::directory && leaf != fs::file_type::not_found))
        return fullResolve();
#if defined(__APPLE__) || defined(_WIN32)
    if (leaf != fs::file_type::not_found) return fullResolve();
#endif
    std::string name = u8str(abs.filename());
#ifdef _WIN32
    if (name.find('~') != std::string::npos || (!name.empty() && (name.back() == '.' || name.back() == ' ')))
        return fullResolve();
#endif
    const std::string dirKey = u8str(abs.parent_path());
    std::string dir;
    {
        std::lock_guard<std::mutex> lock(g_dirCacheMu);
        if (auto it = dirCache().find(dirKey); it != dirCache().end()) dir = it->second;
    }
    if (dir.empty()) {
        bool dirOk = true;
        bool dirSawSymlink = false;
        dir = canonicalDisplay(dirKey, &dirOk, &dirSawSymlink);
        if (!dirOk) {
            if (okOut) *okOut = false;
            return {};
        }
#ifdef _WIN32
        std::transform(dir.begin(), dir.end(), dir.begin(), [](unsigned char c) { return char(std::tolower(c)); });
#endif
        // Only cache pure real-directory paths (zero symlinks/junctions anywhere in
        // dirKey). Caching a symlink-traversing directory would allow replacing an
        // intermediate or terminal symlink to bypass forgetDirsUnder().
        if (!dirSawSymlink) {
            std::lock_guard<std::mutex> lock(g_dirCacheMu);
            if (dirCache().size() > 4096) dirCache().clear();
            dirCache()[dirKey] = dir;
        }
    }
#ifdef _WIN32
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
#endif
    if (okOut) *okOut = true;
    return dir.empty() || dir.back() == '/' ? dir + name : dir + "/" + name;
}

void clearDirCache() {
    std::lock_guard<std::mutex> lock(g_dirCacheMu);
    dirCache().clear();
}

void forgetDirsUnder(const std::string& checked) {
    std::lock_guard<std::mutex> lock(g_dirCacheMu);
    for (auto it = dirCache().begin(); it != dirCache().end();) {
        if (pathWithin(it->second, checked) || pathWithin(it->first, checked)) it = dirCache().erase(it);
        else ++it;
    }
}

}  // namespace detail

std::string canonicalPath(const std::string& path) {
    std::string s = detail::canonicalDisplay(path);
#ifdef _WIN32
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
#endif
    return s;
}

bool pathWithin(const std::string& path, const std::string& root) {
    if (root.empty()) return false;
    if (path.size() < root.size() || path.compare(0, root.size(), root) != 0) return false;
    return path.size() == root.size() || root.back() == '/' || path[root.size()] == '/';
}

bool envAlwaysVisible(std::string_view n) {
    static constexpr std::string_view exact[] = {
        "HOME", "USER", "USERNAME", "LOGNAME", "USERPROFILE", "HOMEDRIVE", "HOMEPATH", "PWD",
        "TMPDIR", "TEMP", "TMP", "APPDATA", "LOCALAPPDATA", "PROGRAMDATA", "PUBLIC",
        "ProgramFiles", "ProgramFiles(x86)", "CommonProgramFiles", "SystemRoot", "SystemDrive", "windir",
        "PATH", "PATHEXT", "SHELL", "COMSPEC", "ComSpec",
        "LANG", "LANGUAGE", "TZ",
        "TERM", "COLORTERM", "TERM_PROGRAM", "DISPLAY", "WAYLAND_DISPLAY", "DESKTOP_SESSION",
        "XCURSOR_THEME", "XCURSOR_SIZE",
        "OS", "PROCESSOR_ARCHITECTURE", "NUMBER_OF_PROCESSORS", "COMPUTERNAME", "HOSTNAME",
    };
    for (std::string_view e : exact)
#ifdef _WIN32
        if (e.size() == n.size() &&
            std::equal(e.begin(), e.end(), n.begin(), [](char a, char b) {
                return std::tolower(static_cast<unsigned char>(a)) ==
                       std::tolower(static_cast<unsigned char>(b));
            }))
#else
        if (e == n)
#endif
            return true;
    auto startsWithEnv = [](std::string_view name, std::string_view prefix) {
        if (name.size() < prefix.size()) return false;
#ifdef _WIN32
        return std::equal(prefix.begin(), prefix.end(), name.begin(), [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
        });
#else
        return name.substr(0, prefix.size()) == prefix;
#endif
    };
    const bool isCi =
#ifdef _WIN32
        n.size() == 2 && std::tolower(static_cast<unsigned char>(n[0])) == 'c' &&
        std::tolower(static_cast<unsigned char>(n[1])) == 'i';
#else
        n == "CI";
#endif
    return startsWithEnv(n, "LC_") || startsWithEnv(n, "XDG_") || startsWithEnv(n, "BRO_") || isCi;
}

}  // namespace bro::engine
