// Browser and Target: what there is to attach to, and the sessions that are.
// bro is one browser. The app's page is a tab with one page in it, and so is
// each secondary window (cdp_windows.cpp).

#include "cdp/cdp_host.h"

#include "bronze_host/host_compartment.h"
#include "engine/app_exe.h"
#include "engine/engine.h"
#include "engine/window_host.h"
#include "platform/window.h"
#include "util/interrupt.h"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace bro::cdp {

namespace {

namespace bh = bro::bronze_host;

const char* typeOf(Session::Kind kind) {
    switch (kind) {
    case Session::Kind::Browser: return "browser";
    case Session::Kind::Tab: return "tab";
    case Session::Kind::Page: return "page";
    }
    return "other";
}

// A TargetFilter: the first entry that names the type decides, and a type no
// entry names is left out. Without one: everything but browsers and tabs.
std::vector<Session::FilterEntry> filterOf(const JsonValue& v) {
    std::vector<Session::FilterEntry> out;
    if (!v.isArray()) return {{"browser", true}, {"tab", true}, {"", false}};
    for (const JsonValue& e : v.array) {
        Session::FilterEntry f;
        f.type = e.get("type").isString() ? e.get("type").string : std::string();
        f.exclude = e.get("exclude").boolean;
        out.push_back(std::move(f));
    }
    return out;
}

bool passes(const std::vector<Session::FilterEntry>& filter, Session::Kind kind) {
    for (const auto& f : filter)
        if (f.type.empty() || f.type == typeOf(kind)) return !f.exclude;
    return false;
}

struct Target {
    Session::Kind kind;
    std::string id;
    std::string tab;  // of a page
};

// The browser, then each tab and its page. A window is one once it has a
// document.
std::vector<Target> allTargets(Host& h) {
    std::vector<Target> out = {{Session::Kind::Browser, h.browserTarget(), {}},
                               {Session::Kind::Tab, h.tabTarget(), {}},
                               {Session::Kind::Page, h.pageTarget(), h.tabTarget()}};
    for (const WindowPage& w : h.windows()) {
        if (w.comp == 0) continue;
        out.push_back({Session::Kind::Tab, w.tab, {}});
        out.push_back({Session::Kind::Page, w.id, w.tab});
    }
    return out;
}

bool kindOf(Host& h, const std::string& targetId, Session::Kind& kind) {
    for (const Target& t : allTargets(h))
        if (t.id == targetId) return kind = t.kind, true;
    return false;
}

void quit(Host& h, const CallPtr& c, const char* result) {
    h.reply(c, result);
    if (!util::interrupted()) util::requestInterrupt();
}

// The app's page going is the app going; a window's, its window.
void closePage(Host& h, const CallPtr& c, const WindowPage* w, const char* result) {
    if (!w) return quit(h, c, result);
    h.engine().windowHosts().close(w->window);
    h.reply(c, result);
    settleWindows(h);
}

// CDP's window ids: 1 is the app's, the others follow the engine's.
int windowIdOf(const WindowPage* w) { return w ? static_cast<int>(w->window) + 1 : 1; }

std::string windowBounds(Host& h, uint64_t window) {
    int w = h.engine().viewportWidth(), t = h.engine().viewportHeight();
    if (const engine::WindowHost* host = window ? h.engine().windowHosts().byId(window) : nullptr) {
        w = host->width;
        t = host->height;
    } else if (platform::Window* win = h.engine().window();
               win && h.engine().displayMode() == engine::DisplayMode::Windowed) {
        win->getSize(w, t);
    }
    return object([&](JsonOut& j) {
        j.key("left").integer(0).key("top").integer(0).key("width").integer(w).key("height").integer(t);
        j.key("windowState").string("normal");
    });
}

void setWindowBounds(Host& h, const CallPtr& c) {
    const JsonValue& b = c->param("bounds");
    if (b.get("width").isNumber() && b.get("height").isNumber()) {
        const int w = static_cast<int>(b.get("width").number), t = static_cast<int>(b.get("height").number);
        if (w < 1 || t < 1) return h.fail(c, kInvalidParams, "Invalid bounds");
        engine::Engine& e = h.engine();
        const bool headless = e.displayMode() == engine::DisplayMode::Headless;
        const int id = static_cast<int>(c->num("windowId", 1));
        if (id > 1) {
            engine::WindowHost* host = e.windowHosts().byId(static_cast<uint64_t>(id - 1));
            if (!host || !host->window) return h.fail(c, kServerError, "Browser window not found");
            if (headless) e.windowHosts().resized(host->windowId, w, t);
            else host->window->setWindowSize(static_cast<uint32_t>(w), static_cast<uint32_t>(t));
        } else if (headless) {
            e.handleResize(w, t);
        } else if (platform::Window* win = e.window()) {
            win->setWindowSize(static_cast<uint32_t>(w), static_cast<uint32_t>(t));
        }
    }
    h.reply(c);
}

}  // namespace

void settleWindows(Host& h) {
    if (h.inScript()) return;  // the frames that follow it do
    if (h.engine().displayMode() == engine::DisplayMode::Headless) h.engine().flush();
    h.pollFrames();
}

std::string Host::targetInfo(const std::string& targetId) const {
    Session::Kind kind = Session::Kind::Page;
    std::string title = title_, url = url_.empty() ? std::string("bro://app/") : url_;
    if (targetId == browserId_) {
        kind = Session::Kind::Browser;
        title.clear();
        url.clear();
    } else if (targetId == tabTarget_) {
        kind = Session::Kind::Tab;
    }
    for (const WindowPage& w : windows_) {
        if (targetId != w.id && targetId != w.tab) continue;
        if (targetId == w.tab) kind = Session::Kind::Tab;
        title = w.title;
        url = w.url;
    }
    const bool browser = kind == Session::Kind::Browser;
    return object([&](JsonOut& j) {
        j.key("targetId").string(targetId).key("type").string(typeOf(kind));
        j.key("title").string(title).key("url").string(url);
        bool attached = false;
        for (const auto& s : sessions_) attached = attached || (s->targetId == targetId && !s->id.empty());
        j.key("attached").boolean(attached || browser).key("canAccessOpener").boolean(false);
        if (!browser) j.key("browserContextId").string(browserContext_);
    });
}

void Host::targetChanged() { targetChanged(pageTarget_); }

void Host::targetChanged(const std::string& pageId) {
    publishTargets();
    const WindowPage* w = windowOf(pageId);
    const std::string tab = w ? w->tab : tabTarget_;
    for (const auto& s : sessions_) {
        if (!s->discover) continue;
        if (passes(s->discoverFilter, Session::Kind::Tab))
            eventTo(*s, "Target.targetInfoChanged", "{\"targetInfo\":" + targetInfo(tab) + "}");
        if (passes(s->discoverFilter, Session::Kind::Page))
            eventTo(*s, "Target.targetInfoChanged", "{\"targetInfo\":" + targetInfo(pageId) + "}");
    }
}

void Host::windowAnnounce(const WindowPage& w) {
    const std::string tab = w.tab, page = w.id;
    publishTargets();
    std::vector<std::pair<uint64_t, std::string>> attaching;
    for (const auto& s : sessions_) {
        if (s->discover && passes(s->discoverFilter, Session::Kind::Tab))
            eventTo(*s, "Target.targetCreated", "{\"targetInfo\":" + targetInfo(tab) + "}");
        if (s->discover && passes(s->discoverFilter, Session::Kind::Page))
            eventTo(*s, "Target.targetCreated", "{\"targetInfo\":" + targetInfo(page) + "}");
        if (s->autoAttach) attaching.emplace_back(s->conn, s->id);
    }
    for (const auto& [conn, id] : attaching)
        if (Session* s = session(conn, id)) autoAttachFrom(*s);
}

void Host::windowForget(const std::string& pageId) {
    const WindowPage* w = windowOf(pageId);
    if (!w) return;
    const std::string tab = w->tab;
    const CallPtr asked = w->asked;
    const bool announced = w->comp != 0;
    if (asked) fail(asked, kServerError, "The window could not be opened");
    // Attached sessions are told; a connection to the page itself is closed.
    for (bool found = true; found;) {
        found = false;
        for (const auto& s : sessions_) {
            if (s->targetId != pageId && s->targetId != tab) continue;
            if (s->id.empty()) server_.close(s->conn);
            detach(*s);
            found = true;
            break;
        }
    }
    std::erase_if(contexts_, [&](const Context& c) {
        const Frame* f = frameOf(c.comp);
        return f && f->target == pageId;
    });
    std::erase_if(frames_, [&](const Frame& f) { return f.target == pageId; });
    std::erase_if(newDocumentScripts, [&](const NewDocumentScript& s) { return s.target == pageId; });
    fetchAt.erase(pageId);
    historyForget(pageId);
    permissionsForget(pageId);
    std::erase_if(windows_, [&](const WindowPage& o) { return o.id == pageId; });
    publishTargets();
    if (!announced) return;
    for (const auto& s : sessions_) {
        if (s->discover && passes(s->discoverFilter, Session::Kind::Page))
            eventTo(*s, "Target.targetDestroyed", "{\"targetId\":" + JsonOut::quoted(pageId) + "}");
        if (s->discover && passes(s->discoverFilter, Session::Kind::Tab))
            eventTo(*s, "Target.targetDestroyed", "{\"targetId\":" + JsonOut::quoted(tab) + "}");
    }
}

WindowPage* Host::windowOf(const std::string& targetId) {
    for (WindowPage& w : windows_)
        if (w.id == targetId || w.tab == targetId) return &w;
    return nullptr;
}

WindowPage* Host::windowOf(const CallPtr& call) {
    const Session* s = sessionOf(call);
    return s ? windowOf(s->targetId) : nullptr;
}

std::string Host::contextOf(const std::string& targetId) {
    const WindowPage* w = windowOf(targetId);
    return w && !w->context.empty() ? w->context : browserContext_;
}

std::string Host::pageOf(const CallPtr& call) {
    const WindowPage* w = windowOf(call);
    return w ? w->id : pageTarget_;
}

std::string Host::targetOf(uint64_t comp) {
    if (const Frame* f = frameOf(comp); f && !f->target.empty()) return f->target;
    for (const bh::Compartment* c = bh::compartmentById(comp); c && c->id != 0; c = c->parent) {
        if (c->kind != bh::CompartmentKind::Window) continue;
        for (const WindowPage& w : windows_)
            if (w.window == c->windowHostId) return w.id;
    }
    return pageTarget_;
}

void Host::eachSessionAt(const std::string& pageId, const std::string& domain,
                         const std::function<void(Session&)>& fn) {
    eachPageSession(domain, [&](Session& s) {
        if (s.targetId == pageId) fn(s);
    });
}

void Host::eventAt(const std::string& pageId, const std::string& method, std::string_view params) {
    eachSessionAt(pageId, method.substr(0, method.find('.')), [&](Session& s) { eventTo(s, method, params); });
}

bool Host::enabledAt(const std::string& pageId, const std::string& domain) const {
    return std::any_of(sessions_.begin(), sessions_.end(), [&](const auto& s) {
        return s->kind == Session::Kind::Page && s->targetId == pageId && s->domains.count(domain);
    });
}

void Host::connectionOpened(uint64_t conn, const std::string& path) {
    constexpr std::string_view kPage = "/devtools/page/";
    auto s = std::make_unique<Session>();
    s->conn = conn;
    s->kind = path.rfind(kPage, 0) == 0 ? Session::Kind::Page : Session::Kind::Browser;
    s->targetId = browserId_;
    if (s->kind == Session::Kind::Page) {
        const std::string id = path.substr(kPage.size());
        s->targetId = windowOf(id) ? id : pageTarget_;
    }
    sessions_.push_back(std::move(s));
}

void Host::connectionClosed(uint64_t conn) {
    std::erase_if(sessions_, [&](const std::unique_ptr<Session>& s) { return s->conn == conn; });
    std::erase_if(newDocumentScripts, [&](const NewDocumentScript& s) { return s.conn == conn; });
    tracingClosed(conn);
    if (sessions_.empty()) {
        // Nobody is left: the page is its own again.
        profilerClosed();
        bindings.clear();
        fetchAt.clear();
        extraHeaders = "{}";
        offline = false;
        permissionsReset();
        tellAgents("reset", "{}");
        resetEmulation(*this);
    }
    syncAgents();
}

std::string Host::attach(Session& from, const std::string& targetId) {
    auto s = std::make_unique<Session>();
    s->conn = from.conn;
    s->id = newId();
    kindOf(*this, targetId, s->kind);
    s->parent = from.id;
    s->targetId = targetId;
    const std::string id = s->id;
    sessions_.push_back(std::move(s));
    eventTo(from, "Target.attachedToTarget", object([&](JsonOut& j) {
        j.key("sessionId").string(id).key("targetInfo").raw(targetInfo(targetId));
        j.key("waitingForDebugger").boolean(false);
    }));
    return id;
}

// The sessions a detached one attached go with it.
void Host::detach(Session& s) {
    const uint64_t conn = s.conn;
    const std::string id = s.id, parent = s.parent, target = s.targetId;
    const bool own = id.empty();  // the connection's: nobody attached it
    for (bool found = true; found && !own;) {
        found = false;
        for (auto& other : sessions_) {
            if (other->conn == conn && !other->id.empty() && other->parent == id) {
                detach(*other);
                found = true;
                break;
            }
        }
    }
    std::erase_if(sessions_, [&](const auto& p) { return p->conn == conn && p->id == id; });
    std::erase_if(newDocumentScripts, [&](const auto& n) { return n.conn == conn && n.session == id; });
    if (own) return;
    if (Session* up = session(conn, parent)) {
        eventTo(*up, "Target.detachedFromTarget", object([&](JsonOut& j) {
            j.key("sessionId").string(id).key("targetId").string(target);
        }));
    }
}

// What a session's auto-attach reaches: the browser's, the tabs and pages its
// filter lets through; a tab's, its page.
void Host::autoAttachFrom(Session& from) {
    if (from.kind == Session::Kind::Page) return;
    const uint64_t conn = from.conn;
    const std::string id = from.id, tab = from.kind == Session::Kind::Tab ? from.targetId : std::string();
    for (const Target& t : allTargets(*this)) {
        if (t.kind == Session::Kind::Browser || (!tab.empty() && t.tab != tab)) continue;
        Session* self = session(conn, id);
        if (!self) return;
        const bool already = std::any_of(sessions_.begin(), sessions_.end(), [&](const auto& s) {
            return s->conn == conn && s->parent == id && s->targetId == t.id && !s->id.empty();
        });
        if (!already && passes(self->autoAttachFilter, t.kind)) attach(*self, t.id);
    }
}

void registerTargetMethods(Host& h) {
    h.on("Browser.getVersion", [](Host& h, const CallPtr& c) {
        h.reply(c, object([](JsonOut& j) {
            j.key("protocolVersion").string("1.3").key("product").string("Chrome/140.0.0.0");
            j.key("revision").string("@bro").key("jsVersion").string("14.0.0");
            j.key("userAgent").string("Mozilla/5.0 bro/" + engine::engineVersion() + " Chrome/140.0.0.0");
        }));
    });
    h.on("Browser.close", [](Host& h, const CallPtr& c) { quit(h, c, "{}"); });
    h.on("Page.close", [](Host& h, const CallPtr& c) { closePage(h, c, h.windowOf(c), "{}"); });
    h.on("Target.closeTarget", [](Host& h, const CallPtr& c) {
        const std::string id = c->str("targetId");
        const WindowPage* w = h.windowOf(id);
        if (!w && id != h.pageTarget() && id != h.tabTarget())
            return h.fail(c, kInvalidParams, "No target with given id found");
        closePage(h, c, w, "{\"success\":true}");
    });
    h.on("Browser.getWindowForTarget", [](Host& h, const CallPtr& c) {
        const WindowPage* w = c->has("targetId") ? h.windowOf(c->str("targetId")) : h.windowOf(c);
        h.reply(c, "{\"windowId\":" + std::to_string(windowIdOf(w)) + ",\"bounds\":" +
                       windowBounds(h, w ? w->window : 0) + "}");
    });
    h.on("Browser.getWindowBounds", [](Host& h, const CallPtr& c) {
        const int id = static_cast<int>(c->num("windowId", 1));
        if (id > 1 && !h.engine().windowHosts().byId(static_cast<uint64_t>(id - 1)))
            return h.fail(c, kServerError, "Browser window not found");
        h.reply(c, "{\"bounds\":" + windowBounds(h, id > 1 ? static_cast<uint64_t>(id - 1) : 0) + "}");
    });
    h.on("Browser.setWindowBounds", setWindowBounds);
    h.accept({"Browser.setDownloadBehavior", "Target.setRemoteLocations", "Target.activateTarget"});

    h.on("Target.getTargets", [](Host& h, const CallPtr& c) {
        const auto filter = filterOf(c->param("filter"));
        std::string list;
        for (const Target& t : allTargets(h))
            if (passes(filter, t.kind)) list += (list.empty() ? "" : ",") + h.targetInfo(t.id);
        h.reply(c, "{\"targetInfos\":[" + list + "]}");
    });
    h.on("Target.getTargetInfo", [](Host& h, const CallPtr& c) {
        std::string id = h.sessionOf(c)->targetId;
        Session::Kind kind = Session::Kind::Page;
        if (c->has("targetId")) id = c->str("targetId");
        if (!kindOf(h, id, kind)) return h.fail(c, kInvalidParams, "No target with given id found");
        h.reply(c, "{\"targetInfo\":" + h.targetInfo(id) + "}");
    });
    h.on("Target.getBrowserContexts", [](Host& h, const CallPtr& c) {
        // The page's own context is the default one, which this does not list.
        h.reply(c, "{\"browserContextIds\":[],\"defaultBrowserContextId\":" + JsonOut::quoted(h.browserContext()) + "}");
    });
    h.on("Target.createBrowserContext", [](Host& h, const CallPtr& c) {
        h.fail(c, kServerError, "bro runs one app in one context; there is no making another");
    });
    h.on("Target.setDiscoverTargets", [](Host& h, const CallPtr& c) {
        Session* s = h.sessionOf(c);
        s->discover = c->flag("discover");
        s->discoverFilter = filterOf(c->param("filter"));
        if (s->discover) {
            for (const Target& t : allTargets(h))
                if (passes(s->discoverFilter, t.kind))
                    h.eventTo(*s, "Target.targetCreated", "{\"targetInfo\":" + h.targetInfo(t.id) + "}");
        }
        h.reply(c);
    });
    h.on("Target.setAutoAttach", [](Host& h, const CallPtr& c) {
        Session* s = h.sessionOf(c);
        s->autoAttach = c->flag("autoAttach");
        if (s->autoAttach && !c->flag("flatten"))
            return h.fail(c, kInvalidParams, "Only flat protocol is supported (pass flatten: true)");
        s->autoAttachFilter = filterOf(c->param("filter"));
        // A tab's auto-attach is for the page it holds, whatever the default says.
        if (s->autoAttach) h.autoAttachFrom(*s);
        h.reply(c);
    });
    h.on("Target.attachToTarget", [](Host& h, const CallPtr& c) {
        const std::string target = c->str("targetId");
        Session::Kind kind = Session::Kind::Page;
        if (!kindOf(h, target, kind)) return h.fail(c, kInvalidParams, "No target with given id found");
        if (!c->flag("flatten"))
            return h.fail(c, kInvalidParams, "Only flat protocol is supported (pass flatten: true)");
        const std::string id = h.attach(*h.sessionOf(c), target);
        h.reply(c, "{\"sessionId\":" + JsonOut::quoted(id) + "}");
    });
    h.on("Target.attachToBrowserTarget", [](Host& h, const CallPtr& c) {
        const std::string id = h.attach(*h.sessionOf(c), h.browserTarget());
        h.reply(c, "{\"sessionId\":" + JsonOut::quoted(id) + "}");
    });
    h.on("Target.detachFromTarget", [](Host& h, const CallPtr& c) {
        const std::string id = c->has("sessionId") ? c->str("sessionId") : c->session;
        Session* s = id.empty() ? nullptr : h.session(c->conn, id);
        if (!s) return h.fail(c, kInvalidParams, "No session with given id");
        h.reply(c);
        h.detach(*s);
        h.syncAgents();
    });
    h.on("SystemInfo.getInfo", [](Host& h, const CallPtr& c) {
        h.reply(c, "{\"gpu\":{\"devices\":[],\"driverBugWorkarounds\":[],\"videoDecoding\":[],\"videoEncoding\":[],"
                   "\"imageDecoding\":[]},\"modelName\":\"\",\"modelVersion\":\"\",\"commandLine\":\"\"}");
    });
}

}  // namespace bro::cdp
