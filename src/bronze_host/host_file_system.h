#pragma once

// The File System web APIs (docs/file-system-api.js): handles to files and
// folders, the app's private folder, writes that land whole on close, and the
// worker's synchronous file.
//
// Three files:
//   host_file_system_paths.cpp  names, folders and bytes on the disk
//   host_file_system.cpp        the classes, and the natives the module calls
//   js/file_system.js           the promises, iterators, stream and pickers
//
// A handle is a name and never an authority. It holds a root (what a picker or
// a drop named, or the private folder) and the names below it, and every use
// of it asks the access gate (embed/embed_access.h) about the path it comes to
// then. So a handle kept in IndexedDB, or made up by a script that forged one,
// reaches what the app may reach now and nothing more.

#include "embed/embed.h"
#include "embed/embed_access.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace bro::bronze_host {

/// Install the classes, navigator.storage and, in a page, the pickers into the
/// current realm; a worker gets createSyncAccessHandle instead of the pickers.
void installFileSystemModule(bool worker);

/// A promise for the handle to a dropped file or folder, or for null when the
/// path names neither (DataTransferItem.getAsFileSystemHandle).
bronze::Value fileSystemHandlePromise(const std::string& path);

/// The handle as the text a message carries, or nothing for any other value.
std::optional<std::string> describeFileSystemHandle(bronze::Value v);
/// The handle such a text names, in the current realm. Throws a TypeError for
/// text no handle wrote.
bronze::Value reviveFileSystemHandle(const std::string& text);

namespace file_system {

/// What an operation throws: a DOMException's name (or "TypeError") and message.
struct Failure {
    const char* name;
    std::string message;
};

[[noreturn]] void fail(const char* name, std::string message);
/// An OS error as the exception the web has for it; `otherwise` names the rest.
[[noreturn]] void failSystem(const std::error_code& ec, const std::string& what,
                             const char* otherwise = "InvalidStateError");

struct Entry {
    bool directory = false;
    bool inPrivate = false;          // below the app's private folder
    std::string root;                // absolute and free of links; empty in the private folder
    std::vector<std::string> names;  // from the root down

    std::string name() const;
    std::string path() const;
};

enum class Kind { None, File, Directory, Other };

/// What `path` is, without following a link (a link is Other).
Kind kindOf(const std::string& path);

/// Whether `name` is one component of a path on this platform.
bool nameStaysInside(const std::string& name);

/// The entry's path, once the gate allows `kind` on it and nothing below its
/// root is a link. With `ask` false the user is not asked.
std::string locate(const Entry& e, bronze::embed::AccessKind kind, bool ask = true);

/// The entry a picker or a drop named. `create` makes an empty file of it.
Entry pickedEntry(const std::string& path, bool create);

/// The app's private folder, made when missing.
Entry privateEntry();
/// The folder all of the app's own data is in.
std::string appDataFolder();

Entry childEntry(const Entry& parent, const std::string& name, bool directory, bool create);
void removeChild(const Entry& parent, const std::string& name, bool recursive);

struct Listed {
    std::string name;
    bool directory;
};
std::vector<Listed> listFolder(const Entry& e);

/// The names from `parent` down to `e` ({} for the same entry), or nothing
/// when `e` is not at or below it.
std::optional<std::vector<std::string>> namesBelow(const Entry& parent, const Entry& e);

/// The bytes the files below `path` hold.
uint64_t folderBytes(const std::string& path);

std::string describe(const Entry& e);
std::optional<Entry> parseDescription(std::string_view text);

/// An open file, read and written at positions. Never opened through a link.
class DiskFile {
public:
    enum class Mode { Read, ReadWrite, CreateNew };

    DiskFile() = default;
    DiskFile(DiskFile&& o) noexcept : h_(std::exchange(o.h_, -1)) {}
    DiskFile& operator=(DiskFile&& o) noexcept {
        if (this != &o) {
            close();
            h_ = std::exchange(o.h_, -1);
        }
        return *this;
    }
    DiskFile(const DiskFile&) = delete;
    DiskFile& operator=(const DiskFile&) = delete;
    ~DiskFile() { close(); }

    static DiskFile open(const std::string& path, Mode mode, std::error_code& ec);

    explicit operator bool() const { return h_ != -1; }
    /// The bytes read: fewer than `size` only at the end of the file.
    size_t readAt(uint64_t at, uint8_t* out, size_t size, std::error_code& ec) const;
    void writeAt(uint64_t at, const uint8_t* data, size_t size, std::error_code& ec);
    uint64_t size(std::error_code& ec) const;
    void resize(uint64_t size, std::error_code& ec);
    void flush(std::error_code& ec);
    /// Take the POSIX permission bits of `from`; nothing on Windows.
    void takeModeOf(const DiskFile& from);
    void close();

private:
    intptr_t h_ = -1;  // a file descriptor, or a Windows HANDLE
};

/// Holds a file against the uses the web says exclude each other, across the
/// process. Any number share a file in one Shared use; Exclusive is alone.
class FileLock {
public:
    enum class Use { Exclusive, Writable, SyncReadOnly, SyncUnsafe };

    FileLock() = default;
    /// Throws NoModificationAllowedError when the file is in another use.
    FileLock(const std::string& path, Use use);
    FileLock(FileLock&& o) noexcept : key_(std::exchange(o.key_, {})) {}
    FileLock& operator=(FileLock&& o) noexcept {
        if (this != &o) {
            release();
            key_ = std::exchange(o.key_, {});
        }
        return *this;
    }
    FileLock(const FileLock&) = delete;
    FileLock& operator=(const FileLock&) = delete;
    ~FileLock() { release(); }
    void release();

private:
    std::string key_;
};

/// What createWritable writes into: a file beside the target, moved over it by
/// commit(). Dropped without a commit, it is deleted and the target untouched.
class SwapFile {
public:
    SwapFile(const Entry& target, bool keepExistingData, bool exclusive);
    SwapFile(const SwapFile&) = delete;
    SwapFile& operator=(const SwapFile&) = delete;
    ~SwapFile() { discard(); }

    /// Copy the next part of the existing data; true when all of it is here.
    bool copyStep();
    void write(uint64_t at, const uint8_t* data, size_t size);
    void truncate(uint64_t size);
    uint64_t size();
    void commit();
    void discard();

private:
    void requireOpen() const;

    Entry target_;
    std::string swapPath_;
    FileLock lock_;
    DiskFile file_;
    DiskFile source_;  // open while there is existing data still to copy
    uint64_t copied_ = 0;
};

/// The file under a FileSystemSyncAccessHandle.
class SyncFile {
public:
    SyncFile(const Entry& e, FileLock::Use how);

    bool isOpen() const { return static_cast<bool>(file); }
    void close() {
        file.close();
        lock.release();
    }

    FileLock::Use use;
    bool readOnly;
    FileLock lock;
    DiskFile file;
    uint64_t cursor = 0;
};

}  // namespace file_system
}  // namespace bro::bronze_host
