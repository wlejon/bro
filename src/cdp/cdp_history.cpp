// A page's navigation history, as Page.getNavigationHistory lists it and
// Page.navigateToHistoryEntry moves in it. window.history has the entries of
// one document (host_location.cpp); here they are strung together over the
// documents the page showed, each keeping its id for as long as it is there.

#include "cdp/cdp_host.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_events.h"
#include "dom/document.h"
#include "engine/engine.h"

#include <algorithm>
#include <cstdint>

namespace bro::cdp {

namespace {

namespace bh = bro::bronze_host;

struct Entry {
    int id = 0;
    uint64_t serial = 0;  // the document's own entry; 0 until it is asked
    std::string url, title;
};

struct PageHistory {
    std::vector<Entry> entries;
    size_t index = 0;
    size_t first = 0, count = 1;  // those of the document shown now
    uint64_t changes = 0;         // documentHistoryChanges, as of the last look
    size_t going = SIZE_MAX;      // the entry a client went to, being loaded
    bool reloading = false;
};

std::map<std::string, PageHistory> g_pages;  // by page target; page thread
int g_nextEntry = 1;

std::string withoutHash(const std::string& url) { return url.substr(0, url.find('#')); }

void getHistory(Host& h, const CallPtr& c) {
    const std::string page = h.pageOf(c);
    if (const Frame* f = h.frameById(page)) historySync(page, bh::compartmentDocument(f->comp));
    const auto it = g_pages.find(page);
    if (it == g_pages.end()) return h.fail(c, kServerError, "There is no page");
    h.reply(c, object([&](JsonOut& j) {
        j.key("currentIndex").integer(static_cast<int64_t>(it->second.index)).key("entries").beginArray();
        for (const Entry& e : it->second.entries) {
            j.beginObject().key("id").integer(e.id).key("url").string(e.url).key("userTypedURL").string(e.url);
            j.key("title").string(e.title).key("transitionType").string("typed").endObject();
        }
        j.endArray();
    }));
}

void goTo(Host& h, const CallPtr& c) {
    const std::string page = h.pageOf(c);
    const Frame* f = h.frameById(page);
    dom::Document* doc = f ? bh::compartmentDocument(f->comp) : nullptr;
    const auto it = g_pages.find(page);
    if (!doc || it == g_pages.end()) return h.fail(c, kServerError, "There is no page");
    historySync(page, doc);
    PageHistory& p = it->second;
    const int id = static_cast<int>(c->num("entryId"));
    const auto entry = std::find_if(p.entries.begin(), p.entries.end(), [&](const Entry& e) { return e.id == id; });
    if (entry == p.entries.end()) return h.fail(c, kInvalidParams, "No entry with passed id");
    const size_t to = static_cast<size_t>(entry - p.entries.begin());
    const std::string url = entry->url;

    if (to >= p.first && to < p.first + p.count) {
        // One of this document's: popstate, and no load.
        const bool sameUrl = url == f->url;
        if (to != p.index) {
            const bh::CompartmentScope realm(doc);
            bh::traverseDocumentHistory(doc, static_cast<int>(to) - static_cast<int>(p.index));
        }
        h.reply(c);
        // A URL that changes is told of when the document is next looked at.
        if (sameUrl) h.eventAt(page, "Page.navigatedWithinDocument", object([&](JsonOut& j) {
            j.key("frameId").string(page).key("url").string(url).key("navigationType").string("historyApi");
        }));
        return;
    }
    const bool app = f->comp == 0;
    if (!h.engine().navigateDocument(doc, url)) return h.fail(c, kServerError, "The page of that entry is gone");
    p.going = to;
    if (app) h.pageLeaving();
    h.reply(c);
    if (!app) settleWindows(h);
}

void reset(Host& h, const CallPtr& c) {
    const auto it = g_pages.find(h.pageOf(c));
    if (it != g_pages.end()) {
        PageHistory& p = it->second;
        // The document's other entries stay reachable by its own history.
        const Entry current = p.entries[p.index];
        p.entries = {current};
        p.index = p.first = 0;
        p.count = 1;
    }
    h.reply(c);
}

}  // namespace

void historyDocument(const std::string& page, const std::string& url) {
    PageHistory& p = g_pages[page];
    const bool went = p.going < p.entries.size() && withoutHash(p.entries[p.going].url) == withoutHash(url);
    if (went) {
        p.index = p.going;
    } else if (p.entries.empty() || (!p.reloading && p.entries[p.index].url != url)) {
        if (!p.entries.empty()) p.entries.resize(p.index + 1);
        p.entries.push_back({g_nextEntry++, 0, url, {}});
        p.index = p.entries.size() - 1;
    }
    p.entries[p.index].serial = 0;
    p.entries[p.index].url = url;
    p.first = p.index;
    p.count = 1;
    p.changes = 0;
    p.going = SIZE_MAX;
    p.reloading = false;
}

void historyReloading(const std::string& page) {
    if (const auto it = g_pages.find(page); it != g_pages.end()) it->second.reloading = true;
}

void historySync(const std::string& page, dom::Document* doc) {
    const auto it = g_pages.find(page);
    if (it == g_pages.end() || !doc) return;
    PageHistory& p = it->second;
    if (const uint64_t changes = bh::documentHistoryChanges(doc); changes != p.changes) {
        p.changes = changes;
        const bh::DocumentHistory now = bh::documentHistory(doc);
        std::vector<Entry> own;
        bool pushed = false;
        for (const auto& e : now.entries) {
            const Entry* had = nullptr;
            for (size_t i = p.first; i < p.first + p.count; ++i) {
                // The one it was loaded with has no serial yet: it is the first.
                if (p.entries[i].serial == e.serial || (p.entries[i].serial == 0 && own.empty())) had = &p.entries[i];
            }
            pushed = pushed || !had;
            own.push_back({had ? had->id : g_nextEntry++, e.serial, e.url, had ? had->title : std::string()});
        }
        // A new entry drops what was ahead, other documents' too.
        const auto from = p.entries.begin() + static_cast<std::ptrdiff_t>(p.first);
        const auto to = pushed ? p.entries.end() : from + static_cast<std::ptrdiff_t>(p.count);
        p.entries.insert(p.entries.erase(from, to), own.begin(), own.end());
        p.count = own.size();
        p.index = p.first + now.index;
    }
    p.entries[p.index].title = doc->title();
}

void historyForget(const std::string& page) { g_pages.erase(page); }

void registerHistoryMethods(Host& h) {
    h.on("Page.getNavigationHistory", getHistory);
    h.on("Page.navigateToHistoryEntry", goTo);
    h.on("Page.resetNavigationHistory", reset);
}

}  // namespace bro::cdp
