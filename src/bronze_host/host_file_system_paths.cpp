// The disk under the File System web APIs (host_file_system.h): which names a
// handle may go to, the folders and files there, and the swap file a writable
// stream fills. No JavaScript value is made here; a failure is thrown as a
// Failure, which host_file_system.cpp turns into the DOMException.

#include "bronze_host/host_file_system.h"
#include "bronze_host/host_compartment.h"
#include "engine/app_runtime.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <random>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "api/fs_nofollow.h"  // brokit::api::openNoFollow
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace bro::bronze_host::file_system {

namespace {

namespace fs = std::filesystem;
namespace ev = bronze::embed;

constexpr const char* kPrivateFolder = "private-files";
constexpr std::string_view kSwapSuffix = ".broswap";
constexpr size_t kCopyStep = 8u * 1024u * 1024u;

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string u8str(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

char lowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

std::string lowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](char c) { return lowerAscii(c); });
    return s;
}

// Two spellings of one file compare equal: Windows and macOS file systems
// ignore case.
std::string foldCase(const std::string& s) {
#if defined(_WIN32)
    std::wstring w = u8path(s).wstring();
    if (!w.empty()) CharLowerBuffW(w.data(), static_cast<DWORD>(w.size()));
    return u8str(fs::path(w));
#elif defined(__APPLE__)
    return lowerAscii(s);
#else
    return s;
#endif
}

// A device Windows answers for in every folder, whatever its extension.
bool isDeviceName(const std::string& name) {
    std::string stem = lowerAscii(name.substr(0, name.find('.')));
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    for (const char* device : {"con", "prn", "aux", "nul", "conin$", "conout$"}) {
        if (stem == device) return true;
    }
    if (stem.rfind("com", 0) != 0 && stem.rfind("lpt", 0) != 0) return false;
    const std::string digit = stem.substr(3);
    return (digit.size() == 1 && digit[0] >= '0' && digit[0] <= '9') ||
           digit == "\xC2\xB9" || digit == "\xC2\xB2" || digit == "\xC2\xB3";  // superscript 1, 2, 3
}

bool isSwapName(const std::string& name) {
    return name.size() >= kSwapSuffix.size() &&
           lowerAscii(name.substr(name.size() - kSwapSuffix.size())) == kSwapSuffix;
}

// A name every platform bro runs on takes: what a new entry must have.
bool isPortableName(const std::string& name) {
    if (name.empty() || name == "." || name == ".." || isSwapName(name)) return false;
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F || std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos) return false;
    }
    return name.back() != '.' && name.back() != ' ' && !isDeviceName(name);
}

void requireName(const std::string& name, bool create) {
    if (create ? !isPortableName(name) : !nameStaysInside(name)) {
        fail("TypeError", "'" + name + "' is not a name a file or folder can have");
    }
}

bool isLink(const fs::path& p) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
#if defined(_MSC_VER)
    if (st.type() == fs::file_type::junction) return true;
#endif
    return fs::is_symlink(st);
}

std::string rootOf(const Entry& e) {
    if (!e.inPrivate) return e.root;
    return ev::resolveAccessPath(u8str(u8path(appDataFolder()) / kPrivateFolder)).path;
}

std::string quoted(const Entry& e) { return "'" + e.name() + "'"; }

#ifdef _WIN32
std::error_code lastError() { return {static_cast<int>(GetLastError()), std::system_category()}; }
HANDLE asHandle(intptr_t h) { return reinterpret_cast<HANDLE>(h); }
OVERLAPPED positionOf(uint64_t at) {
    OVERLAPPED o{};
    o.Offset = static_cast<DWORD>(at & 0xFFFFFFFFu);
    o.OffsetHigh = static_cast<DWORD>(at >> 32);
    return o;
}
constexpr size_t kMaxTransfer = 1u << 30;
#else
std::error_code lastError() { return {errno, std::generic_category()}; }
constexpr size_t kMaxTransfer = 1u << 30;
#endif

struct LockTable {
    struct Held {
        FileLock::Use use;
        int count;
    };
    std::mutex mu;
    std::map<std::string, Held> held;
};

// Never destroyed: a worker's handle may be finalized as the process ends.
LockTable& lockTable() {
    static LockTable* table = new LockTable;
    return *table;
}

bool anyLockAtOrBelow(const std::string& path) {
    const std::string key = foldCase(path);
    const std::string below = key + static_cast<char>(fs::path::preferred_separator);
    LockTable& t = lockTable();
    std::lock_guard<std::mutex> lock(t.mu);
    if (t.held.count(key)) return true;
    const auto it = t.held.lower_bound(below);
    return it != t.held.end() && it->first.compare(0, below.size(), below) == 0;
}

// Rename `from` over `to`. On Windows a program that has the file open for a
// moment (a scanner, an indexer) refuses the rename, so it is tried again for
// up to half a second.
void moveOver(const std::string& from, const std::string& to, std::error_code& ec) {
    for (int attempt = 0;; ++attempt) {
        fs::rename(u8path(from), u8path(to), ec);
#ifdef _WIN32
        if (ec == std::errc::permission_denied && attempt < 50) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
#endif
        (void)attempt;
        return;
    }
}

}  // namespace

void fail(const char* name, std::string message) { throw Failure{name, std::move(message)}; }

void failSystem(const std::error_code& ec, const std::string& what, const char* otherwise) {
    const char* name = otherwise;
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) {
        name = "NotFoundError";
    } else if (ec == std::errc::permission_denied || ec == std::errc::operation_not_permitted ||
               ec == std::errc::read_only_file_system || ec == std::errc::device_or_resource_busy) {
        name = "NoModificationAllowedError";
    } else if (ec == std::errc::no_space_on_device || ec == std::errc::file_too_large) {
        name = "QuotaExceededError";
    }
#ifdef _WIN32
    if (ec.category() == std::system_category() &&
        (ec.value() == ERROR_DISK_FULL || ec.value() == ERROR_HANDLE_DISK_FULL)) {
        name = "QuotaExceededError";
    }
#endif
    fail(name, what + ": " + ec.message());
}

std::string Entry::name() const {
    if (!names.empty()) return names.back();
    if (inPrivate) return {};
    const std::string leaf = u8str(u8path(root).filename());
    return leaf.empty() ? root : leaf;  // a drive's or the file system's own root
}

std::string Entry::path() const {
    fs::path p = u8path(rootOf(*this));
    for (const std::string& n : names) p /= u8path(n);
    return u8str(p);
}

Kind kindOf(const std::string& path) {
    const fs::path p = u8path(path);
    if (isLink(p)) return Kind::Other;
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
    if (fs::is_regular_file(st)) return Kind::File;
    if (fs::is_directory(st)) return Kind::Directory;
    if (st.type() == fs::file_type::not_found || st.type() == fs::file_type::none) return Kind::None;
    return Kind::Other;
}

bool nameStaysInside(const std::string& name) {
#ifdef _WIN32
    return isPortableName(name);
#else
    return !name.empty() && name != "." && name != ".." && !isSwapName(name) &&
           name.find('/') == std::string::npos && name.find('\\') == std::string::npos &&
           name.find('\0') == std::string::npos;
#endif
}

std::string locate(const Entry& e, ev::AccessKind kind, bool ask) {
    const std::string root = rootOf(e);
    const std::string path = e.path();
    const std::string refusal = ask ? ev::checkAccess(kind, path) : ev::checkAccessWithoutAsking(kind, path);
    if (!refusal.empty()) fail("NotAllowedError", ev::refusalMessage(refusal));

    // The root was free of links when the handle was made. One put there since
    // leads to a place nobody picked.
    const ev::ResolvedAccessPath now = ev::resolveAccessPath(root);
    if (now.loop || now.path != root) fail("NotFoundError", quoted(e) + " is no longer where it was");
    fs::path p = u8path(root);
    for (const std::string& n : e.names) {
        if (!nameStaysInside(n)) fail("TypeError", "'" + n + "' is not a name a file or folder can have");
        p /= u8path(n);
        if (isLink(p)) fail("NotAllowedError", "'" + n + "' is a link, which a handle does not follow");
    }
    return path;
}

Entry pickedEntry(const std::string& path, bool create) {
    if (path.empty() || path.find('\0') != std::string::npos) fail("NotFoundError", "no file was named");
    const ev::ResolvedAccessPath resolved = ev::resolveAccessPath(path);
    if (resolved.loop) fail("NotFoundError", "'" + path + "' is a link to itself");
    Entry e;
    e.root = resolved.path;
    const Kind kind = kindOf(e.root);
    if (kind == Kind::Directory && !create) {
        e.directory = true;
        return e;
    }
    if (kind == Kind::Directory || kind == Kind::Other) {
        fail("TypeMismatchError", quoted(e) + " is not a file");
    }
    if (kind == Kind::None && !create) fail("NotFoundError", quoted(e) + " does not exist");
    if (create) {
        locate(e, ev::AccessKind::Write);
        std::error_code ec;
        DiskFile f = DiskFile::open(e.root, kind == Kind::None ? DiskFile::Mode::CreateNew : DiskFile::Mode::ReadWrite, ec);
        if (!ec) f.resize(0, ec);
        if (ec) failSystem(ec, "cannot make " + quoted(e));
    }
    return e;
}

std::string appDataFolder() { return compartmentApp().dirs.data; }

Entry privateEntry() {
    if (appDataFolder().empty()) fail("SecurityError", "the app has no data folder");
    Entry e;
    e.directory = true;
    e.inPrivate = true;
    const std::string path = locate(e, ev::AccessKind::Write);
    std::error_code ec;
    fs::create_directories(u8path(path), ec);
    if (ec) failSystem(ec, "cannot make the private folder");
    return e;
}

Entry childEntry(const Entry& parent, const std::string& name, bool directory, bool create) {
    requireName(name, false);
    Entry e = parent;
    e.directory = directory;
    e.names.push_back(name);
    std::string path = locate(e, ev::AccessKind::Read);
    Kind kind = kindOf(path);
    if (kind == Kind::None) {
        if (!create) fail("NotFoundError", quoted(e) + " does not exist");
        requireName(name, true);
        if (kindOf(parent.path()) != Kind::Directory) {
            fail("NotFoundError", "the folder of " + quoted(e) + " does not exist");
        }
        path = locate(e, ev::AccessKind::Write);
        std::error_code ec;
        if (directory) {
            fs::create_directory(u8path(path), ec);
        } else {
            DiskFile::open(path, DiskFile::Mode::CreateNew, ec);
        }
        kind = kindOf(path);  // another program may have made it first
        if (ec && kind == Kind::None) failSystem(ec, "cannot make " + quoted(e));
    }
    if (kind != (directory ? Kind::Directory : Kind::File)) {
        fail("TypeMismatchError", quoted(e) + (directory ? " is not a folder" : " is not a file"));
    }
    return e;
}

void removeChild(const Entry& parent, const std::string& name, bool recursive) {
    requireName(name, false);
    Entry e = parent;
    e.names.push_back(name);
    const std::string path = locate(e, ev::AccessKind::Write);
    const Kind kind = kindOf(path);
    if (kind == Kind::None) fail("NotFoundError", quoted(e) + " does not exist");
    if (anyLockAtOrBelow(path)) fail("NoModificationAllowedError", quoted(e) + " is being written");
    std::error_code ec;
    if (kind == Kind::Directory && recursive) {
        fs::remove_all(u8path(path), ec);  // removes a link inside, not what it names
    } else {
        fs::remove(u8path(path), ec);
    }
    if (!ec) return;
    if (ec == std::errc::directory_not_empty || ec == std::errc::file_exists) {
        fail("InvalidModificationError", quoted(e) + " is not empty");
    }
    failSystem(ec, "cannot remove " + quoted(e));
}

std::vector<Listed> listFolder(const Entry& e) {
    const std::string path = locate(e, ev::AccessKind::Read);
    if (kindOf(path) != Kind::Directory) fail("NotFoundError", quoted(e) + " is not a folder any more");
    std::vector<Listed> out;
    std::error_code ec;
    fs::directory_iterator it(u8path(path), ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::string name;
        try {
            name = u8str(it->path().filename());
        } catch (const std::exception&) {
            continue;  // a name that is not Unicode cannot be said in JavaScript
        }
        if (!nameStaysInside(name)) continue;
        const Kind kind = kindOf(u8str(it->path()));
        if (kind == Kind::File || kind == Kind::Directory) out.push_back({std::move(name), kind == Kind::Directory});
    }
    if (ec) failSystem(ec, "cannot list " + quoted(e), "NotReadableError");
    std::sort(out.begin(), out.end(), [](const Listed& a, const Listed& b) { return a.name < b.name; });
    return out;
}

std::optional<std::vector<std::string>> namesBelow(const Entry& parent, const Entry& e) {
    const fs::path above = u8path(parent.path());
    const fs::path below = u8path(e.path());
    auto a = above.begin();
    auto b = below.begin();
    for (; a != above.end(); ++a) {
        if (a->empty()) continue;
        if (b == below.end() || foldCase(u8str(*a)) != foldCase(u8str(*b))) return std::nullopt;
        ++b;
    }
    std::vector<std::string> names;
    for (; b != below.end(); ++b) names.push_back(u8str(*b));
    if (names.empty() && parent.directory != e.directory) return std::nullopt;
    return names;
}

uint64_t folderBytes(const std::string& path) {
    uint64_t total = 0;
    std::error_code ec;
    fs::recursive_directory_iterator it(u8path(path), fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code one;
        if (!fs::is_regular_file(it->symlink_status(one))) continue;
        const uint64_t size = it->file_size(one);
        if (!one) total += size;
    }
    return total;
}

// "f" or "d", "p" (private) or "r", the root, then each name, with NUL between
// them: no path and no name holds one.
std::string describe(const Entry& e) {
    std::string out;
    out += e.directory ? 'd' : 'f';
    out += '\0';
    out += e.inPrivate ? 'p' : 'r';
    out += '\0';
    out += e.inPrivate ? std::string() : e.root;
    for (const std::string& n : e.names) {
        out += '\0';
        out += n;
    }
    return out;
}

std::optional<Entry> parseDescription(std::string_view text) {
    std::vector<std::string> parts;
    for (size_t at = 0;;) {
        const size_t end = text.find('\0', at);
        parts.emplace_back(text.substr(at, end == std::string_view::npos ? end : end - at));
        if (end == std::string_view::npos) break;
        at = end + 1;
    }
    if (parts.size() < 3 || (parts[0] != "f" && parts[0] != "d") || (parts[1] != "p" && parts[1] != "r")) {
        return std::nullopt;
    }
    Entry e;
    e.directory = parts[0] == "d";
    e.inPrivate = parts[1] == "p";
    e.root = parts[2];
    e.names.assign(parts.begin() + 3, parts.end());
    if (e.inPrivate ? !e.root.empty() : !u8path(e.root).is_absolute()) return std::nullopt;
    if (e.inPrivate && !e.directory && e.names.empty()) return std::nullopt;
    for (const std::string& n : e.names) {
        if (!nameStaysInside(n)) return std::nullopt;
    }
    return e;
}

// ---- DiskFile ---------------------------------------------------------------

#ifdef _WIN32

DiskFile DiskFile::open(const std::string& path, Mode mode, std::error_code& ec) {
    ec.clear();
    DiskFile f;
    const std::wstring wide = u8path(path).wstring();
    const DWORD access = mode == Mode::Read ? GENERIC_READ : GENERIC_READ | GENERIC_WRITE;
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    const DWORD make = mode == Mode::CreateNew ? CREATE_NEW : OPEN_EXISTING;
    HANDLE h = CreateFileW(wide.c_str(), access, share, nullptr, make,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        ec = lastError();
        return f;
    }
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof(info)) &&
        (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        // A link is refused. Any other reparse point (a cloud drive's file, a
        // deduplicated one) is the file itself, once its driver opens it.
        CloseHandle(h);
        if (IsReparseTagNameSurrogate(info.ReparseTag)) {
            ec = std::make_error_code(std::errc::too_many_symbolic_link_levels);
            return f;
        }
        h = CreateFileW(wide.c_str(), access, share, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            ec = lastError();
            return f;
        }
    }
    f.h_ = reinterpret_cast<intptr_t>(h);
    return f;
}

size_t DiskFile::readAt(uint64_t at, uint8_t* out, size_t size, std::error_code& ec) const {
    ec.clear();
    size_t done = 0;
    while (done < size) {
        OVERLAPPED o = positionOf(at + done);
        DWORD got = 0;
        if (!ReadFile(asHandle(h_), out + done, static_cast<DWORD>((std::min)(size - done, kMaxTransfer)), &got, &o)) {
            if (GetLastError() != ERROR_HANDLE_EOF) ec = lastError();
            break;
        }
        if (got == 0) break;
        done += got;
    }
    return done;
}

void DiskFile::writeAt(uint64_t at, const uint8_t* data, size_t size, std::error_code& ec) {
    ec.clear();
    for (size_t done = 0; done < size;) {
        OVERLAPPED o = positionOf(at + done);
        DWORD put = 0;
        if (!WriteFile(asHandle(h_), data + done, static_cast<DWORD>((std::min)(size - done, kMaxTransfer)), &put, &o)) {
            ec = lastError();
            return;
        }
        done += put;
    }
}

uint64_t DiskFile::size(std::error_code& ec) const {
    ec.clear();
    LARGE_INTEGER n{};
    if (!GetFileSizeEx(asHandle(h_), &n)) {
        ec = lastError();
        return 0;
    }
    return static_cast<uint64_t>(n.QuadPart);
}

void DiskFile::resize(uint64_t size, std::error_code& ec) {
    ec.clear();
    FILE_END_OF_FILE_INFO end{};
    end.EndOfFile.QuadPart = static_cast<LONGLONG>(size);
    if (!SetFileInformationByHandle(asHandle(h_), FileEndOfFileInfo, &end, sizeof(end))) ec = lastError();
}

void DiskFile::flush(std::error_code& ec) {
    ec.clear();
    if (!FlushFileBuffers(asHandle(h_))) ec = lastError();
}

void DiskFile::takeModeOf(const DiskFile&) {}

void DiskFile::close() {
    if (h_ != -1) CloseHandle(asHandle(std::exchange(h_, -1)));
}

#else

DiskFile DiskFile::open(const std::string& path, Mode mode, std::error_code& ec) {
    ec.clear();
    DiskFile f;
    int flags = mode == Mode::Read ? O_RDONLY : O_RDWR;
    if (mode == Mode::CreateNew) flags |= O_CREAT | O_EXCL;
    const int fd = brokit::api::openNoFollow(path, flags, 0666);
    if (fd < 0) {
        ec = lastError();
        return f;
    }
    f.h_ = fd;
    return f;
}

size_t DiskFile::readAt(uint64_t at, uint8_t* out, size_t size, std::error_code& ec) const {
    ec.clear();
    size_t done = 0;
    while (done < size) {
        const ssize_t got = ::pread(static_cast<int>(h_), out + done, (std::min)(size - done, kMaxTransfer),
                                    static_cast<off_t>(at + done));
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) ec = lastError();
        if (got <= 0) break;
        done += static_cast<size_t>(got);
    }
    return done;
}

void DiskFile::writeAt(uint64_t at, const uint8_t* data, size_t size, std::error_code& ec) {
    ec.clear();
    for (size_t done = 0; done < size;) {
        const ssize_t put = ::pwrite(static_cast<int>(h_), data + done, (std::min)(size - done, kMaxTransfer),
                                     static_cast<off_t>(at + done));
        if (put < 0 && errno == EINTR) continue;
        if (put < 0) {
            ec = lastError();
            return;
        }
        done += static_cast<size_t>(put);
    }
}

uint64_t DiskFile::size(std::error_code& ec) const {
    ec.clear();
    struct stat st{};
    if (::fstat(static_cast<int>(h_), &st) != 0) {
        ec = lastError();
        return 0;
    }
    return static_cast<uint64_t>(st.st_size);
}

void DiskFile::resize(uint64_t size, std::error_code& ec) {
    ec.clear();
    if (::ftruncate(static_cast<int>(h_), static_cast<off_t>(size)) != 0) ec = lastError();
}

void DiskFile::flush(std::error_code& ec) {
    ec.clear();
    if (::fsync(static_cast<int>(h_)) != 0) ec = lastError();
}

void DiskFile::takeModeOf(const DiskFile& from) {
    struct stat st{};
    if (::fstat(static_cast<int>(from.h_), &st) != 0) return;
    // A file system without modes refuses; the new file then keeps its own.
    if (::fchmod(static_cast<int>(h_), st.st_mode & 07777) != 0) return;
}

void DiskFile::close() {
    if (h_ != -1) ::close(static_cast<int>(std::exchange(h_, -1)));
}

#endif

// ---- FileLock ---------------------------------------------------------------

FileLock::FileLock(const std::string& path, Use use) {
    std::string key = foldCase(path);
    LockTable& t = lockTable();
    std::lock_guard<std::mutex> lock(t.mu);
    const auto [it, fresh] = t.held.try_emplace(key, LockTable::Held{use, 1});
    if (!fresh) {
        if (it->second.use != use || use == Use::Exclusive) {
            fail("NoModificationAllowedError", "the file is open in another writer or access handle");
        }
        ++it->second.count;
    }
    key_ = std::move(key);
}

void FileLock::release() {
    if (key_.empty()) return;
    LockTable& t = lockTable();
    std::lock_guard<std::mutex> lock(t.mu);
    const auto it = t.held.find(key_);
    if (it != t.held.end() && --it->second.count == 0) t.held.erase(it);
    key_.clear();
}

// ---- SwapFile ---------------------------------------------------------------

SwapFile::SwapFile(const Entry& target, bool keepExistingData, bool exclusive) : target_(target) {
    const std::string path = locate(target_, ev::AccessKind::Write);
    if (kindOf(path) != Kind::File) fail("NotFoundError", quoted(target_) + " does not exist");
    lock_ = FileLock(path, exclusive ? FileLock::Use::Exclusive : FileLock::Use::Writable);

    std::error_code ec;
    source_ = DiskFile::open(path, DiskFile::Mode::Read, ec);
    if (ec) failSystem(ec, "cannot open " + quoted(target_), "NotReadableError");

    std::random_device random;
    for (int attempt = 0; attempt < 8; ++attempt) {
        char tag[24];
        std::snprintf(tag, sizeof(tag), ".%08x%08x", static_cast<unsigned>(random()), static_cast<unsigned>(random()));
        swapPath_ = path + tag + std::string(kSwapSuffix);
        file_ = DiskFile::open(swapPath_, DiskFile::Mode::CreateNew, ec);
        if (ec != std::errc::file_exists) break;
    }
    if (ec) {
        swapPath_.clear();
        failSystem(ec, "cannot write beside " + quoted(target_));
    }
    file_.takeModeOf(source_);
    if (!keepExistingData) source_.close();
}

void SwapFile::requireOpen() const {
    if (!file_) fail("InvalidStateError", "the stream is closed");
}

bool SwapFile::copyStep() {
    requireOpen();
    if (!source_) return true;
    std::vector<uint8_t> part(kCopyStep);
    std::error_code ec;
    const size_t got = source_.readAt(copied_, part.data(), part.size(), ec);
    if (ec) failSystem(ec, "cannot read " + quoted(target_), "NotReadableError");
    write(copied_, part.data(), got);
    copied_ += got;
    if (got == part.size()) return false;
    source_.close();
    return true;
}

void SwapFile::write(uint64_t at, const uint8_t* data, size_t size) {
    requireOpen();
    std::error_code ec;
    file_.writeAt(at, data, size, ec);
    if (ec) failSystem(ec, "cannot write " + quoted(target_));
}

void SwapFile::truncate(uint64_t size) {
    requireOpen();
    std::error_code ec;
    file_.resize(size, ec);
    if (ec) failSystem(ec, "cannot resize " + quoted(target_));
}

uint64_t SwapFile::size() {
    requireOpen();
    std::error_code ec;
    const uint64_t n = file_.size(ec);
    if (ec) failSystem(ec, "cannot read " + quoted(target_), "NotReadableError");
    return n;
}

void SwapFile::commit() {
    requireOpen();
    try {
        // Asked again: the grant may have been taken back since the open.
        const std::string path = locate(target_, ev::AccessKind::Write, false);
        const Kind kind = kindOf(path);
        if (kind != Kind::File && kind != Kind::None) fail("TypeMismatchError", quoted(target_) + " is not a file any more");
        std::error_code ec;
        file_.flush(ec);
        if (ec) failSystem(ec, "cannot write " + quoted(target_));
        file_.close();
        moveOver(swapPath_, path, ec);
        if (ec) failSystem(ec, "cannot replace " + quoted(target_));
        swapPath_.clear();
    } catch (...) {
        discard();
        throw;
    }
    discard();
}

void SwapFile::discard() {
    file_.close();
    source_.close();
    if (!swapPath_.empty()) {
        std::error_code ec;
        fs::remove(u8path(swapPath_), ec);
        swapPath_.clear();
    }
    lock_.release();
}

// ---- SyncFile ---------------------------------------------------------------

SyncFile::SyncFile(const Entry& e, FileLock::Use how) : use(how), readOnly(how == FileLock::Use::SyncReadOnly) {
    if (!e.inPrivate) {
        fail("InvalidStateError", "a synchronous access handle is only for files in navigator.storage.getDirectory()");
    }
    const std::string path = locate(e, readOnly ? ev::AccessKind::Read : ev::AccessKind::Write);
    if (kindOf(path) != Kind::File) fail("NotFoundError", quoted(e) + " does not exist");
    lock = FileLock(path, use);
    std::error_code ec;
    file = DiskFile::open(path, readOnly ? DiskFile::Mode::Read : DiskFile::Mode::ReadWrite, ec);
    if (ec) failSystem(ec, "cannot open " + quoted(e));
}

}  // namespace bro::bronze_host::file_system
