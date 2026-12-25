// The agent view (docs/agent-view.md): what an agent sees and operates as
// text. `view` lists the windows and the elements of the focused one with
// handles (wN, N.M); actions name those handles and answer with the diff
// their effect made.
//
// Every bro serves its own document's view. The display server (an engine
// running a window manager: bro --drm, or the headless shell host) also
// lists the windows of the session and fetches each app's view from that
// app's own control endpoint (found by its process id), moving the app's
// rects into screen coordinates. Fetches run on threads; the engine thread
// only assembles, so a slow app costs the shell no frames.
//
// The text model (lines, revisions, diffs) is agent_view.h; the document
// walk is view_document.h; handle actions and inspection live in
// control_view_actions.cpp.

#include "engine/agent_view.h"
#include "engine/app_runtime.h"
#include "engine/control.h"
#include "engine/control_view_internal.h"
#include "engine/control_view_watch.h"
#include "engine/engine.h"
#include "dom/document.h"
#include "platform/control_protocol.h"

#include <brolink/paths.h>
#include <brolink/wire.h>

#include <brocompositor/api.h>
#include <brocompositor/window_manager.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <thread>

namespace bro::engine {

namespace control_view {

namespace {

namespace control = platform::control;
using view::Item;
using view::Snapshot;

std::map<const ControlServer*, std::unique_ptr<ViewState>> g_states;

std::string appName(Engine& e) {
    std::string app = currentApp().id;
    if (app.empty()) app = std::filesystem::path(e.appDir()).filename().string();
    return app.empty() ? "bro" : app;
}

Item windowLine(const WinInfo& w) {
    Item it;
    it.handle = "w" + std::to_string(w.n);
    it.role = w.appId.empty() ? "app" : w.appId;
    if (w.focused) it.flags = "*";
    it.name = w.title;
    if (w.minimized) it.extra = "min";
    it.hasRect = true;
    it.x = w.x;
    it.y = w.y;
    it.w = w.w;
    it.h = w.h;
    return it;
}

// This process's own window line: w0, the shell or the app.
Item ownLine(ControlServer& s, bool display, bool focused) {
    Engine& e = s.engine();
    Item it;
    it.handle = "w0";
    it.role = display ? "shell" : appName(e);
    if (focused) it.flags = "*";
    if (dom::Document* d = e.document()) it.name = d->title();
    it.hasRect = true;
    it.w = static_cast<float>(e.viewportWidth());
    it.h = static_cast<float>(e.viewportHeight());
    return it;
}

// This document's elements as `window`'s, from the cache while nothing changed.
bool localElements(ControlServer& s, int window, uint32_t root, int from, int count, Snapshot& out) {
    Engine& e = s.engine();
    dom::Document* doc = e.document();
    if (!doc) return true;
    e.flushLayoutForRead(doc);
    ViewState& st = stateOf(s);
    auto& c = st.local;
    const std::string key = std::to_string(window) + ":" + std::to_string(root) + ":" + std::to_string(from) + ":" +
                            std::to_string(count);
    // The page's own viewport: the window less a menu bar (or a docked
    // inspector); its rects move by that inset into window coordinates.
    const float vw = static_cast<float>(e.contentWidth()), vh = static_cast<float>(e.contentHeight());
    const float insetX = static_cast<float>(e.contentLeft()), insetY = static_cast<float>(e.contentTop());
    const std::string cacheKey = key + "@" + std::to_string(e.contentLeft()) + "," + std::to_string(e.contentTop());
    const float sx = doc->viewportScrollX(), sy = doc->viewportScrollY();
    const void* focus = doc->activeElement();
    // A terminal's output changes no DOM; its screen is part of the key.
    const uint64_t terminals = DocumentView::terminalsSignature();
    if (c.valid && c.epoch == doc->mutationEpoch() && c.focus == focus && c.vw == vw && c.vh == vh && c.sx == sx &&
        c.sy == sy && c.terminals == terminals && c.key == cacheKey) {
        out.insert(out.end(), c.items.begin(), c.items.end());
        return true;
    }
    DocumentView::Options opt;
    opt.window = window;
    opt.root = root;
    opt.from = from;
    opt.count = count;
    Snapshot items;
    const bool whole = st.doc.build(doc, DocumentView::Viewport{vw, vh, sx, sy}, opt, items);
    if (root && items.empty()) return false;
    for (Item& it : items) {
        it.x += insetX;
        it.y += insetY;
    }
    c.valid = true;
    c.epoch = doc->mutationEpoch();
    c.focus = focus;
    c.vw = vw;
    c.vh = vh;
    c.sx = sx;
    c.sy = sy;
    c.terminals = terminals;
    c.key = cacheKey;
    c.items = items;
    out.insert(out.end(), items.begin(), items.end());
    (void)whole;
    return true;
}

// An app's reply, moved into the desktop: handles 0.M become N.M, rects
// move from its viewport into its window's frame.
void placeAppItems(const WinInfo& w, const Snapshot& app, Snapshot& out) {
    float vw = 0, vh = 0;
    for (const Item& it : app)
        if (it.handle == "w0") {
            vw = it.w;
            vh = it.h;
        }
    const float sx = vw > 0 ? w.w / vw : 1.0f, sy = vh > 0 ? w.h / vh : 1.0f;
    const std::string prefix = std::to_string(w.n) + ".";
    for (const Item& it : app) {
        if (it.isWindow()) continue;
        Item m = it;
        m.handle = prefix + std::to_string(view::elementOf(it.handle));
        m.x = w.x + it.x * sx;
        m.y = w.y + it.y * sy;
        m.w = it.w * sx;
        m.h = it.h * sy;
        out.push_back(std::move(m));
    }
}

// The scope a `view` argument names.
bool scopeFor(ControlServer& s, const ControlCallPtr& call, Scope& sc, std::string& why) {
    const std::string t = call->arg(0);
    if (t.empty()) {
        sc = defaultScope(aggregates(s) ? desktopWindows(s) : std::vector<WinInfo>{});
        return true;
    }
    if (view::isWindowHandle(t)) {
        sc.key = t;
        sc.windows.insert(view::windowOf(t));
        return true;
    }
    if (view::isElementHandle(t)) {
        sc.windows.insert(view::windowOf(t));
        sc.pageWindow = view::windowOf(t);
        sc.pageRoot = view::elementOf(t);
        sc.from = std::max(0, static_cast<int>(call->number("from", 0)));
        sc.count = std::clamp(static_cast<int>(call->number("count", 20)), 1, 400);
        sc.key = t + ":" + std::to_string(sc.from) + ":" + std::to_string(sc.count);
        return true;
    }
    why = "view [wN | N.M] [--since=rN] [--from=K] [--count=20] [--rects]: '" + t + "' is not a handle";
    return false;
}

void cmdView(ControlServer& s, const ControlCallPtr& call) {
    Scope sc;
    std::string why;
    if (!scopeFor(s, call, sc, why)) return call->fail(why);
    const uint64_t since = parseRev(call->option("since"));
    const std::string ifChanged = call->option("if-changed");
    const bool rects = call->flag("rects");
    const bool json = call->flag("json");
    const std::string excludeActor = call->option("exclude-actor");
    const double waitSec = std::clamp(call->number("wait", 0.0), 0.0, 30.0);
    ControlServer* server = &s;
    collectView(s, sc, [server, call, sc, since, ifChanged, rects, json, excludeActor, waitSec](
                           Snapshot snap, std::vector<WinInfo>, std::string err) {
        if (!err.empty()) return call->fail(err);
        ViewState& st = stateOf(*server);
        const uint64_t rev = st.history.commit(sc.key, std::move(snap));
        if (!ifChanged.empty()) {
            if (parseRev(ifChanged) == rev)
                return call->ok(json ? view::formatJsonReply(st.history, sc.key, rev, rects, excludeActor)
                                     : view::noChange(rev));
            return call->ok(json ? view::formatJsonReply(st.history, sc.key, 0, rects, excludeActor)
                                 : st.history.reply(sc.key, 0, rects));
        }
        const bool unchanged = (since > 0) &&
            (rev == since || st.history.onlyActorSince(sc.key, since, excludeActor));
        if (unchanged && waitSec > 0.0) {
            view_watch::WatchSpec ws{sc.key, since, rects, json, excludeActor, server->clockMs() + waitSec * 1000.0};
            view_watch::startLongPoll(
                *server, call, std::move(ws),
                [server, sc](std::function<void(Snapshot, std::string)> cb) {
                    collectView(*server, sc, [cb = std::move(cb)](Snapshot sn, std::vector<WinInfo>, std::string e) {
                        cb(std::move(sn), std::move(e));
                    });
                },
                [server, key = sc.key](Snapshot sn) { return stateOf(*server).history.commit(key, std::move(sn)); },
                [server]() -> const view::History& { return stateOf(*server).history; });
            return;
        }
        call->ok(json ? view::formatJsonReply(st.history, sc.key, since, rects, excludeActor)
                      : st.history.reply(sc.key, since, rects, excludeActor));
    });
}

void cmdWindows(ControlServer& s, const ControlCallPtr& call) {
    const bool display = aggregates(s);
    auto wins = display ? desktopWindows(s) : std::vector<WinInfo>{};
    bool clientFocused = false;
    for (const auto& w : wins) clientFocused = clientFocused || w.focused;
    std::string out = view::formatItem(ownLine(s, display, !clientFocused), false) + "\n";
    for (const auto& w : wins) out += view::formatItem(windowLine(w), false) + "\n";
    call->ok(out);
}

}  // namespace

// ---------------------------------------------------------------------------
// State & Windows (the display server's)
// ---------------------------------------------------------------------------

ViewState& stateOf(ControlServer& s) {
    auto& p = g_states[&s];
    if (!p) p = std::make_unique<ViewState>();
    return *p;
}

// Whether this engine is the session's display (a compositor of its own,
// or the desktop shell over the system's) with a window manager to list.
bool aggregates(ControlServer& s) {
    Engine& e = s.engine();
    if (e.shellCompositorSocket().empty() && !e.isDesktopShell()) return false;
    return brocompositor::api::getWindowManager() != nullptr;
}

// Top of the stack first.
std::vector<WinInfo> desktopWindows(ControlServer& s) {
    std::vector<WinInfo> out;
    auto wm = brocompositor::api::getWindowManager();
    if (!wm) return out;
    ViewState& st = stateOf(s);
    Engine& e = s.engine();
    // Compositor coordinates are output pixels; the view is in CSS px.
    const float px = e.viewportWidth() > 0 ? static_cast<float>(e.framePixelWidth()) / e.viewportWidth() : 1.0f;
    const auto& stack = wm->stacking();
    for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
        auto v = wm->window(*it);
        if (!v) continue;
        if (!v->shown && !v->snapshot.minimized) continue;  // another workspace
        WinInfo w;
        auto num = st.winNumbers.find(*it);
        if (num == st.winNumbers.end()) num = st.winNumbers.emplace(*it, st.nextWin++).first;
        w.n = num->second;
        w.id = *it;
        w.pid = v->snapshot.process_id;
        w.appId = v->snapshot.app_id;
        w.title = v->snapshot.title;
        w.x = static_cast<float>(v->snapshot.frame.x) / px;
        w.y = static_cast<float>(v->snapshot.frame.y) / px;
        w.w = static_cast<float>(v->snapshot.frame.width) / px;
        w.h = static_cast<float>(v->snapshot.frame.height) / px;
        w.focused = wm->focused() == *it;
        w.minimized = v->snapshot.minimized;
        out.push_back(std::move(w));
    }
    return out;
}

const WinInfo* findWin(const std::vector<WinInfo>& wins, int n) {
    for (const auto& w : wins)
        if (w.n == n) return &w;
    return nullptr;
}

// The control endpoint a process serves (<app>-<pid>), else "".
std::string endpointForPid(uint32_t pid) {
    if (!pid) return {};
    const std::string suffix = "-" + std::to_string(pid);
    for (const auto& n : brolink::list_local(control::kApp))
        if (n.size() > suffix.size() && n.compare(n.size() - suffix.size(), suffix.size(), suffix) == 0) return n;
    return {};
}

// ---------------------------------------------------------------------------
// Asking another bro (an app's endpoint), off the engine thread
// ---------------------------------------------------------------------------

FetchPtr startFetch(const std::string& endpoint, std::vector<std::string> argv, int window) {
    auto f = std::make_shared<Fetch>();
    f->window = window;
    std::thread([f, endpoint, argv = std::move(argv)]() {
        std::string err;
        auto stream = brolink::connect_local(brolink::local_address(control::kApp, endpoint), &err);
        if (!stream) {
            {
                std::lock_guard<std::mutex> lk(f->mu);
                f->payload = "cannot reach " + endpoint + ": " + err;
            }
            f->done.store(true, std::memory_order_release);
            return;
        }
        brolink::Stream* raw = stream.get();
        {
            std::lock_guard<std::mutex> lk(f->mu);
            if (f->cancelled) {
                f->payload = "timed out";
                f->done.store(true, std::memory_order_release);
                return;
            }
            f->stream = std::move(stream);
        }
        bool got = false;
        if (raw->write(control::encodeRequest(1, argv))) {
            brolink::wire::MessageSplitter split{control::kMaxMessage};
            brolink::wire::MessageSplitter::Message m;
            char buf[65536];
            while (!got) {
                while (!got && split.next(m)) {
                    uint64_t id = 0;
                    bool ok = false;
                    std::string payload;
                    if (m.type == control::kReply && control::decodeReply(m.payload, id, ok, payload) && id == 1) {
                        std::lock_guard<std::mutex> lk(f->mu);
                        f->ok = ok;
                        f->payload = std::move(payload);
                        got = true;
                    }
                }
                if (got || split.error()) break;
                const size_t r = raw->read(buf, sizeof(buf));
                if (r == 0) break;
                split.feed(buf, r);
            }
        }
        if (!got) {
            std::lock_guard<std::mutex> lk(f->mu);
            if (f->payload.empty()) f->payload = endpoint + " closed the connection";
        }
        f->done.store(true, std::memory_order_release);
    }).detach();
    return f;
}

void cancelFetch(Fetch& f) {
    std::lock_guard<std::mutex> lk(f.mu);
    f.cancelled = true;
    if (f.stream && !f.done.load(std::memory_order_acquire)) f.stream->shutdown();
}

void whenAll(ControlServer& s, std::vector<FetchPtr> fetches, double timeoutMs, std::function<void()> then) {
    ControlServer* server = &s;
    const double start = s.clockMs();
    auto tick = [server, fetches, timeoutMs, start, then]() {
        bool all = true;
        for (const auto& f : fetches)
            if (!f->done.load(std::memory_order_acquire)) all = false;
        if (!all && server->clockMs() - start < timeoutMs) return false;
        for (const auto& f : fetches)
            if (!f->done.load(std::memory_order_acquire)) cancelFetch(*f);
        then();
        return true;
    };
    if (!tick()) s.addTicker(tick);
}

// ---------------------------------------------------------------------------
// Building a view
// ---------------------------------------------------------------------------

uint64_t parseRev(const std::string& s) {
    if (s.empty()) return 0;
    const char* p = s.c_str();
    if (*p == 'r') ++p;
    return std::strtoull(p, nullptr, 10);
}

// The default scope: this document, and the focused window's elements.
Scope defaultScope(const std::vector<WinInfo>& wins) {
    Scope sc;
    sc.key = "default";
    sc.windows.insert(0);
    for (const auto& w : wins)
        if (w.focused) sc.windows.insert(w.n);
    return sc;
}

// Only the items a scope shows (the window lines, and its windows' elements).
Snapshot filterTo(const Snapshot& snap, const Scope& sc) {
    Snapshot out;
    for (const Item& it : snap)
        if (it.isWindow() || sc.windows.count(view::windowOf(it.handle))) out.push_back(it);
    return out;
}

void collectView(ControlServer& s, const Scope& sc, ViewDone done) {
    const bool display = aggregates(s);
    std::vector<WinInfo> wins = display ? desktopWindows(s) : std::vector<WinInfo>{};
    bool clientFocused = false;
    for (const auto& w : wins) clientFocused = clientFocused || w.focused;

    auto snap = std::make_shared<Snapshot>();
    snap->push_back(ownLine(s, display, !clientFocused));
    for (const auto& w : wins) snap->push_back(windowLine(w));
    if (sc.windows.count(0)) {
        const bool paged = sc.pageWindow == 0;
        if (!localElements(s, 0, paged ? sc.pageRoot : 0, paged ? sc.from : 0, paged ? sc.count : 20, *snap))
            return done({}, {}, "no " + std::to_string(sc.pageWindow) + "." + std::to_string(sc.pageRoot) +
                                    " (gone, or never shown)");
    }

    // The apps' views, each from its own endpoint.
    ViewState& st = stateOf(s);
    std::vector<FetchPtr> fetches;
    std::map<int, std::string> keys;
    for (int n : sc.windows) {
        if (n == 0) continue;
        const WinInfo* w = findWin(wins, n);
        if (!w) {
            if (sc.windows.size() == 1) return done({}, {}, "no window w" + std::to_string(n));
            continue;
        }
        const std::string ep = endpointForPid(w->pid);
        if (ep.empty()) continue;
        std::vector<std::string> argv{"view", "--rects"};
        std::string key = "default";
        if (sc.pageWindow == n) {
            argv.push_back("0." + std::to_string(sc.pageRoot));
            argv.push_back("--from=" + std::to_string(sc.from));
            argv.push_back("--count=" + std::to_string(sc.count));
            key = argv[2] + ":" + std::to_string(sc.from) + ":" + std::to_string(sc.count);
        }
        auto cached = st.apps.find(w->id);
        if (cached != st.apps.end() && cached->second.key == key)
            argv.push_back("--if-changed=" + std::to_string(cached->second.rev));
        keys[n] = key;
        fetches.push_back(startFetch(ep, std::move(argv), n));
    }
    if (fetches.empty()) return done(std::move(*snap), std::move(wins), {});

    ControlServer* server = &s;
    whenAll(s, fetches, 2000, [server, fetches, snap, wins, keys, done]() mutable {
        ViewState& st = stateOf(*server);
        std::set<int> answered;
        for (const auto& f : fetches) {
            const WinInfo* w = findWin(wins, f->window);
            auto [fOk, p] = f->result();
            if (!w || !fOk) continue;
            const size_t eol = p.find('\n');
            const std::string head = p.substr(0, eol);
            const uint64_t rev = head.rfind("@view ", 0) == 0 ? parseRev(head.substr(6)) : 0;
            AppCache& cache = st.apps[w->id];
            if (!(head.size() > 2 && head.compare(head.size() - 2, 2, " =") == 0 && cache.rev == rev &&
                  cache.key == keys[f->window])) {
                cache.items = view::parseItems(p);
                cache.rev = rev;
                cache.key = keys[f->window];
            }
            placeAppItems(*w, cache.items, *snap);
            answered.insert(f->window);
        }
        for (const auto& f : fetches)
            if (!answered.count(f->window))
                for (Item& it : *snap)
                    if (it.handle == "w" + std::to_string(f->window))
                        it.extra = it.extra.empty() ? "no view" : it.extra + ", no view";
        done(std::move(*snap), std::move(wins), {});
    });
}

}  // namespace control_view

bool controlDisplayServes() {
    for (const auto& n : brolink::list_local(platform::control::kApp))
        if (n == "display") return true;
    return false;
}

void releaseControlView(const ControlServer* server) {
    control_view::g_states.erase(server);
}

void registerAgentViewCommands(ControlServer& s) {
    using namespace control_view;
    ViewState& st = stateOf(s);
    // The input commands' own forms stay; a handle (or --diff) takes the agent path.
    for (const char* name : {"click", "drag", "type", "key", "screenshot", "wait-idle", "wheel"}) {
        std::string usage;
        if (auto h = s.handler(name, &usage)) st.originals[name] = h;
    }
    auto wrap = [&s, &st](const char* name, std::string usage, std::function<void(const ControlCallPtr&)> agent) {
        auto orig = st.originals[name];
        s.registerCommand(name, std::move(usage), [orig, agent](const ControlCallPtr& c) {
            if (handleForm(c) || c->flag("diff")) return agent(c);
            if (orig) orig(c);
        });
    };
    // The plain form with --diff: the same command, answered with the diff.
    auto plainWithDiff = [&s](const ControlCallPtr& c) {
        std::vector<std::string> argv;
        for (size_t i = 0; i < c->argv().size(); ++i)
            if (c->argv()[i] != "--diff") argv.push_back(c->argv()[i]);
        act(s, c, {}, [argv](const view::Item*, const WinInfo*, auto& steps, std::string&) {
            steps.push_back(argv);
            return true;
        });
    };
    std::string usage;
    s.handler("click", &usage);
    wrap("click", "<N.M | wN> | " + usage + "  (a handle: the reply is the view's diff)",
         [&s, plainWithDiff](const ControlCallPtr& c) { handleForm(c) ? cmdClickHandle(s, c) : plainWithDiff(c); });
    s.handler("drag", &usage);
    s.registerCommand("drag", usage + "  (either end may be a handle: the reply is then the view's diff)",
                      [&s, &st, plainWithDiff](const ControlCallPtr& c) {
                          if (dragForm(c)) return cmdDragHandle(s, c);
                          if (c->flag("diff")) return plainWithDiff(c);
                          if (auto h = st.originals["drag"]) h(c);
                      });
    s.handler("type", &usage);
    wrap("type", "<N.M> <text> | " + usage + "  (a handle: focus it, type, reply with the diff)",
         [&s, plainWithDiff](const ControlCallPtr& c) {
             handleForm(c) ? cmdTypeHandle(s, c, false) : plainWithDiff(c);
         });
    s.handler("key", &usage);
    wrap("key", "[wN | N.M] <combo>... | " + usage +
                    "  (wN / N.M: give it the keyboard first; with a handle or --diff the reply is the diff)",
         [&s](const ControlCallPtr& c) { cmdKeyHandle(s, c); });

    s.registerCommand("view",
                      "[wN | N.M] [--since=rN] [--wait=SECS] [--exclude-actor=ID] [--json] [--from=K] [--count=20] "
                      "[--rects]  the agent view: windows, and the focused window's elements with handles",
                      [&s](const ControlCallPtr& c) { cmdView(s, c); });
    s.registerCommand("windows", " the window lines: wN, focus (*), app id, title, rect; top first",
                      [&s](const ControlCallPtr& c) { cmdWindows(s, c); });
    s.registerCommand("set",
                      "<N.M> <text> [--submit] [--if-changed] [--actor=ID]  replace a field's text (optionally "
                      "skipping unchanged values or pressing Enter); replies with the diff",
                      [&s](const ControlCallPtr& c) { cmdTypeHandle(s, c, true); });
    s.registerCommand("scroll", "<N.M | wN> [detents=3]  wheel over it (+ is down); replies with the diff",
                      [&s](const ControlCallPtr& c) { cmdScroll(s, c); });
    s.registerCommand("focus", "<wN>  focus a window; replies with the diff",
                      [&s](const ControlCallPtr& c) { cmdFocus(s, c, false); });
    s.registerCommand("close", "<wN>  close a window; replies with the diff",
                      [&s](const ControlCallPtr& c) { cmdFocus(s, c, true); });
    s.registerCommand("launch", "<app id>  start an app (bro.apps), wait for its window; replies with the diff",
                      [&s](const ControlCallPtr& c) { cmdLaunch(s, c); });
    s.registerCommand("shot", "[N.M | wN] [path] [--scale=1]  PNG of an element, a window (its own buffer, even "
                              "covered), or the screen",
                      [&s](const ControlCallPtr& c) { cmdShot(s, c); });
    s.registerCommand("who-has-keys", " the focused window and the element with keyboard focus",
                      [&s](const ControlCallPtr& c) { cmdWhoHasKeys(s, c); });
    s.registerCommand("clipboard", "[--local]  the clipboard's text, as the apps see it (a display asks the focused app)",
                      [&s](const ControlCallPtr& c) { cmdClipboard(s, c); });
}

}  // namespace bro::engine
