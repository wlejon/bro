// Frames, execution contexts and the page's lifecycle: what a client is told
// as documents come, load and go.
//
// The app's document is the main frame, its id the page target's. An <iframe>
// and an <appview> are frames of it while they show a document, known by
// their element, so that a frame that loads another page stays the same frame.

#include "cdp/cdp_host.h"

#include "bronze_host/host_compartment.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "util/time.h"

#include <algorithm>
#include <utility>

namespace bro::cdp {

namespace {

namespace bh = bro::bronze_host;

// How long the network is quiet before a page is "idle", as Chrome has it.
constexpr double kQuietMs = 500;

std::string withoutFragment(const std::string& url) { return url.substr(0, url.find('#')); }

std::string fragmentOf(const std::string& url) {
    const size_t hash = url.find('#');
    return hash == std::string::npos ? std::string() : url.substr(hash);
}

std::string originOf(const std::string& url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string::npos) return "://";
    return url.substr(0, url.find('/', scheme + 3));
}

bool isWindow(const bh::Compartment* c) { return c->kind == bh::CompartmentKind::Window; }

// Whether `c` is shown in a page: every compartment up to the app's or a
// window's is a frame or an appview (a panel's is not).
bool inPage(const bh::Compartment* c) {
    for (; c && c->id != 0; c = c->parent) {
        if (c->dying) return false;
        if (isWindow(c)) return true;
        if (c->kind != bh::CompartmentKind::Frame && c->kind != bh::CompartmentKind::AppView) return false;
    }
    return c != nullptr;
}

std::string urlOfCompartment(uint64_t comp) {
    const dom::Document* doc = bh::compartmentDocument(comp);
    return doc && !doc->url().empty() ? doc->url() : std::string("about:blank");
}

}  // namespace

Frame* Host::frameOf(uint64_t comp) {
    for (Frame& f : frames_)
        if (f.comp == comp) return &f;
    return nullptr;
}

Frame* Host::frameById(const std::string& id) {
    for (Frame& f : frames_)
        if (f.id == id) return &f;
    return nullptr;
}

const Context* Host::context(int id) const {
    for (const Context& c : contexts_)
        if (c.id == id) return &c;
    return nullptr;
}

const Context* Host::contextNamed(uint64_t comp, const std::string& world) const {
    for (const Context& c : contexts_)
        if (c.comp == comp && c.world == world) return &c;
    return nullptr;
}

std::string Host::frameJson(const Frame& f) const {
    return object([&](JsonOut& j) {
        j.key("id").string(f.id);
        if (!f.parent.empty()) j.key("parentId").string(f.parent);
        j.key("loaderId").string(f.loaderId);
        if (!f.name.empty()) j.key("name").string(f.name);
        j.key("url").string(withoutFragment(f.url));
        if (const std::string hash = fragmentOf(f.url); !hash.empty()) j.key("urlFragment").string(hash);
        j.key("domainAndRegistry").string("").key("securityOrigin").string(originOf(f.url));
        j.key("mimeType").string("text/html").key("secureContextType").string("Secure");
        j.key("crossOriginIsolatedContextType").string("NotIsolated").key("gatedAPIFeatures").beginArray().endArray();
    });
}

std::string Host::contextJson(const Context& c) const {
    std::string frame, origin;
    for (const Frame& f : frames_) {
        if (f.comp != c.comp) continue;
        frame = f.id;
        origin = originOf(f.url);
    }
    return object([&](JsonOut& j) {
        j.key("id").integer(c.id).key("origin").string(origin).key("name").string(c.world);
        j.key("uniqueId").string(c.uniqueId).key("auxData").beginObject();
        j.key("isDefault").boolean(c.world.empty());
        j.key("type").string(c.world.empty() ? "default" : "isolated").key("frameId").string(frame).endObject();
    });
}

int Host::addContext(uint64_t comp, const std::string& world) {
    if (const Context* have = contextNamed(comp, world)) return have->id;
    Context c;
    c.id = nextContext_++;
    c.uniqueId = newId();
    c.comp = comp;
    c.world = world;
    contexts_.push_back(c);
    eventAt(targetOf(comp), "Runtime.executionContextCreated", "{\"context\":" + contextJson(c) + "}");
    if (world.empty()) syncAgentContexts();
    return c.id;
}

std::string Host::nextLoader(Frame& f) {
    if (f.nextLoader.empty()) f.nextLoader = newId();
    return f.nextLoader;
}

void Host::dropFrame(uint64_t comp) {
    const std::string target = targetOf(comp);
    for (auto it = contexts_.begin(); it != contexts_.end();) {
        if (it->comp != comp) {
            ++it;
            continue;
        }
        eventAt(target, "Runtime.executionContextDestroyed", object([&](JsonOut& j) {
            j.key("executionContextId").integer(it->id).key("executionContextUniqueId").string(it->uniqueId);
        }));
        it = contexts_.erase(it);
    }
}

// The contexts a document starts with: the page's own, and every world a
// new-document script names.
static void addContexts(Host& h, uint64_t comp) {
    h.addContext(comp, {});
    const std::string target = h.targetOf(comp);
    for (const auto& s : h.newDocumentScripts)
        if (!s.world.empty() && s.target == target) h.addContext(comp, s.world);
}

void Host::pollFrames() {
    if (!engine_ || pageLoading_) return;
    pollWindows();
    std::vector<bh::Compartment*> live;
    for (bh::Compartment* c : bh::allCompartments())
        if (inPage(c) && hasAgent(c->id)) live.push_back(c);

    // Gone, or showing another document now.
    for (size_t i = 0; i < frames_.size();) {
        Frame& f = frames_[i];
        const bool here = std::any_of(live.begin(), live.end(), [&](const auto* c) { return c->id == f.comp; });
        if (here) {
            ++i;
            continue;
        }
        dropFrame(f.comp);
        const WindowPage* window = f.parent.empty() ? windowOf(f.id) : nullptr;
        const auto next = std::find_if(live.begin(), live.end(), [&](const bh::Compartment* c) {
            if (window) return isWindow(c) && c->windowHostId == window->window;
            return c->hostElement && c->hostElement == f.host && !frameOf(c->id);
        });
        if (next == live.end()) {
            if (window) {  // between two documents
                ++i;
                continue;
            }
            eventAt(f.target, "Page.frameDetached", "{\"frameId\":" + JsonOut::quoted(f.id) + ",\"reason\":\"remove\"}");
            frames_.erase(frames_.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        f.comp = (*next)->id;
        f.loaderId = nextLoader(f);
        f.nextLoader.clear();
        f.domReady = f.loaded = f.idle = false;
        f.url = urlOfCompartment(f.comp);
        if (window) {
            historyDocument(f.id, f.url);
            eventAt(f.target, "Page.frameStartedLoading", "{\"frameId\":" + JsonOut::quoted(f.id) + "}");
            lifecycle(f, "init");
        }
        eventAt(f.target, "Page.frameNavigated", "{\"frame\":" + frameJson(f) + ",\"type\":\"Navigation\"}");
        documentLoaded(f);
        if (window) {
            eventAt(f.target, "DOM.documentUpdated", "{}");
            lifecycle(f, "commit");
            applyMediaEmulation(*this);
        }
        const uint64_t comp = f.comp;
        syncAgentContexts();
        addContexts(*this, comp);
        ++i;
    }

    for (bh::Compartment* c : live) {
        if (frameOf(c->id)) continue;
        Frame f;
        f.comp = c->id;
        f.host = c->hostElement;
        WindowPage* window = isWindow(c) ? windowOf(targetOf(c->id)) : nullptr;
        if (isWindow(c) && !window) continue;
        f.id = c->id == 0 ? pageTarget_ : window ? window->id : newId();
        f.target = f.id;
        f.loaderId = newId();
        f.url = c->id == 0 ? engine_->pageUrl() : urlOfCompartment(c->id);
        if (c->id == 0 && f.url.empty()) f.url = "bro://app/";
        if (c->hostElement) f.name = c->hostElement->getAttribute("name");
        if (c->id != 0 && !window) {
            const Frame* parent = c->parent ? frameOf(c->parent->id) : nullptr;
            if (!parent) continue;  // it comes first; the next poll finds this one
            f.parent = parent->id;
            f.target = parent->target;
        }
        frames_.push_back(f);
        if (f.parent.empty()) historyDocument(f.id, f.url);
        if (c->id != 0) {
            if (!window) eventAt(f.target, "Page.frameAttached", object([&](JsonOut& j) {
                j.key("frameId").string(f.id).key("parentFrameId").string(f.parent);
            }));
            eventAt(f.target, "Page.frameNavigated", "{\"frame\":" + frameJson(f) + ",\"type\":\"Navigation\"}");
            documentLoaded(f);
        }
        syncAgentContexts();
        addContexts(*this, c->id);
        if (!window) continue;
        applyMediaEmulation(*this);
        server_.setWantTick(true);
        // Found again: what was sent above may have changed the list.
        window = windowOf(f.id);
        if (window && window->asked) {
            const CallPtr asked = std::exchange(window->asked, nullptr);
            reply(asked, "{\"targetId\":" + JsonOut::quoted(f.id) + "}");
        }
    }
}

// A reload or a navigation, before the new document is read: the old one's
// realm is swept, its modules gone, and the page's scripts have not run.
void Host::pageStarting() {
    for (auto it = waitingAt_.begin(); it != waitingAt_.end();) {
        if (auto call = waiting_.find(it->first); call != waiting_.end()) {
            fail(call->second, kServerError, "Execution context was destroyed.");
            waiting_.erase(call);
        }
        it = waitingAt_.erase(it);
    }
    debuggerPageStarting();
    interceptionPageStarting();
    pageLeaving_ = false;
    pageLoading_ = true;
    loadingSince_ = util::currentTimeMs();
    domReady_ = loaded_ = almostIdle_ = idle_ = false;
    inFlight_ = 0;
    server_.setWantTick(true);

    // The app's windows closed with its page.
    while (!windows_.empty()) windowForget(std::string(windows_.back().id));
    contexts_.clear();
    eventAt(pageTarget_, "Runtime.executionContextsCleared", "{}");
    std::erase_if(frames_, [](const Frame& f) { return f.comp != 0; });
    if (frames_.empty()) {
        Frame f;
        f.id = f.target = pageTarget_;
        frames_.push_back(f);
    }
    Frame& f = frames_.front();
    f.loaderId = nextLoader(f);
    f.nextLoader.clear();
    f.url = engine_->pageUrl().empty() ? std::string("bro://app/") : engine_->pageUrl();
    url_ = f.url;
    historyDocument(pageTarget_, f.url);

    event("Page.frameStartedLoading", "{\"frameId\":" + JsonOut::quoted(f.id) + "}");
    lifecycle("init");
    event("Page.frameNavigated", "{\"frame\":" + frameJson(f) + ",\"type\":\"Navigation\"}");
    documentLoaded(f);
    event("DOM.documentUpdated", "{}");
    lifecycle("commit");
    targetChanged();
    tellAgent(0, "pageGone", "{}");
    std::erase_if(nodeOwner_, [](const auto& e) { return e.second == 0; });
    syncAgentContexts();
    addContexts(*this, 0);
    installBindings(0);
    runNewDocumentScripts(0);
}

// The same document in the same realm, empty: its contexts stay, and its load
// is told of again from the start.
void Host::documentOpened(uint64_t comp) {
    Frame* f = frameOf(comp);
    if (!f || pageLoading_) return;
    if (comp == 0) domReady_ = loaded_ = almostIdle_ = idle_ = false;
    else f->domReady = f->loaded = f->idle = false;
    server_.setWantTick(true);
    eventAt(f->target, "Page.frameStartedLoading", "{\"frameId\":" + JsonOut::quoted(f->id) + "}");
    eventAt(f->target, "Page.documentOpened", "{\"frame\":" + frameJson(*f) + "}");
    lifecycle(*f, "init");
    eventAt(f->target, "DOM.documentUpdated", "{}");
}

void Host::lifecycleTo(const Session& s,const Frame& f, const char* name) {
    if (!s.lifecycle) return;
    eventTo(s, "Page.lifecycleEvent", object([&](JsonOut& j) {
        j.key("frameId").string(f.id).key("loaderId").string(f.loaderId).key("name").string(name);
        j.key("timestamp").raw(number(monotonicSeconds()));
    }));
}

void Host::lifecycle(const Frame& f, const char* name) {
    eachSessionAt(f.target, "Page", [&](Session& s) { lifecycleTo(s, f, name); });
    // Its style sheets are there by then, before its load event is told of.
    if (std::string_view(name) == "DOMContentLoaded" && enabledAt(f.target, "CSS")) tellAgent(f.comp, "syncSheets", "{}");
}

void Host::lifecycle(const char* name) {
    if (!frames_.empty()) lifecycle(frames_.front(), name);
}

// What a client that turns the events on has missed, as Chrome replays it.
void Host::replayLifecycle(const Session& s) {
    for (const Frame& f : frames_) {
        if (f.target != s.targetId) continue;
        const bool page = f.comp == 0;
        lifecycleTo(s, f, "commit");
        if (page ? domReady_ : f.domReady) lifecycleTo(s, f, "DOMContentLoaded");
        if (page ? loaded_ : f.loaded) lifecycleTo(s, f, "load");
        if (page ? almostIdle_ : f.idle) lifecycleTo(s, f, "networkAlmostIdle");
        if (page ? idle_ : f.idle) lifecycleTo(s, f, "networkIdle");
    }
}

// The frames' documents and the windows'. Their network is the page's: they
// are idle with it.
void Host::pollChildDocuments() {
    for (Frame& f : frames_) {
        if (f.comp == 0) continue;
        dom::Document* doc = bh::compartmentDocument(f.comp);
        if (!doc || doc->readyState() == "loading") continue;
        WindowPage* window = f.parent.empty() ? windowOf(f.id) : nullptr;
        if (window) {
            historySync(f.id, doc);
            // It changed its own URL or title.
            const std::string url = urlOfCompartment(f.comp), title = doc->title();
            const bool moved = url != f.url;
            if (moved) {
                f.url = url;
                eventAt(f.target, "Page.navigatedWithinDocument", object([&](JsonOut& j) {
                    j.key("frameId").string(f.id).key("url").string(url).key("navigationType").string("other");
                }));
            }
            if (url != window->url || title != window->title) {
                window->url = url;
                window->title = title;
                targetChanged(f.id);
            }
        }
        if (f.idle) continue;
        const std::string stamp = "{\"timestamp\":" + number(monotonicSeconds()) + "}";
        if (!f.domReady) {
            f.domReady = true;
            if (window) eventAt(f.target, "Page.domContentEventFired", stamp);
            lifecycle(f, "DOMContentLoaded");
        }
        if (!f.loaded && doc->readyState() == "complete") {
            f.loaded = true;
            if (window) eventAt(f.target, "Page.loadEventFired", stamp);
            lifecycle(f, "load");
            eventAt(f.target, "Page.frameStoppedLoading", "{\"frameId\":" + JsonOut::quoted(f.id) + "}");
        }
        if (f.loaded && idle_) {
            f.idle = true;
            lifecycle(f, "networkAlmostIdle");
            lifecycle(f, "networkIdle");
        }
    }
}

void Host::pollDocument() {
    if (!engine_) return;
    dom::Document* doc = engine_->document();
    if (!doc) return;
    const std::string& state = doc->readyState();
    if (state == "loading") return;
    if (pageLoading_) {
        // Its module scripts may still be compiling, which pumps frames: the
        // page is handed to clients once it is whole.
        if (state != "complete") return;
        applyMediaEmulation(*this);  // a new document has the viewer's own
        pageLoading_ = false;
        pollFrames();
    }
    const std::string stamp = "{\"timestamp\":" + number(monotonicSeconds()) + "}";
    const double now = util::currentTimeMs();
    if (!domReady_) {
        domReady_ = true;
        event("Page.domContentEventFired", stamp);
        lifecycle("DOMContentLoaded");
    }
    if (!loaded_ && state == "complete") {
        loaded_ = true;
        quietSince_ = almostQuietSince_ = now;
        event("Page.loadEventFired", stamp);
        lifecycle("load");
        if (!frames_.empty())
            event("Page.frameStoppedLoading", "{\"frameId\":" + JsonOut::quoted(frames_.front().id) + "}");
    }
    if (loaded_ && !idle_) {
        if (inFlight_ > 2) almostQuietSince_ = now;
        if (inFlight_ > 0) quietSince_ = now;
        if (!almostIdle_ && now - almostQuietSince_ >= kQuietMs) {
            almostIdle_ = true;
            lifecycle("networkAlmostIdle");
        }
        if (now - quietSince_ >= kQuietMs) {
            idle_ = true;
            lifecycle("networkIdle");
        }
    }
    pollChildDocuments();
    const bool settled = std::all_of(frames_.begin(), frames_.end(), [](const Frame& f) { return f.comp == 0 || f.idle; });
    server_.setWantTick(!idle_ || !settled || screencasting());

    historySync(pageTarget_, doc);
    // The page changed its own URL (history.pushState, a hash) or its title.
    std::string url = doc->url().empty() ? std::string("bro://app/") : doc->url();
    std::string title = doc->title();
    const bool moved = url != url_, renamed = title != title_;
    if (!moved && !renamed) return;
    url_ = std::move(url);
    title_ = std::move(title);
    if (moved && !frames_.empty()) {
        frames_.front().url = url_;
        event("Page.navigatedWithinDocument", object([&](JsonOut& j) {
            j.key("frameId").string(frames_.front().id).key("url").string(url_).key("navigationType").string("other");
        }));
    }
    targetChanged();
}

}  // namespace bro::cdp
