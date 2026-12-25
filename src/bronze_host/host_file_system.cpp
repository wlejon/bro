// The File System web APIs' classes and the natives js/file_system.js calls
// (host_file_system.h; docs/file-system-api.js).
//
// The classes are HostClasses, so a handle is told from an object shaped like
// one by its brand, on any thread. The module puts the promise-returning
// methods on their prototypes. The natives are synchronous, throw the
// DOMException themselves, and are on `__bro_file_system`, which the module
// takes and which is gone from the global before any page code runs.

#include "bronze_host/host_file_system.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_values.h"
#include "api/api.h"       // brokit::api::makeFileOnDisk
#include "api/fs_async.h"  // brokit::api::fileTimeToUnixMs
#include "bronze_host/host_global_kinds.h"
#include "engine/app_permissions.h"
#include "engine/locale_prefs.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <system_error>
#include <thread>

extern "C" void bro_file_system_main();

namespace bro::bronze_host {

namespace {

using namespace file_system;
namespace fs = std::filesystem;

HostClass g_handleClass;
HostClass g_fileClass;
HostClass g_directoryClass;
HostClass g_swapClass;
HostClass g_syncClass;

constexpr double kMaxPosition = 9007199254740991.0;  // 2^53 - 1

[[noreturn]] void throwFailure(const Failure& f) {
    if (std::string_view(f.name) == "TypeError") ev::throwTypeError(f.message);
    ev::throwValue(hostMakeDomError(f.name, f.message));
}

// Run a native's body, its failure thrown into the program.
template <typename F>
Value guarded(F&& body) {
    Failure failure{"InvalidStateError", {}};
    try {
        return body();
    } catch (const Failure& f) {
        failure = f;
    } catch (const std::system_error& e) {
        failure.message = e.what();
    }
    throwFailure(failure);
}

template <typename F>
void defNative(ObjectBuilder& on, const char* name, uint32_t arity, F fn) {
    on.def(name, arity, [fn](Value self, std::span<const Value> a) -> Value {
        return guarded([&]() -> Value { return fn(self, a); });
    });
}

Value illegalConstructor(Value, std::span<const Value>) { return ev::throwTypeError("Illegal constructor"); }

Entry* entryOf(Value v) { return static_cast<Entry*>(g_handleClass.unwrap(v)); }

const Entry& entryAt(std::span<const Value> a, size_t i) {
    const Entry* e = entryOf(argAt(a, i));
    if (!e) fail("TypeError", "the value is not a FileSystemHandle");
    return *e;
}

const Entry& directoryAt(std::span<const Value> a, size_t i) {
    const Entry& e = entryAt(a, i);
    if (!e.directory) fail("TypeError", "the value is not a FileSystemDirectoryHandle");
    return e;
}

Value makeHandle(Entry e) {
    const HostClass& cls = e.directory ? g_directoryClass : g_fileClass;
    return cls.createInstance(std::make_unique<Entry>(std::move(e)));
}

uint64_t positionFrom(double d, const char* what) {
    if (!(d >= 0) || d > kMaxPosition) fail("TypeError", std::string(what) + " is not a position in a file");
    return static_cast<uint64_t>(d);
}

// The bytes of a buffer or a view. The pointer is good until the next
// allocation on the JS heap.
void bytesOf(Value v, uint8_t** data, size_t* size) {
    const uint8_t* p = nullptr;
    size_t element = 0;
    *data = nullptr;
    *size = 0;
    if (ev::isObject(v)) {
        if (bufferBytes(v, &p, size, &element)) {
            *data = const_cast<uint8_t*>(p);
            return;
        }
        // A DataView, or an empty buffer or view.
        Value buffer = ev::getProperty(v, "buffer");
        Value offset = ev::getProperty(v, "byteOffset");
        Value length = ev::getProperty(v, "byteLength");
        if (ev::isNumber(length) && ev::toDouble(length) == 0) return;
        if (ev::isObject(buffer) && ev::isNumber(offset) && ev::isNumber(length)) {
            const auto info = ev::arrayBufferInfo(buffer);
            const double from = ev::toDouble(offset);
            const double count = ev::toDouble(length);
            if (info && from >= 0 && count >= 0 && from + count <= static_cast<double>(info.byteLength)) {
                *data = info.data + static_cast<size_t>(from);
                *size = static_cast<size_t>(count);
                return;
            }
        }
    }
    fail("TypeError", "the value is not an ArrayBuffer or a view of one");
}

// ---- files ------------------------------------------------------------------

Value fileOf(const Entry& e) {
    const std::string path = locate(e, ev::AccessKind::Read);
    if (kindOf(path) != Kind::File) fail("NotFoundError", "'" + e.name() + "' does not exist");
    std::error_code ec;
    // Opened once here, so a file that cannot be read says so now.
    const DiskFile probe = DiskFile::open(path, DiskFile::Mode::Read, ec);
    if (ec) failSystem(ec, "cannot read '" + e.name() + "'", "NotReadableError");
    const uint64_t size = probe.size(ec);
    if (ec) failSystem(ec, "cannot read '" + e.name() + "'", "NotReadableError");
    const auto modified = fs::last_write_time(fs::path(std::u8string(path.begin(), path.end())), ec);
    const double lastModified = ec ? 0.0 : brokit::api::fileTimeToUnixMs(modified);
    Value file = brokit::api::makeFileOnDisk(path, e.name(), mimeTypeForFileName(e.name()), lastModified, size);
    if (e.inPrivate) return file;
    return ev::setProperty(file, "path", ev::fromUtf8(path));
}

Value permissionOf(const Entry& e, bool write, bool ask) {
    const auto kind = write ? ev::AccessKind::Write : ev::AccessKind::Read;
    const std::string path = e.path();
    const std::string refusal = ask ? ev::checkAccess(kind, path) : ev::checkAccessWithoutAsking(kind, path);
    if (refusal.empty()) return ev::fromUtf8("granted");
    const bool undecided = engine::appPermissions().state("files") == engine::GrantState::Undecided;
    return ev::fromUtf8(undecided ? "prompt" : "denied");
}

// [bytes used, bytes the app could come to use]
Value storageUse() {
    const std::string folder = appDataFolder();
    const double used = folder.empty() ? 0.0 : static_cast<double>(folderBytes(folder));
    double available = 0;
    fs::path at(std::u8string(folder.begin(), folder.end()));
    while (!at.empty()) {  // the folder may not be made yet
        std::error_code ec;
        const fs::space_info space = fs::space(at, ec);
        if (!ec) {
            available = static_cast<double>(space.available);
            break;
        }
        const fs::path up = at.parent_path();
        if (up == at) break;
        at = up;
    }
    return hostArrayOf(2, [&](size_t i) -> Value { return ev::fromDouble(i == 0 ? used : used + available); });
}

// ---- the classes ------------------------------------------------------------

void installHandleClasses() {
    g_handleClass.install("FileSystemHandle", 0, illegalConstructor, [](ObjectBuilder& proto) {
        proto.accessor("kind", [](Value self, std::span<const Value>) -> Value {
            const Entry* e = entryOf(self);
            if (!e) return ev::throwTypeError("Illegal invocation");
            return ev::fromUtf8(e->directory ? "directory" : "file");
        });
        proto.accessor("name", [](Value self, std::span<const Value>) -> Value {
            const Entry* e = entryOf(self);
            if (!e) return ev::throwTypeError("Illegal invocation");
            return ev::fromUtf8(e->name());
        });
    });
    g_fileClass.install("FileSystemFileHandle", 0, illegalConstructor);
    g_directoryClass.install("FileSystemDirectoryHandle", 0, illegalConstructor);
    g_fileClass.inherit(g_handleClass);
    g_directoryClass.inherit(g_handleClass);
    ev::setPrototype(g_fileClass.constructor(), g_handleClass.constructor());
    ev::setPrototype(g_directoryClass.constructor(), g_handleClass.constructor());
}

SwapFile& swapOf(Value v) {
    auto* s = static_cast<SwapFile*>(g_swapClass.unwrap(v));
    if (!s) fail("TypeError", "Illegal invocation");
    return *s;
}

// What createWritable's stream writes into; the module never hands it out.
void installSwapClass() {
    g_swapClass.install("FileSystemSwapFile", 0, illegalConstructor, [](ObjectBuilder& proto) {
        defNative(proto, "copyStep", 0, [](Value self, std::span<const Value>) -> Value {
            return ev::fromBool(swapOf(self).copyStep());
        });
        defNative(proto, "write", 2, [](Value self, std::span<const Value> a) -> Value {
            SwapFile& swap = swapOf(self);
            const uint64_t at = positionFrom(numAt(a, 0), "position");
            uint8_t* data = nullptr;
            size_t size = 0;
            bytesOf(argAt(a, 1), &data, &size);
            if (size > 0) swap.write(at, data, size);
            return ev::fromDouble(static_cast<double>(size));
        });
        defNative(proto, "truncate", 1, [](Value self, std::span<const Value> a) -> Value {
            swapOf(self).truncate(positionFrom(numAt(a, 0), "size"));
            return ev::undefined();
        });
        defNative(proto, "size", 0, [](Value self, std::span<const Value>) -> Value {
            return ev::fromDouble(static_cast<double>(swapOf(self).size()));
        });
        defNative(proto, "commit", 0, [](Value self, std::span<const Value>) -> Value {
            swapOf(self).commit();
            return ev::undefined();
        });
        defNative(proto, "discard", 0, [](Value self, std::span<const Value>) -> Value {
            swapOf(self).discard();
            return ev::undefined();
        });
    }, /*global=*/false);
}

SyncFile& syncOf(Value v) {
    auto* s = static_cast<SyncFile*>(g_syncClass.unwrap(v));
    if (!s) fail("TypeError", "Illegal invocation");
    return *s;
}

SyncFile& openSyncOf(Value v) {
    SyncFile& s = syncOf(v);
    if (!s.isOpen()) fail("InvalidStateError", "the access handle is closed");
    return s;
}

SyncFile& writableSyncOf(Value v) {
    SyncFile& s = openSyncOf(v);
    if (s.readOnly) fail("NoModificationAllowedError", "the access handle is read-only");
    return s;
}

// Where a read or write is: `at`, or where the last one ended.
uint64_t syncPosition(const SyncFile& s, std::span<const Value> a) {
    Value options = argAt(a, 1);
    if (!ev::isObject(options)) return s.cursor;
    Value at = ev::getProperty(options, "at");
    if (ev::isUndefined(at)) return s.cursor;
    if (!ev::isNumber(at)) fail("TypeError", "at is not a position in a file");
    return positionFrom(ev::toDouble(at), "at");
}

void installSyncClass() {
    g_syncClass.install("FileSystemSyncAccessHandle", 0, illegalConstructor, [](ObjectBuilder& proto) {
        proto.accessor("mode", [](Value self, std::span<const Value>) -> Value {
            const auto* s = static_cast<SyncFile*>(g_syncClass.unwrap(self));
            if (!s) return ev::throwTypeError("Illegal invocation");
            return ev::fromUtf8(s->use == FileLock::Use::SyncReadOnly ? "read-only"
                                : s->use == FileLock::Use::SyncUnsafe ? "readwrite-unsafe" : "readwrite");
        });
        defNative(proto, "read", 1, [](Value self, std::span<const Value> a) -> Value {
            const uint64_t at = syncPosition(openSyncOf(self), a);
            uint8_t* data = nullptr;
            size_t size = 0;
            bytesOf(argAt(a, 0), &data, &size);
            SyncFile& s = openSyncOf(self);  // a getter above may have closed it
            std::error_code ec;
            const size_t got = size ? s.file.readAt(at, data, size, ec) : 0;
            if (ec) failSystem(ec, "cannot read the file", "NotReadableError");
            s.cursor = at + got;
            return ev::fromDouble(static_cast<double>(got));
        });
        defNative(proto, "write", 1, [](Value self, std::span<const Value> a) -> Value {
            const uint64_t at = syncPosition(writableSyncOf(self), a);
            uint8_t* data = nullptr;
            size_t size = 0;
            bytesOf(argAt(a, 0), &data, &size);
            SyncFile& s = writableSyncOf(self);
            std::error_code ec;
            if (size) s.file.writeAt(at, data, size, ec);
            if (ec) failSystem(ec, "cannot write the file");
            s.cursor = at + size;
            return ev::fromDouble(static_cast<double>(size));
        });
        defNative(proto, "truncate", 1, [](Value self, std::span<const Value> a) -> Value {
            const uint64_t size = positionFrom(numAt(a, 0), "size");
            SyncFile& s = writableSyncOf(self);
            std::error_code ec;
            s.file.resize(size, ec);
            if (ec) failSystem(ec, "cannot resize the file");
            s.cursor = (std::min)(s.cursor, size);
            return ev::undefined();
        });
        defNative(proto, "getSize", 0, [](Value self, std::span<const Value>) -> Value {
            std::error_code ec;
            const uint64_t size = openSyncOf(self).file.size(ec);
            if (ec) failSystem(ec, "cannot read the file", "NotReadableError");
            return ev::fromDouble(static_cast<double>(size));
        });
        defNative(proto, "flush", 0, [](Value self, std::span<const Value>) -> Value {
            SyncFile& s = openSyncOf(self);
            std::error_code ec;
            if (!s.readOnly) s.file.flush(ec);
            if (ec) failSystem(ec, "cannot write the file");
            return ev::undefined();
        });
        defNative(proto, "close", 0, [](Value self, std::span<const Value>) -> Value {
            syncOf(self).close();
            return ev::undefined();
        });
    });
}

// ---- the natives ------------------------------------------------------------

FileLock::Use syncUse(const std::string& mode) {
    if (mode == "readwrite") return FileLock::Use::Exclusive;
    if (mode == "read-only") return FileLock::Use::SyncReadOnly;
    if (mode == "readwrite-unsafe") return FileLock::Use::SyncUnsafe;
    fail("TypeError", "'" + mode + "' is not a mode of an access handle");
}

Value buildNatives(bool worker) {
    ObjectBuilder o;
    o.set("worker", worker);
    defNative(o, "child", 4, [](Value, std::span<const Value> a) -> Value {
        return makeHandle(childEntry(directoryAt(a, 0), ev::toUtf8(argAt(a, 1)), boolAt(a, 2), boolAt(a, 3)));
    });
    // A handle for a name list() gave, with nothing on the disk looked at.
    defNative(o, "listed", 3, [](Value, std::span<const Value> a) -> Value {
        Entry e = directoryAt(a, 0);
        const std::string name = ev::toUtf8(argAt(a, 1));
        if (!nameStaysInside(name)) fail("TypeError", "'" + name + "' is not a name");
        e.names.push_back(name);
        e.directory = boolAt(a, 2);
        return makeHandle(std::move(e));
    });
    defNative(o, "remove", 3, [](Value, std::span<const Value> a) -> Value {
        removeChild(directoryAt(a, 0), ev::toUtf8(argAt(a, 1)), boolAt(a, 2));
        return ev::undefined();
    });
    defNative(o, "list", 1, [](Value, std::span<const Value> a) -> Value {  // [name, isFolder, ...]
        const std::vector<Listed> found = listFolder(directoryAt(a, 0));
        return hostArrayOf(found.size() * 2, [&](size_t i) -> Value {
            const Listed& l = found[i / 2];
            return i % 2 == 0 ? ev::fromUtf8(l.name) : ev::fromBool(l.directory);
        });
    });
    defNative(o, "resolve", 2, [](Value, std::span<const Value> a) -> Value {
        const auto names = namesBelow(directoryAt(a, 0), entryAt(a, 1));
        if (!names) return ev::null();
        return hostArrayOf(names->size(), [&](size_t i) -> Value { return ev::fromUtf8((*names)[i]); });
    });
    defNative(o, "same", 2, [](Value, std::span<const Value> a) -> Value {
        const Entry& one = entryAt(a, 0);
        const Entry& other = entryAt(a, 1);
        if (one.directory != other.directory) return ev::fromBool(false);
        const auto names = namesBelow(one, other);
        return ev::fromBool(names && names->empty());
    });
    defNative(o, "permission", 3, [](Value, std::span<const Value> a) -> Value {
        return permissionOf(entryAt(a, 0), boolAt(a, 1), boolAt(a, 2));
    });
    defNative(o, "file", 1, [](Value, std::span<const Value> a) -> Value { return fileOf(entryAt(a, 0)); });
    defNative(o, "openWritable", 3, [](Value, std::span<const Value> a) -> Value {
        return g_swapClass.createInstance(std::make_unique<SwapFile>(entryAt(a, 0), boolAt(a, 1), boolAt(a, 2)));
    });
    defNative(o, "privateFolder", 0, [](Value, std::span<const Value>) -> Value { return makeHandle(privateEntry()); });
    defNative(o, "storageUse", 0, [](Value, std::span<const Value>) -> Value { return storageUse(); });
    defNative(o, "isHandle", 1, [](Value, std::span<const Value> a) -> Value {
        return ev::fromBool(entryOf(argAt(a, 0)) != nullptr);
    });
    defNative(o, "describe", 1, [](Value, std::span<const Value> a) -> Value {
        return ev::fromUtf8(describe(entryAt(a, 0)));
    });
    defNative(o, "revive", 1, [](Value, std::span<const Value> a) -> Value {
        return reviveFileSystemHandle(ev::toUtf8(argAt(a, 0)));
    });
    if (worker) {
        defNative(o, "openSync", 2, [](Value, std::span<const Value> a) -> Value {
            const FileLock::Use use = syncUse(ev::toUtf8(argAt(a, 1)));
            return g_syncClass.createInstance(std::make_unique<SyncFile>(entryAt(a, 0), use));
        });
    } else {
        defNative(o, "picked", 2, [](Value, std::span<const Value> a) -> Value {
            return makeHandle(pickedEntry(ev::toUtf8(argAt(a, 0)), boolAt(a, 1)));
        });
        // Where a dialog opens for `startIn`: the folder, or a file's folder.
        defNative(o, "folderOf", 1, [](Value, std::span<const Value> a) -> Value {
            const Entry& e = entryAt(a, 0);
            const std::string path = e.path();
            if (e.directory) return ev::fromUtf8(path);
            const std::u8string up = fs::path(std::u8string(path.begin(), path.end())).parent_path().u8string();
            return ev::fromUtf8(std::string(up.begin(), up.end()));
        });
    }
    return o.get();
}

// A Worker's `navigator` (bronze's own is hardened, and takes no `storage`): what a page's says about the
// machine, without what only a page has.
void installWorkerNavigator() {
    ObjectBuilder nav;
    nav.set("userAgent", "Bro/1.0");
#if defined(_WIN32)
    nav.set("platform", "Win32");
#elif defined(__APPLE__)
    nav.set("platform", "MacIntel");
#elif defined(__aarch64__)
    nav.set("platform", "Linux aarch64");
#else
    nav.set("platform", "Linux x86_64");
#endif
    const unsigned threads = std::thread::hardware_concurrency();
    nav.set("hardwareConcurrency", threads > 0 ? static_cast<double>(threads) : 1.0);
    nav.accessor("language", [](Value, std::span<const Value>) -> Value {
        return ev::fromUtf8(engine::viewerLocale()->tag);
    });
    nav.accessor("languages", [](Value, std::span<const Value>) -> Value {
        const auto locale = engine::viewerLocale();
        return hostArrayOf(locale->languages.size(),
                           [&locale](size_t i) -> Value { return ev::fromUtf8(locale->languages[i]); });
    });
    nav.set("onLine", true);
    registerHostGlobal("navigator", nav.get(), ev::GlobalKind::Readonly);
}

}  // namespace

std::optional<std::string> describeFileSystemHandle(Value v) {
    const Entry* e = entryOf(v);
    if (!e) return std::nullopt;
    return describe(*e);
}

Value reviveFileSystemHandle(const std::string& text) {
    std::optional<Entry> e = parseDescription(text);
    if (!e) return ev::throwTypeError("the data is not a FileSystemHandle");
    return makeHandle(std::move(*e));
}

Value fileSystemHandlePromise(const std::string& path) {
    ev::Persistent promise(ev::createPromise());
    ev::Persistent handle(ev::null());
    try {
        handle.set(makeHandle(pickedEntry(path, false)));
    } catch (const Failure&) {
        // Gone since the drop, or neither a file nor a folder: null.
    } catch (const std::system_error&) {
    }
    ev::resolvePromise(promise.get(), handle.get());
    return promise.get();
}

void installFileSystemModule(bool worker) {
    ev::GlobalValue global = ev::globalValue("globalThis");
    if (!global.found || !ev::isObject(global.value)) return;
    installHandleClasses();
    installSwapClass();
    if (worker) {
        installSyncClass();
        installWorkerNavigator();
    }

    ev::setProperty(global.value, "__bro_file_system", buildNatives(worker));
    ev::runEntry(bro_file_system_main);
    ev::deleteProperty(global.value, "__bro_file_system");

    for (const char* name : {"FileSystemWritableFileStream", "StorageManager", "showOpenFilePicker",
                             "showSaveFilePicker", "showDirectoryPicker"}) {
        adoptGlobalProperty(name);
    }
}

}  // namespace bro::bronze_host
