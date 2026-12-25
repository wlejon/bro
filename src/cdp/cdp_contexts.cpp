// Browser contexts: a client's own set of pages, whose cookies, localStorage
// and sessionStorage are neither the app's nor another context's. Each keeps
// them in a folder of its own, gone with it. Its pages are secondary windows
// (cdp_windows.cpp); the app's page is in the default context.

#include "cdp/cdp_host.h"

#include "bronze_host/host_cookies.h"
#include "bronze_host/host_storage.h"
#include "engine/engine.h"
#include "engine/window_host.h"
#include "util/log.h"

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <utility>

namespace bro::cdp {

namespace {

namespace fs = std::filesystem;

struct BrowserContext {
    std::string id, folder;
    uint64_t conn = 0;       // of the client that made it
    bool withClient = false;  // disposeOnDetach: it goes when that client does
    bool closing = false;
    CallPtr asked;           // Target.disposeBrowserContext, answered once its windows are gone
};

std::vector<BrowserContext> g_contexts;  // page thread

fs::path pathOf(const std::string& folder) { return fs::path(std::u8string(folder.begin(), folder.end())); }

BrowserContext* find(const std::string& id) {
    const auto it = std::find_if(g_contexts.begin(), g_contexts.end(), [&](const auto& b) { return b.id == id; });
    return it == g_contexts.end() || it->closing ? nullptr : &*it;
}

// What it kept, in memory and on disk. Its windows are gone by now.
void forget(const BrowserContext& b) {
    bronze_host::forgetHostStorage(b.folder);
    bronze_host::forgetCookieJar(b.folder);
    permissionsForgetContext(b.id);
    std::error_code ec;
    fs::remove_all(pathOf(b.folder), ec);
    if (ec) LOG_WARN("DevTools: %s could not be removed: %s", b.folder.c_str(), ec.message().c_str());
}

void create(Host& h, const CallPtr& c) {
    if (!c->str("proxyServer").empty()) return h.fail(c, kServerError, "bro has no proxy for a browser context");
    BrowserContext b;
    b.id = Host::newId();
    b.conn = c->conn;
    b.withClient = c->flag("disposeOnDetach");
    std::error_code ec;
    const fs::path folder = fs::temp_directory_path(ec) / ("bro-context-" + b.id);
    if (!ec) fs::create_directory(folder, ec);
    // What its pages keep is this user's alone to read.
    if (!ec) fs::permissions(folder, fs::perms::owner_all, fs::perm_options::replace, ec);
    if (ec) return h.fail(c, kServerError, "The context has no folder to keep its storage in: " + ec.message());
    const std::u8string name = folder.generic_u8string();
    b.folder.assign(name.begin(), name.end());
    const std::string id = b.id;
    g_contexts.push_back(std::move(b));
    h.reply(c, "{\"browserContextId\":" + JsonOut::quoted(id) + "}");
}

void closeWindows(Host& h, BrowserContext& b) {
    b.closing = true;
    for (const WindowPage& w : h.windows())
        if (w.context == b.id) h.engine().windowHosts().close(w.window);
}

void dispose(Host& h, const CallPtr& c) {
    BrowserContext* b = find(c->str("browserContextId"));
    if (!b) return h.fail(c, kInvalidParams, "Failed to find context with id " + c->str("browserContextId"));
    b->asked = c;
    closeWindows(h, *b);
    settleWindows(h);
    sweepContexts(h);
}

}  // namespace

const std::string* contextFolder(const std::string& id) {
    const BrowserContext* b = find(id);
    return b ? &b->folder : nullptr;
}

void sweepContexts(Host& h) {
    for (size_t i = 0; i < g_contexts.size();) {
        const std::string& id = g_contexts[i].id;
        const bool open = std::any_of(h.windows().begin(), h.windows().end(), [&](const WindowPage& w) { return w.context == id; });
        if (!g_contexts[i].closing || open) {
            ++i;
            continue;
        }
        const BrowserContext gone = std::move(g_contexts[i]);
        g_contexts.erase(g_contexts.begin() + static_cast<std::ptrdiff_t>(i));
        forget(gone);
        if (gone.asked) h.reply(gone.asked);
    }
}

void contextsDetached(Host& h, uint64_t conn) {
    bool any = false;
    for (BrowserContext& b : g_contexts) {
        if (!b.withClient || b.closing || b.conn != conn) continue;
        closeWindows(h, b);
        any = true;
    }
    if (!any) return;
    settleWindows(h);
    sweepContexts(h);
}

void contextsShutdown() {
    for (const BrowserContext& b : std::exchange(g_contexts, {})) forget(b);
}

void registerContextMethods(Host& h) {
    h.on("Target.createBrowserContext", create);
    h.on("Target.disposeBrowserContext", dispose);
    h.on("Target.getBrowserContexts", [](Host& h, const CallPtr& c) {
        // The app's page's own context is the default one, which is not listed.
        std::string list;
        for (const BrowserContext& b : g_contexts)
            if (!b.closing) list += (list.empty() ? "" : ",") + JsonOut::quoted(b.id);
        h.reply(c, "{\"browserContextIds\":[" + list + "],\"defaultBrowserContextId\":" + JsonOut::quoted(h.browserContext()) + "}");
    });
}

}  // namespace bro::cdp
