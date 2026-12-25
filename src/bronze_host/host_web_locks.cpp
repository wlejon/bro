// The lock table behind navigator.locks (host_web_locks.h). One process-wide
// table under a mutex: a request is granted as the table changes, and the
// grant is posted to the realm that asked, where js/web_locks.js runs the
// callback and releases the lock when it settles.

#include "bronze_host/host_web_locks.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_js_modules.h"
#include "util/json_out.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

extern "C" void bro_web_locks_main();

namespace bro::bronze_host {

namespace {

struct LockRequest {
    uint64_t id = 0;
    bool exclusive = true;
    std::string client;
    RealmLink link;
};

struct LockName {
    std::vector<LockRequest> held;
    std::deque<LockRequest> waiting;
};

using LockTable = std::map<std::pair<std::string, std::string>, LockName>;  // origin, name

std::mutex g_mu;
LockTable g_table;
uint64_t g_nextId = 1;

// What a change of the table leaves to tell, posted once the lock is let go.
struct Notice {
    RealmLink link;
    const char* what;
    uint64_t id;
};

void tell(const std::vector<Notice>& notices) {
    for (const Notice& n : notices) {
        postToRealm(n.link, [what = n.what, id = n.id] {
            const ev::Persistent word(ev::fromUtf8(what));
            const Value args[2] = {word.get(), ev::fromDouble(static_cast<double>(id))};
            callRealmHook("locks", args);
        });
    }
}

bool grantable(const LockName& n, bool exclusive) {
    if (n.held.empty()) return true;
    return !exclusive && !n.held.front().exclusive;
}

void grantWaiting(LockName& n, std::vector<Notice>& notices) {
    while (!n.waiting.empty() && grantable(n, n.waiting.front().exclusive)) {
        notices.push_back({n.waiting.front().link, "granted", n.waiting.front().id});
        n.held.push_back(std::move(n.waiting.front()));
        n.waiting.pop_front();
    }
}

void settle(LockTable::iterator it, std::vector<Notice>& notices) {
    grantWaiting(it->second, notices);
    if (it->second.held.empty() && it->second.waiting.empty()) g_table.erase(it);
}

std::string clientName(const RealmLink& link) {
    char text[64];
    std::snprintf(text, sizeof(text), "%s-%llx-%llx", link.page ? "page" : "worker",
                  static_cast<unsigned long long>(link.page ? link.epoch
                                                            : reinterpret_cast<uintptr_t>(link.box.get())),
                  static_cast<unsigned long long>(link.compartment));
    return text;
}

// (name, exclusive, ifAvailable, steal) -> the request's id. The answer comes
// to the hook: "granted", "unavailable", and "stolen" for a lock held.
Value requestLock(Value, std::span<const Value> a) {
    const std::string name = ev::toUtf8(argAt(a, 0));
    const bool ifAvailable = boolAt(a, 2);
    const bool steal = boolAt(a, 3);
    LockRequest request;
    request.exclusive = boolAt(a, 1);
    request.link = currentRealmLink();
    request.client = clientName(request.link);
    const std::string origin = currentWebOrigin().key();
    std::vector<Notice> notices;
    uint64_t id = 0;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        id = request.id = g_nextId++;
        LockName& n = g_table[{origin, name}];
        if (steal) {
            for (const LockRequest& h : n.held) notices.push_back({h.link, "stolen", h.id});
            n.held.clear();
            notices.push_back({request.link, "granted", id});
            n.held.push_back(std::move(request));
        } else if (ifAvailable && !(n.waiting.empty() && grantable(n, request.exclusive))) {
            notices.push_back({request.link, "unavailable", id});
        } else {
            n.waiting.push_back(std::move(request));
            grantWaiting(n, notices);
        }
    }
    tell(notices);
    return ev::fromDouble(static_cast<double>(id));
}

// (id): lets go of a lock held, or stops waiting for one. True when it was
// still waiting.
Value releaseLock(Value, std::span<const Value> a) {
    const uint64_t id = u64At(a, 0);
    std::vector<Notice> notices;
    bool waited = false;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        for (auto it = g_table.begin(); it != g_table.end(); ++it) {
            LockName& n = it->second;
            const auto is = [id](const LockRequest& r) { return r.id == id; };
            const bool held = std::erase_if(n.held, is) > 0;
            waited = std::erase_if(n.waiting, is) > 0;
            if (!held && !waited) continue;
            settle(it, notices);
            break;
        }
    }
    tell(notices);
    return ev::fromBool(waited);
}

void writeRequests(util::JsonOut& out, const std::string& name, const LockRequest& r) {
    out.beginObject();
    out.key("name").string(name);
    out.key("mode").string(r.exclusive ? "exclusive" : "shared");
    out.key("clientId").string(r.client);
    out.endObject();
}

Value queryLocks(Value, std::span<const Value>) {
    const std::string origin = currentWebOrigin().key();
    util::JsonOut held, pending;
    held.beginArray();
    pending.beginArray();
    {
        std::lock_guard<std::mutex> lock(g_mu);
        for (const auto& [key, n] : g_table) {
            if (key.first != origin) continue;
            for (const LockRequest& r : n.held) writeRequests(held, key.second, r);
            for (const LockRequest& r : n.waiting) writeRequests(pending, key.second, r);
        }
    }
    held.endArray();
    pending.endArray();
    return ev::fromUtf8("{\"held\":" + held.str() + ",\"pending\":" + pending.str() + "}");
}

}  // namespace

void releaseRealmLocks(const RealmLink& link) {
    std::vector<Notice> notices;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        const auto is = [&link](const LockRequest& r) { return r.link.sameRealm(link); };
        for (auto it = g_table.begin(); it != g_table.end();) {
            const auto here = it++;
            const size_t gone = std::erase_if(here->second.held, is) + std::erase_if(here->second.waiting, is);
            if (gone) settle(here, notices);
        }
    }
    tell(notices);
}

void installWebLocksModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook("locks", argAt(a, 0));
        return ev::undefined();
    });
    native.def("request", 4, requestLock);
    native.def("release", 1, releaseLock);
    native.def("query", 0, queryLocks);
    ev::setProperty(global.get(), "__bro_web_locks", native.get());
    ev::runEntry(bro_web_locks_main);
    ev::deleteProperty(global.get(), "__bro_web_locks");
    adoptGlobalProperty("Lock");
    adoptGlobalProperty("LockManager");
}

}  // namespace bro::bronze_host
