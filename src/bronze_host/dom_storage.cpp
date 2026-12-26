// localStorage / Storage implementation and proxy.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_storage.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_proxy.h"
#include "bronze_host/host_web_globals.h"

#include "dom/document.h"
#include "engine/app_manifest.h"
#include "engine/app_runtime.h"
#include "engine/engine.h"
#include "util/storage_file.h"

#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace bro::bronze_host {

namespace {

// ---------------------------------------------------------------------------
// localStorage & sessionStorage
// ---------------------------------------------------------------------------
struct StorageState {
    std::map<std::string, std::string> items;
    std::string path;
    bool loaded = false;
    bool dirty = false;
    bool saveScheduled = false;
};

struct HostStorageTables {
    std::map<std::string, StorageState> storages;
    std::map<std::string, StorageState> sessionStorages;
};

HostStorageTables& storageTables() {
    return hostContext().slot<HostStorageTables>(HostSlot::Storage);
}

HostStorageTables* storageTablesIfPresent() {
    return hostContext().slotIfPresent<HostStorageTables>(HostSlot::Storage);
}

static void scheduleSaveStorage(StorageState& st);

static std::string normalizePath(std::string p) {
    for (char& c : p) {
        if (c == '\\') c = '/';
    }
    return p;
}

static std::string currentStorageBasePath() {
    std::string basePath;
    dom::Document* curDoc = currentHostDocument();
    if (curDoc && !curDoc->basePath().empty()) {
        basePath = curDoc->basePath();
    } else if (auto* eng = hostEngine()) {
        if (eng->document() && !eng->document()->basePath().empty()) {
            basePath = eng->document()->basePath();
        } else if (!eng->appDir().empty()) {
            basePath = eng->appDir();
        }
    }
    if (basePath.empty()) basePath = ".";
    return normalizePath(basePath);
}

static std::string stripTrailingSlash(std::string s) {
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\') &&
           !(s.size() == 3 && s[1] == ':')) {
        s.pop_back();
    }
    return s;
}

// The file beside the document: where an anonymous app keeps its storage, and
// where an app that has since declared an id kept it before.
static std::string legacyStoragePathFor(const std::string& rawBasePath) {
    return normalizePath(rawBasePath.empty() ? std::string(".") : rawBasePath) + "/.storage.json";
}

// The running document's own, when it does not share the app's storage
// (Compartment::storageFolder, walking ancestors for iframes inside appviews).
static const Compartment* enclosingStorageCompartment() {
    if (!onPageRealmThread()) return nullptr;
    for (const Compartment* c = currentCompartment(); c; c = c->parent) {
        if (!c->storageFolder.empty() || c->kind == CompartmentKind::AppView) return c;
    }
    return nullptr;
}

static std::string ownStorageFolder() {
    const Compartment* c = enclosingStorageCompartment();
    return c ? c->storageFolder : std::string();
}

// Where the app's state lives when it is not beside the app: the scratch
// profile's data (BRO_APP_HOME), else the data directory of an app that
// declares an id (bro.app.dataDir). "" for an anonymous app, whose storage
// stays beside its document: an app directory is often read-only, shared by
// every user and every test run, so state an app owns does not belong in it.
static std::string storageDataRoot() {
    if (const Compartment* c = enclosingStorageCompartment()) {
        if (!c->storageFolder.empty()) return c->storageFolder;
        if (c->kind == CompartmentKind::AppView) return {};
    }
    const std::string scratchHome = engine::scratchProfileHome();
    if (!scratchHome.empty()) return (std::filesystem::path(scratchHome) / "data").string();
    const auto& app = engine::currentApp();
    if (!app.manifest.id.empty() && !app.dirs.data.empty()) return app.dirs.data;
    return {};
}

static std::string storageFilePathFor(const std::string& rawBasePath) {
    const std::string bp = rawBasePath.empty() ? "." : rawBasePath;
    const std::string root = storageDataRoot();
    if (root.empty()) {
        return legacyStoragePathFor(bp);
    }
    namespace fs = std::filesystem;
    const fs::path dataRoot = fs::path(root);
    std::string appRootDir;
    if (const Compartment* c = enclosingStorageCompartment(); c && !c->appDir.empty()) {
        appRootDir = c->appDir;
    } else if (auto* eng = hostEngine(); eng && !eng->appDir().empty()) {
        appRootDir = eng->appDir();
    }
    if (!appRootDir.empty()) {
        std::error_code ec;
        fs::path appAbs = fs::weakly_canonical(fs::path(appRootDir), ec);
        if (ec) appAbs = fs::absolute(fs::path(appRootDir), ec).lexically_normal();
        ec.clear();
        fs::path docAbs = fs::weakly_canonical(fs::path(bp), ec);
        if (ec) docAbs = fs::absolute(fs::path(bp), ec).lexically_normal();
        appAbs = fs::path(stripTrailingSlash(normalizePath(appAbs.string())));
        docAbs = fs::path(stripTrailingSlash(normalizePath(docAbs.string())));
        fs::path rel = docAbs.lexically_relative(appAbs);
        if (!rel.empty() && rel != "." && *rel.begin() != "..") {
            return normalizePath((dataRoot / rel / ".storage.json").string());
        }
    }
    return normalizePath((dataRoot / ".storage.json").string());
}

}  // namespace

std::string hostStorageFolder(const std::string& base) {
    return normalizePath(std::filesystem::path(storageFilePathFor(base)).parent_path().string());
}

namespace {

static StorageState& currentStorage() {
    std::string path = storageFilePathFor(currentStorageBasePath());
    auto& st = storageTables().storages[path];
    if (!st.loaded) {
        st.path = path;
        st.loaded = true;
        std::error_code existsEc;
        const bool present = std::filesystem::exists(std::filesystem::path(st.path), existsEc);
        util::readStorageFile(st.path, st.items);
        if (!present) {
            // An app that has just declared an id keeps what it stored beside
            // itself until now: read once from there, written from now on to
            // its data directory. Never under a scratch profile, whose whole
            // point is not to see the app's real state.
            const std::string legacy = legacyStoragePathFor(currentStorageBasePath());
            if (engine::scratchProfileHome().empty() && ownStorageFolder().empty() && legacy != path &&
                util::readStorageFile(legacy, st.items) && !st.items.empty())
                scheduleSaveStorage(st);
        }
    }
    return st;
}

static std::string sessionStorageKey() {
    const std::string own = ownStorageFolder();
    return own.empty() ? currentStorageBasePath() : own + "|" + currentStorageBasePath();
}

static StorageState& currentSessionStorage() { return storageTables().sessionStorages[sessionStorageKey()]; }

static void saveStorage(StorageState& st) {
    if (st.path.empty()) return;
    util::writeStorageFile(st.path, st.items);
}

static void scheduleSaveStorage(StorageState& st) {
    st.dirty = true;
    static std::once_flag atexitOnce;
    std::call_once(atexitOnce, []() {
        std::atexit(flushHostStorage);
    });
    if (st.saveScheduled) return;
    st.saveScheduled = true;
    std::string path = st.path;
    postHostTask([path]() {
        auto* tbl = storageTablesIfPresent();
        if (!tbl) return;
        auto it = tbl->storages.find(path);
        if (it != tbl->storages.end()) {
            it->second.saveScheduled = false;
            if (it->second.dirty) {
                it->second.dirty = false;
                saveStorage(it->second);
            }
        }
    });
}

}  // namespace

void flushHostStorage() {
    auto* tbl = storageTablesIfPresent();
    if (!tbl) return;
    for (auto& [path, st] : tbl->storages) {
        if (st.dirty) {
            st.dirty = false;
            st.saveScheduled = false;
            saveStorage(st);
        }
    }
}

void forgetHostStorage(const std::string& folder) {
    auto* tbl = storageTablesIfPresent();
    if (!tbl || folder.empty()) return;
    std::erase_if(tbl->storages, [&](const auto& e) { return e.first.rfind(folder + "/", 0) == 0; });
    std::erase_if(tbl->sessionStorages, [&](const auto& e) { return e.first.rfind(folder + "|", 0) == 0; });
}

void reloadHostStorage(const std::string& basePath) {
    std::string path = storageFilePathFor(basePath);
    auto& st = storageTables().storages[path];
    if (st.dirty) {
        st.dirty = false;
        st.saveScheduled = false;
        saveStorage(st);
    }
    st.path = path;
    st.loaded = true;
    st.items.clear();
    util::readStorageFile(st.path, st.items);
}

namespace {

// A change as the documents that did not make it hear of it. Nothing for a
// value there is none of: the key of clear(), the old value of a new item.
struct StorageChange {
    bool isSession = false;
    std::string storage;  // which one changed: storageKey() where it was
    std::optional<std::string> key, oldValue, newValue;
    std::string url;      // of the document that changed it
};

// Names the storage the running document's localStorage or sessionStorage is.
std::string storageKey(bool isSession) {
    return isSession ? sessionStorageKey() : storageFilePathFor(currentStorageBasePath());
}

Value textOrNull(const std::optional<std::string>& text) { return text ? ev::fromUtf8(*text) : ev::null(); }

// At the running document's window, when the storage is its own too.
void fireStorageEvent(const StorageChange& change) {
    if (storageKey(change.isSession) != change.storage) return;
    // The StorageEventInit; the event is a real StorageEvent made from it.
    ObjectBuilder evObj;
    evObj.set("key", textOrNull(change.key));
    evObj.set("oldValue", textOrNull(change.oldValue));
    evObj.set("newValue", textOrNull(change.newValue));
    evObj.set("url", ev::fromUtf8(change.url));

    ev::GlobalValue storageGlobal = ev::globalValue(change.isSession ? "sessionStorage" : "localStorage");
    if (storageGlobal.found && ev::isObject(storageGlobal.value)) {
        evObj.set("storageArea", storageGlobal.value);
    } else {
        evObj.set("storageArea", ev::null());
    }

    ev::Persistent evt(hostMakeEvent("StorageEvent", "storage", evObj.get()));
    if (ev::isObject(evt.get())) hostDispatchToWindow(evt.get(), /*trusted=*/true);
}

StorageWatcher g_storageWatcher = nullptr;

// Every other document sharing the storage hears of a change, as a task of its
// own; the one that made it does not (HTML "broadcast").
void broadcastStorageChange(bool isSession, std::optional<std::string> key, std::optional<std::string> oldValue,
                            std::optional<std::string> newValue) {
    if (g_storageWatcher) g_storageWatcher(isSession, key, oldValue, newValue);
    const uint64_t self = currentCompartmentId();
    std::shared_ptr<StorageChange> change;
    for (const Compartment* c : allCompartments()) {
        if (c->id == self || c->dying) continue;
        if (!change) {
            change = std::make_shared<StorageChange>();
            change->isSession = isSession;
            change->storage = storageKey(isSession);
            change->key = std::move(key);
            change->oldValue = std::move(oldValue);
            change->newValue = std::move(newValue);
            const ev::GlobalValue loc = ev::globalValue("location");
            if (loc.found && ev::isObject(loc.value)) {
                const Value href = ev::getProperty(loc.value, "href");
                if (ev::isString(href)) change->url = ev::toUtf8(href);
            }
        }
        postToRealm(realmLinkOfCompartment(c->id), [change] { fireStorageEvent(*change); });
    }
}

// The key a Storage proxy answers with what it is (StorageRef: "l" or "s", and
// the window's number), which Storage.prototype's members read to find their
// map. Not a key a page can write: the proxy answers it before the items.
constexpr const char* kStorageKindKey = "\x01bro:storage";

StorageState& storageOf(bool isSession) { return isSession ? currentSessionStorage() : currentStorage(); }

void writeItem(bool isSession, const std::string& key, const std::string& val) {
    StorageState& st = storageOf(isSession);
    auto it = st.items.find(key);
    std::optional<std::string> oldVal;
    if (it != st.items.end()) {
        if (it->second == val) return;
        oldVal = std::move(it->second);
        it->second = val;
    } else {
        st.items.emplace(key, val);
    }
    if (!isSession) scheduleSaveStorage(st);
    broadcastStorageChange(isSession, key, std::move(oldVal), val);
}

void removeItem(bool isSession, const std::string& key) {
    StorageState& st = storageOf(isSession);
    auto it = st.items.find(key);
    if (it == st.items.end()) return;
    std::string oldVal = std::move(it->second);
    st.items.erase(it);
    if (!isSession) scheduleSaveStorage(st);
    broadcastStorageChange(isSession, key, std::move(oldVal), std::nullopt);
}

// A Storage object: which of the two, and the window it is of. A script of
// another of the app's documents may hold it (`frame.contentWindow.localStorage`),
// and runs in its own realm as it calls.
struct StorageRef {
    bool session = false;
    uint64_t home = 0;
};

// Runs `body` as the storage's own document; nothing once that has gone.
template <class Body>
void atHome(const StorageRef& ref, Body&& body) {
    if (ref.home == currentCompartmentId()) {
        body();
        return;
    }
    Compartment* c = compartmentById(ref.home);
    if (!c || c->dying) return;
    CompartmentScope scope(c);
    if (scope.entered()) body();
}

// What `self` is; throws "Illegal invocation" for anything but a Storage.
StorageRef storageRefOf(Value self) {
    if (ev::isObject(self)) {
        Value kind = ev::getProperty(self, kStorageKindKey);
        if (ev::isString(kind)) {
            const std::string text = ev::toUtf8(kind);  // makeStorageValue's
            return {text[0] == 's', std::strtoull(text.c_str() + 1, nullptr, 10)};
        }
    }
    ev::throwTypeError("Illegal invocation");
}

std::optional<std::string> readItem(const StorageRef& ref, const std::string& key) {
    std::optional<std::string> out;
    atHome(ref, [&] {
        const StorageState& st = storageOf(ref.session);
        if (const auto it = st.items.find(key); it != st.items.end()) out = it->second;
    });
    return out;
}

std::string argString(std::span<const Value> a, size_t i) {
    return i < a.size() ? ev::toUtf8(a[i]) : std::string("undefined");
}

void decorateStorageProto(ObjectBuilder& b) {
    b.def("getItem", 1, [](Value self, std::span<const Value> a) {
        const StorageRef ref = storageRefOf(self);
        return textOrNull(readItem(ref, argString(a, 0)));
    });
    b.def("setItem", 2, [](Value self, std::span<const Value> a) {
        const StorageRef ref = storageRefOf(self);
        const std::string key = argString(a, 0), value = argString(a, 1);
        atHome(ref, [&] { writeItem(ref.session, key, value); });
        return ev::undefined();
    });
    b.def("removeItem", 1, [](Value self, std::span<const Value> a) {
        const StorageRef ref = storageRefOf(self);
        const std::string key = argString(a, 0);
        atHome(ref, [&] { removeItem(ref.session, key); });
        return ev::undefined();
    });
    b.def("clear", 0, [](Value self, std::span<const Value>) {
        const StorageRef ref = storageRefOf(self);
        atHome(ref, [&] {
            StorageState& st = storageOf(ref.session);
            if (st.items.empty()) return;
            st.items.clear();
            if (!ref.session) scheduleSaveStorage(st);
            broadcastStorageChange(ref.session, std::nullopt, std::nullopt, std::nullopt);
        });
        return ev::undefined();
    });
    b.def("key", 1, [](Value self, std::span<const Value> a) {
        const StorageRef ref = storageRefOf(self);
        const int idx = i32At(a, 0);
        std::optional<std::string> key;
        atHome(ref, [&] {
            const StorageState& st = storageOf(ref.session);
            if (idx < 0 || static_cast<size_t>(idx) >= st.items.size()) return;
            key = std::next(st.items.begin(), idx)->first;
        });
        return textOrNull(key);
    });
    b.accessor("length", [](Value self, std::span<const Value>) {
        const StorageRef ref = storageRefOf(self);
        size_t count = 0;
        atHome(ref, [&] { count = storageOf(ref.session).items.size(); });
        return ev::fromDouble(static_cast<double>(count));
    }, nullptr);
}

HostClass g_storageClass;

// localStorage / sessionStorage: a Storage whose named properties are the
// items (`localStorage.k = v`, `Object.keys(localStorage)`), its members on
// Storage.prototype as on the web.
Value makeStorageValue(bool isSession) {
    const StorageRef ref{isSession, currentCompartmentId()};
    HostProxyTraps t;
    t.proto = g_storageClass.prototype();
    t.get = [ref](const std::string& key, Value& out) {
        if (key == kStorageKindKey) {
            out = ev::fromUtf8((ref.session ? "s" : "l") + std::to_string(ref.home));
            return true;
        }
        const std::optional<std::string> item = readItem(ref, key);
        if (!item) return false;
        out = ev::fromUtf8(*item);
        return true;
    };
    t.set = [ref](const std::string& key, Value v) {
        const std::string value = ev::isUndefined(v) ? "undefined" : ev::toUtf8(v);
        atHome(ref, [&] { writeItem(ref.session, key, value); });
    };
    t.has = [ref](const std::string& key) { return readItem(ref, key).has_value(); };
    t.ownKeys = [ref]() {
        std::vector<std::string> keys;
        atHome(ref, [&] {
            for (const auto& [k, v] : storageOf(ref.session).items) keys.push_back(k);
        });
        return keys;
    };
    t.remove = [ref](const std::string& key) {
        atHome(ref, [&] { removeItem(ref.session, key); });
    };
    return makeHostProxy(std::move(t));
}

}  // namespace

void setStorageWatcher(StorageWatcher watcher) { g_storageWatcher = watcher; }

// The window installs localStorage first, once per realm: the interface
// object goes in with it.
Value makeLocalStorageValue() {
    g_storageClass.install("Storage", 0, [](Value, std::span<const Value>) -> Value {
        return ev::throwTypeError("Illegal constructor");
    }, decorateStorageProto);
    return makeStorageValue(false);
}
Value makeSessionStorageValue() { return makeStorageValue(true); }

}  // namespace bro::bronze_host
