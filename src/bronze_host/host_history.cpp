// Navigation and `history`.
//
// Each document has entries: a URL and a state. A frame's are its <iframe>'s,
// and stay as it loads one page after another; the app's page and a window's
// begin again with every page. Every entry was made at a step of the history
// the page has together with its frames, which back(), forward() and go() move
// through: at a step, each document is at its last entry made up to then. So
// going back undoes whatever was last done, in whichever document that was,
// and a new entry anywhere drops the steps ahead everywhere.
//
// An entry of the page a document shows is gone to in place (popstate, then
// hashchange as a task when the fragment is another); one of another page of
// its frame loads that page.

#include "bronze_host/host_history.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_fragment.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_navigation.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_window_message.h"
#include "bronze_host/host_worker_msg.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/node_handle.h"
#include "engine/engine.h"
#include "util/remote_asset.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

struct HistoryEntry {
    std::string url;
    // A clone of what script gave, in the realm of the document that shows it;
    // once a frame has loaded another page it is read back from `kept`.
    ev::Persistent state;
    bool stateHere = true;
    std::shared_ptr<const Message> kept;
    uint64_t serial = 0;
    uint64_t id = 0;
    uint64_t step = 0;
    uint64_t page = 0;  // the same for the entries of one loaded page
    float scrollY = 0.0f;
    bool manualScroll = false;  // history.scrollRestoration
};

// Why a frame's document is being replaced, for the one that comes.
enum class Loading { None, Replace, Reload, Traverse };

struct SessionHistory {
    std::vector<std::shared_ptr<HistoryEntry>> entries;
    size_t index = 0;
    uint64_t changes = 0;  // documentHistoryChanges
    uint64_t step = 0;     // of the top document's: where the page and its frames are
    Loading loading = Loading::None;
    size_t going = 0;      // the entry a Traverse loads
    bool ended = false;    // the frame left its page
};
using HistoryRef = std::shared_ptr<SessionHistory>;

uint64_t nextHistorySerial() {
    static uint64_t serial = 0;  // page thread
    return ++serial;
}

std::shared_ptr<HistoryEntry> firstEntry(const std::string& url, uint64_t step) {
    auto entry = std::make_shared<HistoryEntry>();
    entry->url = url;
    entry->state.set(ev::null());
    entry->serial = entry->id = nextHistorySerial();
    entry->page = nextHistorySerial();
    entry->step = step;
    return entry;
}

HistoryRef historyOf(dom::Document* doc) {
    auto& slot = doc->hostSlots()["history"];
    if (!slot) {
        auto h = std::make_shared<SessionHistory>();
        h->entries.push_back(firstEntry(documentUrl(doc), 0));
        h->changes = nextHistorySerial();
        slot = h;
    }
    return std::static_pointer_cast<SessionHistory>(slot);
}

// ---- a page and its frames ------------------------------------------------------

const Compartment* topOf(const Compartment* c) {
    while (c->kind == CompartmentKind::Frame && c->parent && c->hostElement) c = c->parent;
    return c;
}

dom::Document* topDocumentOf(dom::Document* doc) {
    dom::Document* top = compartmentDocument(topOf(compartmentForDocument(doc))->id);
    return top ? top : doc;
}

struct Shown {
    dom::Document* doc;
    HistoryRef history;
};

// The top document `top` and the documents of the frames under it.
std::vector<Shown> documentsUnder(dom::Document* top) {
    std::vector<Shown> out{{top, historyOf(top)}};
    const Compartment* root = topOf(compartmentForDocument(top));
    for (const Compartment* c : allCompartments()) {
        if (c == root || c->dying || topOf(c) != root) continue;
        if (dom::Document* doc = compartmentDocument(c->id); doc && doc != top) out.push_back({doc, historyOf(doc)});
    }
    return out;
}

std::vector<uint64_t> stepsOf(const std::vector<Shown>& shown) {
    std::vector<uint64_t> steps;
    for (const Shown& s : shown)
        for (const auto& entry : s.history->entries) steps.push_back(entry->step);
    std::sort(steps.begin(), steps.end());
    steps.erase(std::unique(steps.begin(), steps.end()), steps.end());
    return steps;
}

// Where `h` is at a step. A frame that came later is at its first entry.
size_t indexAt(const SessionHistory& h, uint64_t step) {
    size_t at = 0;
    for (size_t i = 0; i < h.entries.size(); ++i)
        if (h.entries[i]->step <= step) at = i;
    return at;
}

// Drops the steps after the present one in every document under `top`, and
// answers a new one, which is the present one from here on.
uint64_t beginStep(dom::Document* top) {
    const uint64_t now = historyOf(top)->step;
    for (const Shown& s : documentsUnder(top)) {
        SessionHistory& h = *s.history;
        h.entries[h.index]->step = std::min(h.entries[h.index]->step, now);
        if (h.index + 1 == h.entries.size()) continue;
        h.entries.resize(h.index + 1);
        h.changes = nextHistorySerial();
    }
    return historyOf(top)->step = now + 1;
}

// ---- states ---------------------------------------------------------------------

bool isFrameDocument(dom::Document* doc) {
    const Compartment* c = compartmentForDocument(doc);
    return c->kind == CompartmentKind::Frame && c->document == doc;
}

// `state` is a clone already. A frame's is kept apart from its realm too, as
// far as bytes can say it.
void setState(HistoryEntry& entry, const ev::Persistent& state, bool inFrame) {
    entry.state.set(state.get());
    if (!inFrame || ev::isNull(state.get()) || ev::isUndefined(state.get())) return;
    auto kept = std::make_shared<Message>();
    bool written = false;
    const ev::CallResult r = ev::catchThrow([&]() -> Value {
        written = serializeMessage(state.get(), std::span<const Value>(), *kept, CloneTarget::Wire);
        return ev::undefined();
    });
    if (written && !r.thrown) entry.kept = kept;
}

// In the realm of the document that shows it.
Value stateOf(HistoryEntry& entry) {
    if (!entry.stateHere) {
        entry.stateHere = true;
        entry.state.set(ev::null());
        if (entry.kept) {
            const ev::CallResult r = ev::catchThrow([&] { return deserializeMessage(*entry.kept); });
            if (!r.thrown) entry.state.set(r.value);
        }
    }
    return entry.state.get();
}

// ---- entries --------------------------------------------------------------------

bool isAppPage(dom::Document* doc) {
    engine::Engine* eng = hostEngine();
    return eng && eng->document() == doc;
}

void keepScroll(dom::Document* doc, SessionHistory& h) {
    if (isAppPage(doc)) h.entries[h.index]->scrollY = rootScrollY();
}

// Adds (or, `replace`, replaces) the current entry with one for `url` of the
// page shown, and makes `url` the document's.
void addEntry(dom::Document* doc, const std::string& url, const ev::Persistent& state, bool replace) {
    const HistoryRef h = historyOf(doc);
    keepScroll(doc, *h);
    const std::shared_ptr<HistoryEntry> was = h->entries[h->index];
    auto entry = std::make_shared<HistoryEntry>();
    entry->url = url;
    setState(*entry, state, isFrameDocument(doc));
    entry->id = nextHistorySerial();
    entry->page = was->page;
    entry->scrollY = was->scrollY;
    entry->manualScroll = was->manualScroll;
    if (replace) {
        entry->serial = was->serial;
        entry->step = was->step;
        h->entries[h->index] = entry;
    } else {
        entry->serial = nextHistorySerial();
        entry->step = beginStep(topDocumentOf(doc));
        h->entries.push_back(entry);
        h->index = h->entries.size() - 1;
    }
    h->changes = nextHistorySerial();
    doc->setUrl(url);
}

// ---- events ---------------------------------------------------------------------

// Fires a trusted `type` event of class `className` at the document's window,
// the caller's fields its init (PopStateEvent's state, HashChangeEvent's URLs).
void fireWindowEvent(dom::Document* doc, const char* className, const char* type,
                     const std::vector<std::pair<const char*, ev::Persistent>>& fields) {
    ev::Persistent init(ev::createObject());
    for (const auto& [name, value] : fields) init.set(ev::setProperty(init.get(), name, value.get()));
    const ev::Persistent evt(hostMakeEvent(className, type, init.get()));
    if (ev::isObject(evt.get())) hostDispatchToWindowOf(doc, evt.get(), /*trusted=*/true);
}

void firePopState(dom::Document* doc, HistoryEntry& entry) {
    const CompartmentScope realm(doc);
    if (!realm.entered()) return;
    const ev::Persistent state(stateOf(entry));
    fireWindowEvent(doc, "PopStateEvent", "popstate", {{"state", state}});
}

// Runs `task` later with compartment `home`'s document, if it is the one that
// has the history `of` still.
template <typename Task>
void laterIn(dom::Document* doc, Task task) {
    const uint64_t home = compartmentForDocument(doc)->id;
    postHostTask([home, of = std::weak_ptr<SessionHistory>(historyOf(doc)), task = std::move(task)] {
        const HistoryRef h = of.lock();
        dom::Document* now = h ? compartmentDocument(home) : nullptr;
        if (now && historyOf(now) == h) task(now);
    });
}

void queueHashChange(dom::Document* doc, const std::string& oldUrl, const std::string& newUrl) {
    laterIn(doc, [oldUrl, newUrl](dom::Document* now) {
        const CompartmentScope realm(now);
        if (!realm.entered()) return;
        const ev::Persistent oldV(ev::fromUtf8(oldUrl)), newV(ev::fromUtf8(newUrl));
        fireWindowEvent(now, "HashChangeEvent", "hashchange", {{"oldURL", oldV}, {"newURL", newV}});
    });
}

// ---- loading --------------------------------------------------------------------

// Loads `url` in the place of `doc`; `why` is for the frame's next document.
void load(dom::Document* doc, const std::string& url, Loading why) {
    engine::Engine* eng = hostEngine();
    if (!eng) return;
    const HistoryRef h = historyOf(doc);
    h->loading = why;
    // A page written in the frame's srcdoc is the frame's own to load.
    const bool loads = url.compare(0, 12, "about:srcdoc") == 0 ? eng->iframes().reloadForDocument(doc)
                                                               : eng->navigateDocument(doc, url);
    // An http(s) page is the system browser's, and this document stays.
    if (!loads || url.compare(0, 4, "http") == 0) h->loading = Loading::None;
}

// location.reload(), history.go(0): the frame's document reloads its frame, the
// app's the app.
void reloadDocument(dom::Document* doc) {
    engine::Engine* eng = hostEngine();
    if (!doc || !eng) return;
    NavigationAsk ask;
    ask.type = "reload";
    ask.url = documentUrl(doc);
    const NavigationAnswer answer = askNavigation(doc, ask);
    if (answer == NavigationAnswer::Intercepted) navigationCommitted(doc, ask.type);
    if (answer != NavigationAnswer::Go) return;
    if (isFrameDocument(doc) && !hasNoAddress(ask.url)) {
        // The page it shows, wherever it navigated to since its src was loaded.
        load(doc, ask.url, Loading::Reload);
        if (historyOf(doc)->loading == Loading::Reload) return;
    }
    historyOf(doc)->loading = Loading::Reload;
    if (!eng->iframes().reloadForDocument(doc) && doc == eng->document()) eng->requestAppReload();
}

// ---- traversal ------------------------------------------------------------------

// `doc` to entry `to` of its history, which every listener agreed to.
void moveTo(dom::Document* doc, const HistoryRef& h, size_t to) {
    const std::shared_ptr<HistoryEntry> entry = h->entries[to];  // kept: a listener may push entries
    if (entry->page != h->entries[h->index]->page) {
        h->going = to;
        load(doc, entry->url, Loading::Traverse);
        return;
    }
    const std::string oldUrl = documentUrl(doc);
    keepScroll(doc, *h);
    h->index = to;
    h->changes = nextHistorySerial();
    doc->setUrl(entry->url);
    updateFragmentTarget(doc, entry->url);
    navigationCommitted(doc, "traverse");
    if (!dom::Document::isLiveDocument(doc)) return;
    firePopState(doc, *entry);
    if (!dom::Document::isLiveDocument(doc)) return;
    if (!entry->manualScroll && isAppPage(doc) && h->entries[h->index] == entry) {
        hostEngine()->flushLayoutForRead(doc);
        scrollRootTo(entry->scrollY);
    }
    if (entry->url != oldUrl && withoutFragment(entry->url) == withoutFragment(oldUrl))
        queueHashChange(doc, oldUrl, entry->url);
}

// The page `top` and its frames, all to where they were at `step`.
void goToStep(dom::Document* top, uint64_t step) {
    struct Move {
        Shown at;
        size_t to;
        std::shared_ptr<HistoryEntry> entry;
    };
    std::vector<Move> moves;
    for (Shown& s : documentsUnder(top)) {
        const size_t to = indexAt(*s.history, step);
        if (to != s.history->index) moves.push_back({s, to, s.history->entries[to]});
    }
    for (const Move& m : moves) {
        if (!dom::Document::isLiveDocument(m.at.doc)) return;
        const std::string url = documentUrl(m.at.doc);
        NavigationAsk ask;
        ask.type = "traverse";
        ask.url = m.entry->url;
        ask.sameDocument = m.entry->page == m.at.history->entries[m.at.history->index]->page;
        ask.hashChange = ask.sameDocument && ask.url != url && withoutFragment(ask.url) == withoutFragment(url);
        ask.index = static_cast<int>(m.to);
        if (askNavigation(m.at.doc, ask) == NavigationAnswer::Stop) return;
    }
    // A listener may have navigated meanwhile.
    const auto there = [](const Move& m) {
        return dom::Document::isLiveDocument(m.at.doc) && historyOf(m.at.doc) == m.at.history &&
               m.to < m.at.history->entries.size() && m.at.history->entries[m.to] == m.entry;
    };
    if (!dom::Document::isLiveDocument(top) || !std::all_of(moves.begin(), moves.end(), there)) return;
    historyOf(top)->step = step;
    for (const Move& m : moves)
        if (there(m)) moveTo(m.at.doc, m.at.history, m.to);
}

// back / forward / go, once the script that asked is done.
void traverseBy(dom::Document* doc, int delta) {
    if (!doc) return;
    if (delta == 0) return reloadDocument(doc);
    laterIn(topDocumentOf(doc), [delta](dom::Document* top) {
        const std::vector<uint64_t> steps = stepsOf(documentsUnder(top));
        const auto after = std::upper_bound(steps.begin(), steps.end(), historyOf(top)->step);
        const std::ptrdiff_t now = after == steps.begin() ? 0 : after - steps.begin() - 1;
        const std::ptrdiff_t to = now + delta;
        if (to >= 0 && to < static_cast<std::ptrdiff_t>(steps.size())) goToStep(top, steps[static_cast<size_t>(to)]);
    });
}

// pushState / replaceState: the document's URL becomes `url` (resolved; it
// must stay in the app's origin) with no load. The state is cloned first, and
// one that cannot be is a DataCloneError with nothing changed.
Value changeState(dom::Document* doc, std::span<const Value> a, bool replace) {
    if (!doc) return ev::undefined();
    const ev::Persistent given(argAt(a, 0)), none(ev::undefined());
    ev::Persistent state(ev::undefined()), ports(ev::undefined());
    cloneForPostMessage(given, none, state, ports);
    std::string url = documentUrl(doc);
    const Value urlV = argAt(a, 2);
    if (!ev::isUndefined(urlV) && !ev::isNull(urlV)) {
        url = util::resolveUrl(url, ev::toUtf8(urlV));
        const std::string root = std::string(kAppOrigin) + "/";
        if (url.compare(0, root.size(), root) != 0) {
            return ev::throwValue(hostMakeDomError(
                "SecurityError", std::string(replace ? "replaceState" : "pushState") + ": '" + url +
                                     "' is not of the page's origin " + kAppOrigin));
        }
    }
    NavigationAsk ask;
    ask.type = replace ? "replace" : "push";
    ask.url = url;
    ask.sameDocument = true;
    if (askNavigation(doc, ask) == NavigationAnswer::Stop) return ev::undefined();
    addEntry(doc, url, state, replace);
    navigationCommitted(doc, ask.type);
    return ev::undefined();
}

HistoryRef historyAt(uint64_t home) {
    dom::Document* doc = compartmentDocument(home);
    return doc ? historyOf(doc) : nullptr;
}

}  // namespace

void navigateDocumentTo(dom::Document* doc, const std::string& href, bool replace, dom::Element* source) {
    if (!doc) return;
    const std::string current = documentUrl(doc);
    // An about: page has no address to resolve against but its frame's page's.
    const bool fragment = hasNoAddress(current) && !href.empty() && href[0] == '#';
    const std::string url = hasNoAddress(href) ? href
                            : fragment       ? withoutFragment(current) + href
                            : util::resolveUrl(hasNoAddress(current) ? documentBaseUrl(doc) : current, href);
    // A fragment of this page: the URL changes in place.
    const bool inPlace = url.find('#') != std::string::npos && withoutFragment(url) == withoutFragment(current);
    replace = replace || url == current;
    NavigationAsk ask;
    ask.type = replace ? "replace" : "push";
    ask.url = url;
    ask.sameDocument = inPlace;
    ask.hashChange = inPlace && url != current;
    ask.userInitiated = source != nullptr;
    ask.source = source;
    const NavigationAnswer answer = askNavigation(doc, ask);
    if (answer == NavigationAnswer::Stop) return;
    const bool intercepted = answer == NavigationAnswer::Intercepted;
    if (!inPlace && !intercepted) {
        load(doc, url, replace ? Loading::Replace : Loading::None);
        return;
    }
    addEntry(doc, url, ev::Persistent(ev::null()), replace);
    if (intercepted) {  // its handlers scroll
        navigationCommitted(doc, ask.type);
        return;
    }
    const HistoryRef h = historyOf(doc);
    const std::shared_ptr<HistoryEntry> entry = h->entries[h->index];
    navigationCommitted(doc, ask.type);
    if (!dom::Document::isLiveDocument(doc)) return;
    firePopState(doc, *entry);
    if (!dom::Document::isLiveDocument(doc)) return;
    if (h->entries[h->index] == entry) {
        const CompartmentScope realm(doc);
        if (realm.entered()) scrollToFragment(doc, url);
    }
    // A scroll listener may have ended the page.
    if (url != current && dom::Document::isLiveDocument(doc)) queueHashChange(doc, current, url);
}

Value makeHistory(uint64_t home) {
    ObjectBuilder hist;
    hist.accessor("length", [home](Value, std::span<const Value>) -> Value {
        dom::Document* doc = compartmentDocument(home);
        return ev::fromDouble(doc ? static_cast<double>(stepsOf(documentsUnder(topDocumentOf(doc))).size()) : 1.0);
    }, nullptr);
    hist.accessor("state", [home](Value, std::span<const Value>) -> Value {
        const HistoryRef h = historyAt(home);
        return h ? stateOf(*h->entries[h->index]) : ev::null();
    }, nullptr);
    hist.accessor("scrollRestoration",
        [home](Value, std::span<const Value>) -> Value {
            const HistoryRef h = historyAt(home);
            return ev::fromUtf8(h && h->entries[h->index]->manualScroll ? "manual" : "auto");
        },
        [home](Value, std::span<const Value> a) -> Value {
            const std::string how = ev::toUtf8(argAt(a, 0));
            const HistoryRef h = historyAt(home);
            if (h && (how == "auto" || how == "manual")) h->entries[h->index]->manualScroll = how == "manual";
            return ev::undefined();
        });
    hist.def("back", 0, [home](Value, std::span<const Value>) -> Value {
        traverseBy(compartmentDocument(home), -1);
        return ev::undefined();
    });
    hist.def("forward", 0, [home](Value, std::span<const Value>) -> Value {
        traverseBy(compartmentDocument(home), 1);
        return ev::undefined();
    });
    hist.def("go", 0, [home](Value, std::span<const Value> a) -> Value {
        traverseBy(compartmentDocument(home), i32At(a, 0));
        return ev::undefined();
    });
    hist.def("pushState", 2, [home](Value, std::span<const Value> a) -> Value {
        return changeState(compartmentDocument(home), a, false);
    });
    hist.def("replaceState", 2, [home](Value, std::span<const Value> a) -> Value {
        return changeState(compartmentDocument(home), a, true);
    });
    return hist.get();
}

void openFrameHistory(Compartment& c) {
    if (c.kind != CompartmentKind::Frame || !c.hostElement || !c.document) return;
    dom::Document* const doc = c.document;
    dom::Element* const el = c.hostElement;
    dom::Document* const owner = el->document();
    dom::Document* const top = topDocumentOf(doc);
    if (!owner || top == doc) return;
    const std::string url = documentUrl(doc);
    const std::string key = "history of frame " + std::to_string(el->nodeId());
    HistoryRef h = std::static_pointer_cast<SessionHistory>(owner->hostSlots()[key]);
    if (!h || h->ended) {
        h = std::make_shared<SessionHistory>();
        h->entries.push_back(firstEntry(url, historyOf(top)->step));
    } else {
        const Loading why = std::exchange(h->loading, Loading::None);
        if (why == Loading::Traverse && h->going < h->entries.size()) h->index = h->going;
        const std::shared_ptr<HistoryEntry> was = h->entries[h->index];
        const bool stays = why == Loading::Traverse || why == Loading::Reload || (why == Loading::None && url == was->url);
        if (stays) {
            // The URL script gave it since, unless that is not what was loaded.
            if (withoutFragment(url) == withoutFragment(was->url)) doc->setUrl(was->url);
            else was->url = url;
        } else if (why == Loading::Replace || (h->entries.size() == 1 && was->url.compare(0, 11, "about:blank") == 0)) {
            // The blank page a frame begins with is no place to go back to.
            const auto entry = firstEntry(url, was->step);
            entry->serial = was->serial;
            h->entries[h->index] = entry;
        } else {
            // beginStep walks this document with the others, by its slot.
            doc->hostSlots()["history"] = h;
            h->entries.push_back(firstEntry(url, beginStep(top)));
            h->index = h->entries.size() - 1;
        }
    }
    h->changes = nextHistorySerial();
    owner->hostSlots()[key] = h;
    doc->hostSlots()["history"] = h;
    c.teardownHooks.push_back([h, at = dom::ElementHandle(owner, el)] {
        for (const auto& entry : h->entries) {
            entry->state.set(ev::undefined());
            entry->stateHere = false;
        }
        const dom::Element* frame = at.get();
        h->ended = !frame || !dom::isConnected(frame);
    });
}

DocumentHistory documentHistory(dom::Document* doc) {
    DocumentHistory out;
    if (!doc) return out;
    const HistoryRef h = historyOf(doc);
    const uint64_t page = h->entries[h->index]->page;
    for (const auto& entry : h->entries)
        out.entries.push_back({entry->serial, entry->url, entry->id, entry->page == page});
    out.index = h->index;
    return out;
}

uint64_t documentHistoryChanges(dom::Document* doc) {
    if (!doc) return 0;
    const auto& slots = doc->hostSlots();
    const auto it = slots.find("history");
    return it == slots.end() || !it->second ? 0 : std::static_pointer_cast<SessionHistory>(it->second)->changes;
}

void traverseDocumentHistory(dom::Document* doc, int delta) {
    if (!doc || delta == 0) return;
    const HistoryRef h = historyOf(doc);
    const std::ptrdiff_t to = static_cast<std::ptrdiff_t>(h->index) + delta;
    if (to < 0 || to >= static_cast<std::ptrdiff_t>(h->entries.size())) return;
    goToStep(topDocumentOf(doc), h->entries[static_cast<size_t>(to)]->step);
}

void navigateFromScript(dom::Document* doc, const std::string& href, bool replace) {
    navigateDocumentTo(doc, href, replace);
}

void reloadFromScript(dom::Document* doc) { reloadDocument(doc); }

}  // namespace bro::bronze_host
