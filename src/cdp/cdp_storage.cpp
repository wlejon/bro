// What the application panel shows: which storage a call is about, the events
// of localStorage and sessionStorage, and clearing. The realm's agent reads and
// writes them (agent_storage_js.cpp); cookies are cdp_network.cpp's.

#include "cdp/cdp_host.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_storage.h"

#include <cstdlib>

namespace bro::cdp {

namespace {

namespace bh = bro::bronze_host;

const std::string kAppKey = "bro://app/";

uint64_t mainOf(Host& h, const std::string& page) {
    const WindowPage* w = h.windowOf(page);
    return w ? w->comp : 0;
}

// The storage key of a document: its page's, or, for one that keeps its own
// (an <appview>'s), that with its compartment.
std::string storageKeyOf(Host& h, uint64_t comp) {
    const bh::Compartment* own = bh::compartmentById(comp);
    const bh::Compartment* main = bh::compartmentById(mainOf(h, h.targetOf(comp)));
    return own && main && own->storageFolder != main->storageFolder ? kAppKey + "^" + std::to_string(comp) : kAppKey;
}

// Hands a call to the agent of the document whose storage it names.
void toStorage(Host& h, const CallPtr& c) {
    const JsonValue& id = c->param("storageId");
    std::string key = c->str("storageKey");
    for (const char* name : {"storageKey", "securityOrigin"})
        if (key.empty() && id.get(name).isString()) key = id.get(name).string;
    uint64_t comp = mainOf(h, h.pageOf(c));
    if (const std::string cache = c->str("cacheId"); !cache.empty()) comp = std::strtoull(cache.c_str(), nullptr, 10);
    else if (const size_t own = key.find('^'); own != std::string::npos) comp = std::strtoull(key.c_str() + own + 1, nullptr, 10);
    if (!h.hasAgent(comp) || h.targetOf(comp) != h.pageOf(c))
        return h.fail(c, kServerError, "Frame tree node for given frame not found");
    h.toAgent(comp, c);
}

void clearData(Host& h, const CallPtr& c) {
    const std::string types = "," + c->str("storageTypes") + ",";
    const bool cookies = types.find(",cookies,") != std::string::npos || types.find(",all,") != std::string::npos;
    if (cookies && !clearCookies(h, c)) return;
    toStorage(h, c);
}

// A document changed its localStorage or sessionStorage, in the middle of its
// script.
void changed(bool session, const std::optional<std::string>& key, const std::optional<std::string>& oldValue,
             const std::optional<std::string>& value) {
    Host& h = Host::get();
    if (!h.serving() || !h.hasEngine() || !bh::onPageRealmThread()) return;
    const uint64_t comp = bh::currentCompartmentId();
    const std::string page = h.targetOf(comp);
    if (!h.enabledAt(page, "DOMStorage")) return;
    const char* method = !key       ? "DOMStorage.domStorageItemsCleared"
                         : !value   ? "DOMStorage.domStorageItemRemoved"
                         : oldValue ? "DOMStorage.domStorageItemUpdated"
                                    : "DOMStorage.domStorageItemAdded";
    h.eventAt(page, method, object([&](JsonOut& j) {
        const std::string storage = storageKeyOf(h, comp);
        j.key("storageId").beginObject().key("securityOrigin").string(storage).key("storageKey").string(storage);
        j.key("isLocalStorage").boolean(!session).endObject();
        if (key) j.key("key").string(*key);
        if (key && value && oldValue) j.key("oldValue").string(*oldValue);
        if (key && value) j.key("newValue").string(*value);
    }));
}

void getStorageKey(Host& h, const CallPtr& c) {
    uint64_t comp = mainOf(h, h.pageOf(c));
    if (const std::string id = c->str("frameId"); !id.empty()) {
        const Frame* f = h.frameById(id);
        if (!f) return h.fail(c, kServerError, "Frame tree node for given frame not found");
        comp = f->comp;
    }
    const std::string key = storageKeyOf(h, comp);
    h.reply(c, object([&](JsonOut& j) { j.key("storageKey").string(key); }));
}

}  // namespace

void registerStorageMethods(Host& h) {
    for (const std::string domain : {"DOMStorage", "IndexedDB", "CacheStorage"}) {
        h.on(domain + ".enable", [domain](Host& h, const CallPtr& c) {
            h.sessionOf(c)->domains.insert(domain);
            h.reply(c);
        });
        h.on(domain + ".disable", [domain](Host& h, const CallPtr& c) {
            h.sessionOf(c)->domains.erase(domain);
            h.reply(c);
        });
    }
    for (const char* name :
         {"DOMStorage.getDOMStorageItems", "DOMStorage.setDOMStorageItem", "DOMStorage.removeDOMStorageItem",
          "DOMStorage.clear", "IndexedDB.requestDatabaseNames", "IndexedDB.requestDatabase", "IndexedDB.requestData",
          "IndexedDB.getMetadata", "IndexedDB.clearObjectStore", "IndexedDB.deleteObjectStoreEntries",
          "IndexedDB.deleteDatabase", "CacheStorage.requestCacheNames", "CacheStorage.requestEntries",
          "CacheStorage.requestCachedResponse", "CacheStorage.deleteCache", "CacheStorage.deleteEntry",
          "Storage.getUsageAndQuota"})
        h.on(name, toStorage);
    for (const char* name : {"Storage.clearDataForOrigin", "Storage.clearDataForStorageKey"}) h.on(name, clearData);
    for (const char* name : {"Storage.getStorageKey", "Storage.getStorageKeyForFrame"}) h.on(name, getStorageKey);
    // A panel asks again when it is looked at: these change nothing.
    h.accept({"Storage.trackCacheStorageForOrigin", "Storage.trackCacheStorageForStorageKey",
              "Storage.trackIndexedDBForOrigin", "Storage.trackIndexedDBForStorageKey",
              "Storage.untrackCacheStorageForOrigin", "Storage.untrackCacheStorageForStorageKey",
              "Storage.untrackIndexedDBForOrigin", "Storage.untrackIndexedDBForStorageKey"});
    bh::setStorageWatcher(&changed);
}

}  // namespace bro::cdp
