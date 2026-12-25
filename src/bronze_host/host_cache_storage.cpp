#include "bronze_host/host_cache_storage.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_values.h"
#include "util/json_in.h"
#include "util/json_out.h"
#include "util/storage_file.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

extern "C" void bro_cache_storage_main();

namespace bro::bronze_host {

namespace {

namespace fs = std::filesystem;

struct CacheEntry {
    uint64_t id = 0;
    std::string url;     // without its fragment
    std::string header;  // the JSON the file starts with
};

struct CacheFolder {
    uint64_t number = 0;
    std::string name;
    bool read = false;
    std::vector<CacheEntry> entries;  // oldest first
};

struct CacheStore {
    fs::path folder;
    std::vector<CacheFolder> caches;
    uint64_t nextNumber = 1;
    uint64_t nextEntry = 1;
};

std::mutex g_mu;
std::map<std::string, std::unique_ptr<CacheStore>> g_stores;  // by origin

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }

fs::path folderOf(const CacheStore& s, const CacheFolder& c) { return s.folder / std::to_string(c.number); }
fs::path fileOf(const CacheStore& s, const CacheFolder& c, uint64_t id) { return folderOf(s, c) / std::to_string(id); }

// A name that is a number and nothing else, else 0.
uint64_t numberNamed(const std::string& text) {
    if (text.empty() || text.size() > 18 || text.find_first_not_of("0123456789") != std::string::npos) return 0;
    return std::strtoull(text.c_str(), nullptr, 10);
}

CacheStore& storeHere() {
    const std::string folder = currentWebOrigin().key();
    std::unique_ptr<CacheStore>& slot = g_stores[folder];
    if (slot) return *slot;
    slot = std::make_unique<CacheStore>();
    slot->folder = pathOf(folder) / ".caches";
    std::map<std::string, std::string> index;
    const std::u8string file = (slot->folder / "index.json").u8string();
    util::readStorageFile(std::string(file.begin(), file.end()), index);
    for (const auto& [number, name] : index) {
        CacheFolder c;
        c.number = numberNamed(number);
        c.name = name;
        if (!c.number) continue;
        slot->nextNumber = std::max(slot->nextNumber, c.number + 1);
        slot->caches.push_back(std::move(c));
    }
    std::sort(slot->caches.begin(), slot->caches.end(),
              [](const CacheFolder& a, const CacheFolder& b) { return a.number < b.number; });
    return *slot;
}

bool writeIndex(const CacheStore& s) {
    std::error_code ec;
    fs::create_directories(s.folder, ec);
    std::map<std::string, std::string> index;
    for (const CacheFolder& c : s.caches) index[std::to_string(c.number)] = c.name;
    const std::u8string file = (s.folder / "index.json").u8string();
    return util::writeStorageFile(std::string(file.begin(), file.end()), index);
}

void readEntries(CacheStore& s, CacheFolder& c) {
    if (c.read) return;
    c.read = true;
    std::error_code ec;
    for (fs::directory_iterator it(folderOf(s, c), ec), end; !ec && it != end; it.increment(ec)) {
        const uint64_t id = numberNamed(it->path().filename().string());
        if (!id) {
            // What a run that ended in the middle of a put() left.
            std::error_code gone;
            if (it->path().extension() == ".tmp") fs::remove(it->path(), gone);
            continue;
        }
        std::ifstream in(it->path(), std::ios::binary);
        CacheEntry e;
        e.id = id;
        util::JsonValue header;
        if (!std::getline(in, e.header) || !util::parseJson(e.header, header) || !header.get("url").isString()) continue;
        e.url = header.get("url").string;
        s.nextEntry = std::max(s.nextEntry, id + 1);
        c.entries.push_back(std::move(e));
    }
    std::sort(c.entries.begin(), c.entries.end(), [](const CacheEntry& a, const CacheEntry& b) { return a.id < b.id; });
}

CacheFolder* cacheNumbered(CacheStore& s, uint64_t number) {
    for (CacheFolder& c : s.caches)
        if (c.number == number) return &c;
    return nullptr;
}

CacheFolder* cacheNamed(CacheStore& s, const std::string& name) {
    for (CacheFolder& c : s.caches)
        if (c.name == name) return &c;
    return nullptr;
}

std::string withoutQuery(const std::string& url) { return url.substr(0, url.find('?')); }

// Thrown past the mutex's guard, so nothing of the JS heap runs under it.
struct CacheFailure {
    const char* name;
    std::string message;
};

template <typename F>
void defNative(ObjectBuilder& on, const char* name, uint32_t arity, F fn) {
    on.def(name, arity, [fn](Value, std::span<const Value> a) -> Value {
        std::optional<CacheFailure> failure;
        try {
            return fn(a);
        } catch (const CacheFailure& f) {
            failure = f;
        }
        return ev::throwValue(hostMakeDomError(failure->name, failure->message));
    });
}

void eraseFiles(const CacheStore& s, CacheFolder& c, const std::vector<uint64_t>& ids) {
    std::erase_if(c.entries, [&](const CacheEntry& e) {
        if (std::find(ids.begin(), ids.end(), e.id) == ids.end()) return false;
        std::error_code ec;
        fs::remove(fileOf(s, c, e.id), ec);
        return true;
    });
}

std::vector<uint64_t> idsAt(std::span<const Value> a, size_t i) {
    std::vector<uint64_t> ids;
    const Value list = argAt(a, i);
    if (!ev::isObject(list)) return ids;
    const uint32_t n = satCast<uint32_t>(ev::toDouble(ev::getProperty(list, "length")));
    for (uint32_t k = 0; k < n; ++k) ids.push_back(ev::toUint64(ev::getElement(list, k)));
    return ids;
}

// (name, make) -> the cache's number, 0 when there is none.
Value openCache(std::span<const Value> a) {
    const std::string name = ev::toUtf8(argAt(a, 0));
    const bool make = boolAt(a, 1);
    uint64_t number = 0;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        CacheStore& s = storeHere();
        if (const CacheFolder* c = cacheNamed(s, name)) {
            number = c->number;
        } else if (make) {
            CacheFolder made;
            made.number = number = s.nextNumber++;
            made.name = name;
            made.read = true;
            std::error_code ec;
            // A number is never given twice, but a folder may have been left.
            fs::remove_all(folderOf(s, made), ec);
            fs::create_directories(folderOf(s, made), ec);
            s.caches.push_back(std::move(made));
            if (!writeIndex(s)) {
                s.caches.pop_back();
                throw CacheFailure{"QuotaExceededError", "the cache '" + name + "' cannot be written"};
            }
        }
    }
    return ev::fromDouble(static_cast<double>(number));
}

Value deleteCache(std::span<const Value> a) {
    const std::string name = ev::toUtf8(argAt(a, 0));
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        CacheStore& s = storeHere();
        if (const CacheFolder* c = cacheNamed(s, name)) {
            found = true;
            const fs::path folder = folderOf(s, *c);
            const uint64_t number = c->number;
            std::erase_if(s.caches, [number](const CacheFolder& f) { return f.number == number; });
            writeIndex(s);
            std::error_code ec;
            fs::remove_all(folder, ec);
        }
    }
    return ev::fromBool(found);
}

Value cacheNames(std::span<const Value>) {
    std::vector<std::string> names;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        for (const CacheFolder& c : storeHere().caches) names.push_back(c.name);
    }
    return hostArrayOf(names.size(), [&](size_t i) -> Value { return ev::fromUtf8(names[i]); });
}

// (cache, url or null for all, ignoreSearch) -> JSON [[id, header], ...],
// oldest first.
Value findEntries(std::span<const Value> a) {
    const uint64_t number = u64At(a, 0);
    const bool all = !ev::isString(argAt(a, 1));
    const bool ignoreSearch = boolAt(a, 2);
    std::string url = all ? std::string() : ev::toUtf8(a[1]);
    if (ignoreSearch) url = withoutQuery(url);
    util::JsonOut out;
    out.beginArray();
    {
        std::lock_guard<std::mutex> lock(g_mu);
        CacheStore& s = storeHere();
        if (CacheFolder* c = cacheNumbered(s, number)) {
            readEntries(s, *c);
            for (const CacheEntry& e : c->entries) {
                if (!all && (ignoreSearch ? withoutQuery(e.url) : e.url) != url) continue;
                out.beginArray();
                out.integer(static_cast<int64_t>(e.id));
                out.raw(e.header);
                out.endArray();
            }
        }
    }
    out.endArray();
    return ev::fromUtf8(out.str());
}

// (cache, id) -> the body, null when the entry has gone.
Value readBody(std::span<const Value> a) {
    const uint64_t number = u64At(a, 0);
    const uint64_t id = u64At(a, 1);
    std::vector<uint8_t> body;
    bool found = false;
    {
        // Read under the lock: an open file cannot be removed on Windows, so
        // a delete() must not come in between.
        std::lock_guard<std::mutex> lock(g_mu);
        CacheStore& s = storeHere();
        CacheFolder* c = cacheNumbered(s, number);
        if (c) readEntries(s, *c);
        const CacheEntry* entry = nullptr;
        for (size_t i = 0; c && i < c->entries.size(); ++i)
            if (c->entries[i].id == id) entry = &c->entries[i];
        if (entry) {
            const auto skip = static_cast<std::streamoff>(entry->header.size() + 1);
            std::ifstream in(fileOf(s, *c, id), std::ios::binary | std::ios::ate);
            const std::streamoff size = in.is_open() ? static_cast<std::streamoff>(in.tellg()) : 0;
            if (size >= skip) {
                body.resize(static_cast<size_t>(size - skip));
                in.seekg(skip);
                found = body.empty() ||
                        in.read(reinterpret_cast<char*>(body.data()), static_cast<std::streamsize>(body.size())).good();
            }
        }
    }
    if (!found) return ev::null();
    return ev::createArrayBuffer(std::span<const uint8_t>(body));
}

// (cache, header JSON, url, body, ids it takes the place of)
Value putEntry(std::span<const Value> a) {
    const uint64_t number = u64At(a, 0);
    CacheEntry e;
    e.header = ev::toUtf8(argAt(a, 1));
    e.url = ev::toUtf8(argAt(a, 2));
    const std::vector<uint64_t> replaced = idsAt(a, 4);
    std::vector<uint8_t> body;
    const uint8_t* data = nullptr;
    size_t size = 0, element = 0;
    if (ev::isObject(argAt(a, 3)) && bufferBytes(a[3], &data, &size, &element) && data) body.assign(data, data + size);

    std::lock_guard<std::mutex> lock(g_mu);
    CacheStore& s = storeHere();
    CacheFolder* c = cacheNumbered(s, number);
    if (!c) throw CacheFailure{"InvalidStateError", "the cache was deleted"};
    readEntries(s, *c);
    e.id = s.nextEntry++;
    const fs::path file = fileOf(s, *c, e.id);
    fs::path partial = file;
    partial += ".tmp";
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    {
        std::ofstream out(partial, std::ios::binary | std::ios::trunc);
        out << e.header << '\n';
        out.write(reinterpret_cast<const char*>(body.data()), static_cast<std::streamsize>(body.size()));
        out.flush();
        if (!out) ec = std::make_error_code(std::errc::io_error);
    }
    if (!ec) fs::rename(partial, file, ec);
    if (ec) {
        std::error_code gone;
        fs::remove(partial, gone);
        throw CacheFailure{"QuotaExceededError", "the entry cannot be written: " + ec.message()};
    }
    eraseFiles(s, *c, replaced);
    c->entries.push_back(std::move(e));
    return ev::undefined();
}

Value removeEntries(std::span<const Value> a) {
    const uint64_t number = u64At(a, 0);
    const std::vector<uint64_t> ids = idsAt(a, 1);
    std::lock_guard<std::mutex> lock(g_mu);
    CacheStore& s = storeHere();
    if (CacheFolder* c = cacheNumbered(s, number)) {
        readEntries(s, *c);
        eraseFiles(s, *c, ids);
    }
    return ev::undefined();
}

}  // namespace

void installCacheStorageModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    defNative(native, "open", 2, openCache);
    defNative(native, "remove", 1, deleteCache);
    defNative(native, "names", 0, cacheNames);
    defNative(native, "find", 3, findEntries);
    defNative(native, "body", 2, readBody);
    defNative(native, "put", 5, putEntry);
    defNative(native, "drop", 2, removeEntries);
    ev::setProperty(global.get(), "__bro_cache_storage", native.get());
    ev::runEntry(bro_cache_storage_main);
    ev::deleteProperty(global.get(), "__bro_cache_storage");
    adoptGlobalProperty("Cache");
    adoptGlobalProperty("CacheStorage");
    adoptGlobalProperty("caches", ev::GlobalKind::Readonly);
}

}  // namespace bro::bronze_host
