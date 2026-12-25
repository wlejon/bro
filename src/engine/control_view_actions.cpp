// Agent view handle actions, screenshot/capture, focus inspection and
// clipboard commands (split from control_view.cpp).

#include "engine/agent_view.h"
#include "engine/control.h"
#include "engine/control_helpers.h"
#include "engine/control_view_internal.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bro::engine::control_view {

namespace {

using view::Item;
using view::Snapshot;

// ---------------------------------------------------------------------------
// Running wrapped commands & settling
// ---------------------------------------------------------------------------

// Runs one of the wrapped (original) commands in-process.
void runOriginal(ControlServer& s, const std::string& name, std::vector<std::string> argv, Sink sink) {
    ViewState& st = stateOf(s);
    auto it = st.originals.find(name);
    ControlServer::Handler h = it != st.originals.end() ? it->second : s.handler(name);
    if (!h) return sink(false, "no command '" + name + "'");
    argv.insert(argv.begin(), name);
    h(std::make_shared<ControlCall>(std::move(argv), std::move(sink)));
}

// Runs commands one after another, stopping at the first failure.
void runChain(ControlServer& s, std::shared_ptr<std::vector<std::vector<std::string>>> steps, size_t i, Sink done) {
    if (i >= steps->size()) return done(true, {});
    std::vector<std::string> argv = (*steps)[i];
    const std::string name = argv.front();
    argv.erase(argv.begin());
    ControlServer* server = &s;
    auto next = [server, steps, i, done](bool ok, std::string payload) {
        if (!ok) return done(false, payload);
        runChain(*server, steps, i + 1, done);
    };
    if (name == "eval") return s.dispatch({"eval", argv.empty() ? std::string() : argv[0]}, next);
    runOriginal(s, name, std::move(argv), next);
}

// How long after an action its follow-on script work counts as its effect:
// timers due within this long (a re-render the click scheduled, a periodic
// tick that redraws a count) run before the reply is taken.
constexpr int kSettleMs = 300;

// Until this process and the apps on screen have drawn nothing for a few
// frames, and their timers due within kSettleMs have run (or the timeout):
// the apps' frames count, not only the shell's.
void settle(ControlServer& s, const std::vector<WinInfo>& wins, double timeoutMs, std::function<void()> then) {
    const std::string t = "--timeout=" + std::to_string(static_cast<int>(timeoutMs));
    const std::string settleOpt = "--settle=" + std::to_string(kSettleMs);
    std::vector<FetchPtr> fetches;
    for (const auto& w : wins) {
        if (w.minimized) continue;
        const std::string ep = endpointForPid(w.pid);
        if (!ep.empty()) fetches.push_back(startFetch(ep, {"wait-idle", "--frames=3", settleOpt, t}, w.n));
    }
    auto localDone = std::make_shared<bool>(false);
    ControlServer* server = &s;
    runOriginal(s, "wait-idle", {"--frames=3", settleOpt, t}, [localDone](bool, std::string) { *localDone = true; });
    const double start = s.clockMs();
    auto tick = [server, fetches, localDone, start, timeoutMs, then]() {
        bool all = *localDone;
        for (const auto& f : fetches)
            if (!f->done.load(std::memory_order_acquire)) all = false;
        if (!all && server->clockMs() - start < timeoutMs + 500) return false;
        for (const auto& f : fetches)
            if (!f->done.load(std::memory_order_acquire)) cancelFetch(*f);
        then();
        return true;
    };
    s.addTicker(tick);
}

std::string point(float x, float y) {
    char b[64];
    std::snprintf(b, sizeof(b), "%.1f,%.1f", x, y);
    return b;
}

// The point an action aims at: the visible middle of the item.
void aimAt(const Item& it, const std::vector<WinInfo>& wins, float& x, float& y) {
    float x0 = it.x, y0 = it.y, x1 = it.x + it.w, y1 = it.y + it.h;
    if (!it.isWindow()) {
        if (const WinInfo* w = findWin(wins, view::windowOf(it.handle))) {
            x0 = std::max(x0, w->x);
            y0 = std::max(y0, w->y);
            x1 = std::min(x1, w->x + w->w);
            y1 = std::min(y1, w->y + w->h);
        }
    }
    if (x1 <= x0 || y1 <= y0) {
        x0 = it.x;
        y0 = it.y;
        x1 = it.x + it.w;
        y1 = it.y + it.h;
    }
    x = (x0 + x1) / 2;
    y = (y0 + y1) / 2;
}

bool handleRangeError(std::string_view tok, std::string& msg) {
    std::string first, last;
    if (!view::isHandleRange(tok, &first, &last)) return false;
    msg = std::string(tok) + " is a handle range; specify one handle from " + first + " to " + last;
    return true;
}

std::string windowId(const WinInfo* w) { return w ? std::to_string(w->id) : "0"; }

std::vector<std::string> focusStep(const WinInfo* w) {
    return {"eval", "bro.compositor.focusWindow(" + windowId(w) + "), true"};
}

// Options an input command passes on (--button, --count, ...).
std::vector<std::string> passOptions(const ControlCallPtr& call, std::initializer_list<const char*> names) {
    std::vector<std::string> out;
    for (const char* n : names) {
        const std::string v = call->option(n);
        if (!v.empty()) out.push_back(std::string("--") + n + "=" + v);
    }
    return out;
}

std::string restText(const ControlCallPtr& call, size_t from) {
    auto p = call->positional();
    std::string t;
    for (size_t i = from; i < p.size(); ++i) t += (i > from ? " " : "") + p[i];
    return t;
}

// Steps that give `it` the keyboard: its window focused, and an element not
// focused yet clicked. (A focused field is not clicked again: a second click
// there would read as a double click.)
void focusSteps(const Item* it, const WinInfo* w, std::vector<std::vector<std::string>>& steps) {
    if (it->isWindow()) {
        if (w) steps.push_back(focusStep(w));
    } else if (it->flags.find('@') != std::string::npos) {
        if (w && !w->focused) steps.push_back(focusStep(w));
    } else {
        float x, y;
        aimAt(*it, w ? std::vector<WinInfo>{*w} : std::vector<WinInfo>{}, x, y);
        steps.push_back({"click", point(x, y)});
    }
}

std::string jsString(const std::string& s) { return view::quote(s); }

}  // namespace

// ---------------------------------------------------------------------------
// Acting by handle
// ---------------------------------------------------------------------------

// The shape of every action: the view before, the input, the settle, and
// the diff since the view before as the reply.
void act(ControlServer& s, const ControlCallPtr& call, const std::string& target, Plan plan, double waitWindowMs,
         std::shared_ptr<Aim> other) {
    std::string rangeMsg;
    if (!target.empty() && handleRangeError(target, rangeMsg)) return call->fail(rangeMsg);
    if (other && handleRangeError(other->handle, rangeMsg)) return call->fail(rangeMsg);
    const bool display = aggregates(s);
    auto wins0 = display ? desktopWindows(s) : std::vector<WinInfo>{};
    const Scope def = defaultScope(wins0);
    Scope look = def;
    const int tw = target.empty() ? -1 : view::windowOf(target);
    if (tw > 0 && !display) return call->fail("there is only w0 here (no window manager)");
    if (tw > 0) look.windows.insert(tw);
    if (const int ow = other ? view::windowOf(other->handle) : -1; ow > 0) {
        if (!display) return call->fail("there is only w0 here (no window manager)");
        look.windows.insert(ow);
    }
    const uint64_t since = parseRev(call->option("since"));
    const bool rects = call->flag("rects");
    const bool json = call->flag("json");
    const std::string actor = call->option("actor");
    ControlServer* server = &s;
    collectView(s, look, [server, call, def, target, plan, since, rects, json, actor, waitWindowMs, other](Snapshot before,
                                                                                      std::vector<WinInfo> wins,
                                                                                      std::string err) {
        if (!err.empty()) return call->fail(err);
        ViewState& st = stateOf(*server);
        const Item* hit = nullptr;
        for (const Item& it : before)
            if (it.handle == target) hit = &it;
        if (!target.empty() && !hit) return call->fail("no " + target + " in view (gone, hidden or scrolled away)");
        const WinInfo* win = target.empty() ? nullptr : findWin(wins, view::windowOf(target));
        if (other) {
            const auto at = std::find_if(before.begin(), before.end(), [&](const Item& it) { return it.handle == other->handle; });
            if (at == before.end()) return call->fail("no " + other->handle + " in view (gone, hidden or scrolled away)");
            aimAt(*at, wins, other->x, other->y);
        }
        auto steps = std::make_shared<std::vector<std::vector<std::string>>>();
        std::string why;
        if (!plan(hit, win, *steps, why)) return call->fail(why);
        // The reply is the diff since the last view of the default scope
        // given out (the one the agent most likely holds), so whatever
        // changed since then is in it too and no revision is spent on the
        // view before the action. With none yet, the view before is the base.
        uint64_t rev0 = 0;
        if (!st.history.latest(def.key, &rev0)) rev0 = st.history.commit(def.key, filterTo(before, def));
        const size_t winCount = wins.size();
        runChain(*server, steps, 0, [server, call, since, rects, json, actor, rev0, wins, winCount, waitWindowMs](bool ok,
                                                                                                   std::string payload) {
            if (!ok) return call->fail(payload);
            auto finish = [server, call, since, rects, json, actor, rev0]() {
                const bool display = aggregates(*server);
                auto now = display ? desktopWindows(*server) : std::vector<WinInfo>{};
                const Scope after = defaultScope(now);
                collectView(*server, after, [server, call, after, since, rects, json, actor, rev0](Snapshot snap,
                                                                                    std::vector<WinInfo>,
                                                                                    std::string err) {
                    if (!err.empty()) return call->fail(err);
                    ViewState& st = stateOf(*server);
                    st.history.commit(after.key, std::move(snap), actor);
                    const uint64_t baseRev = since ? since : rev0;
                    call->ok(json ? view::formatJsonReply(st.history, after.key, baseRev, rects)
                                  : st.history.reply(after.key, baseRev, rects));
                });
            };
            auto doSettle = [server, finish]() {
                auto now = aggregates(*server) ? desktopWindows(*server) : std::vector<WinInfo>{};
                settle(*server, now, 2000, finish);
            };
            if (waitWindowMs <= 0) return doSettle();
            // launch: until a new window maps (or the wait runs out).
            const double start = server->clockMs();
            server->addTicker([server, winCount, start, waitWindowMs, doSettle]() {
                if (desktopWindows(*server).size() <= winCount && server->clockMs() - start < waitWindowMs)
                    return false;
                doSettle();
                return true;
            });
        });
    });
}

// Whether an input command's first argument is a handle (its agent form).
bool handleForm(const ControlCallPtr& call) {
    auto p = call->positional();
    if (p.empty()) return false;
    if (view::isWindowHandle(p[0])) return true;
    if (!view::isElementHandle(p[0]) && !view::isHandleRange(p[0])) return false;
    // `type 1.5` types "1.5"; `type 3.1 text` types into 3.1.
    if (call->argv()[0] == "type") return p.size() > 1;
    // "3.4 5": a point, not a handle.
    if (p.size() > 1) {
        char* end = nullptr;
        std::strtof(p[1].c_str(), &end);
        if (end && *end == '\0' && !p[1].empty()) return false;
    }
    return true;
}

void cmdClickHandle(ControlServer& s, const ControlCallPtr& call) {
    const std::string target = call->arg(0);
    act(s, call, target, [call](const Item* it, const WinInfo* w, auto& steps, std::string&) {
        if (it->isWindow()) {
            if (w) steps.push_back(focusStep(w));
            return true;
        }
        float x, y;
        aimAt(*it, w ? std::vector<WinInfo>{*w} : std::vector<WinInfo>{}, x, y);
        std::vector<std::string> c{"click", point(x, y)};
        for (auto& o : passOptions(call, {"button", "count", "hold"})) c.push_back(o);
        steps.push_back(std::move(c));
        return true;
    });
}

namespace {

// One end of a drag, from argument `i` on: a handle, or a point as "x,y".
// False for what is neither (a selector).
bool dragEnd(const std::vector<std::string>& p, size_t& i, std::string& handle, std::string& at) {
    if (i >= p.size()) return false;
    const auto number = [](const std::string& s) {
        char* end = nullptr;
        std::strtof(s.c_str(), &end);
        return !s.empty() && *end == '\0';
    };
    const std::string& a = p[i];
    // Two words are the two ends, though "0.1 0.2" would read as a point too.
    if (p.size() > 2 && number(a) && i + 1 < p.size() && number(p[i + 1])) {
        // Of three numbers one is a handle: "0.23 500 200", "500 200 0.23".
        if (!(p.size() == 3 && i == 0 && view::isElementHandle(a) && !view::isElementHandle(p[2]))) {
            at = a + "," + p[i + 1];
            i += 2;
            return true;
        }
    }
    if (view::isElementHandle(a) || view::isWindowHandle(a) || view::isHandleRange(a)) {
        handle = a;
    } else {
        const size_t comma = a.find(',');
        if (comma == std::string::npos || !number(a.substr(0, comma)) || !number(a.substr(comma + 1))) return false;
        at = a;
    }
    ++i;
    return true;
}

}  // namespace

bool dragForm(const ControlCallPtr& call) {
    const auto p = call->positional();
    size_t i = 0;
    std::string from, fromAt, to, toAt;
    return dragEnd(p, i, from, fromAt) && dragEnd(p, i, to, toAt) && i == p.size() && (!from.empty() || !to.empty());
}

void cmdDragHandle(ControlServer& s, const ControlCallPtr& call) {
    const auto p = call->positional();
    size_t i = 0;
    std::string from, fromAt, to, toAt;
    dragEnd(p, i, from, fromAt);
    dragEnd(p, i, to, toAt);
    std::shared_ptr<Aim> other;
    if (!to.empty()) other = std::make_shared<Aim>(Aim{to});
    act(s, call, from, [call, fromAt, toAt, other](const Item* it, const WinInfo* w, auto& steps, std::string&) {
        std::string start = fromAt;
        if (it) {
            float x, y;
            aimAt(*it, w ? std::vector<WinInfo>{*w} : std::vector<WinInfo>{}, x, y);
            start = point(x, y);
        }
        std::vector<std::string> c{"drag", start, other ? point(other->x, other->y) : toAt};
        for (auto& o : passOptions(call, {"button", "ms", "settle"})) c.push_back(o);
        steps.push_back(std::move(c));
        return true;
    }, 0, other);
}

void cmdTypeHandle(ControlServer& s, const ControlCallPtr& call, bool replace) {
    const std::string target = call->arg(0);
    const std::string text = restText(call, 1);
    const bool submit = call->flag("submit");
    const bool ifChanged = call->flag("if-changed");
    act(s, call, target, [text, replace, submit, ifChanged](const Item* it, const WinInfo* w, auto& steps, std::string&) {
        if (replace && ifChanged && it->hasValue && it->value == text) {
            if (submit) {
                focusSteps(it, w, steps);
                steps.push_back({"key", "enter"});
            }
            return true;
        }
        focusSteps(it, w, steps);
        const bool field = it->role == "textbox" || it->role == "searchbox" || it->role == "spinbutton";
        if (replace) {
            steps.push_back({"key", "ctrl+a"});
            if (text.empty()) steps.push_back({"key", "backspace"});
        } else if (field) {
            steps.push_back({"key", "ctrl+end"});  // type appends
        }
        if (!text.empty()) steps.push_back({"type", text});
        if (submit) steps.push_back({"key", "enter"});
        return true;
    });
}

void cmdKeyHandle(ControlServer& s, const ControlCallPtr& call) {
    auto p = call->positional();
    const bool toTarget =
        !p.empty() && (view::isWindowHandle(p[0]) || view::isElementHandle(p[0]) || view::isHandleRange(p[0]));
    const std::string target = toTarget ? p[0] : std::string();
    std::vector<std::string> keys(p.begin() + (toTarget ? 1 : 0), p.end());
    if (keys.empty()) return call->fail("usage: key [wN | N.M] <combo>...");
    auto opts = passOptions(call, {"hold", "gap"});
    act(s, call, target, [keys, opts](const Item* it, const WinInfo* w, auto& steps, std::string&) {
        if (it) focusSteps(it, w, steps);
        std::vector<std::string> k{"key"};
        k.insert(k.end(), keys.begin(), keys.end());
        k.insert(k.end(), opts.begin(), opts.end());
        steps.push_back(std::move(k));
        return true;
    });
}

void cmdScroll(ControlServer& s, const ControlCallPtr& call) {
    const std::string target = call->arg(0);
    const std::string dy = call->arg(1, "3");
    std::string rangeMsg;
    if (handleRangeError(target, rangeMsg)) return call->fail(rangeMsg);
    if (!view::isElementHandle(target) && !view::isWindowHandle(target))
        return call->fail("usage: scroll <N.M | wN> [detents=3, + is down]");
    act(s, call, target, [dy](const Item* it, const WinInfo* w, auto& steps, std::string&) {
        float x, y;
        aimAt(*it, w ? std::vector<WinInfo>{*w} : std::vector<WinInfo>{}, x, y);
        steps.push_back({"wheel", dy, "--at=" + point(x, y)});
        return true;
    });
}

void cmdFocus(ControlServer& s, const ControlCallPtr& call, bool close) {
    const std::string target = call->arg(0);
    if (!view::isWindowHandle(target)) return call->fail(std::string("usage: ") + (close ? "close" : "focus") + " wN");
    if (view::windowOf(target) == 0) {
        if (close) return call->fail("w0 is this process; it is not closed from here");
        return act(s, call, {}, [](const Item*, const WinInfo*, auto&, std::string&) { return true; });
    }
    act(s, call, target, [close](const Item*, const WinInfo* w, auto& steps, std::string& why) {
        if (!w) return why = "no such window", false;
        steps.push_back({"eval", std::string("bro.compositor.") + (close ? "closeWindow(" : "focusWindow(") +
                                     windowId(w) + "), true"});
        return true;
    });
}

void cmdLaunch(ControlServer& s, const ControlCallPtr& call) {
    const std::string id = call->arg(0);
    if (id.empty()) return call->fail("usage: launch <app id>  (a desktop entry id: helm.calculator)");
    // bro.apps resolves the id (with or without .desktop); a token lets its
    // first window take focus.
    const std::string js =
        "(async () => { const id = " + jsString(id) +
        "; const c = bro.compositor; const t = c && c.activationToken ? c.activationToken(id) : null;"
        " const o = t ? { env: { XDG_ACTIVATION_TOKEN: t, DESKTOP_STARTUP_ID: t } } : undefined;"
        " const ids = id.endsWith('.desktop') ? [id] : [id, id + '.desktop']; let last;"
        " for (const x of ids) { try { await bro.apps.launch(x, o); return true; } catch (e) { last = e; } }"
        " throw last; })()";
    act(
        s, call, {},
        [js](const Item*, const WinInfo*, auto& steps, std::string&) {
            steps.push_back({"eval", js});
            return true;
        },
        aggregates(s) ? 8000 : 0);
}

// ---------------------------------------------------------------------------
// shot / who-has-keys / clipboard
// ---------------------------------------------------------------------------

void cmdShot(ControlServer& s, const ControlCallPtr& call) {
    std::string target = call->arg(0);
    std::string path = call->arg(1);
    std::string rangeMsg;
    if (handleRangeError(target, rangeMsg)) return call->fail(rangeMsg);
    if (!target.empty() && !view::isWindowHandle(target) && !view::isElementHandle(target)) {
        path = target;  // shot <path>: the screen
        target.clear();
    }
    if (path.empty()) path = controlRuntimePath("shot.png");
    const std::string scale = call->option("scale", "1");
    if (target.empty()) return runOriginal(s, "screenshot", {path, "--scale=" + scale}, [call](bool ok, std::string p) {
        ok ? call->ok(p) : call->fail(p);
    });
    if (!view::isWindowHandle(target) && !view::isElementHandle(target))
        return call->fail("usage: shot [N.M | wN] [path] [--scale=F]");
    const int n = view::windowOf(target);
    ControlServer* server = &s;
    auto sink = [call](bool ok, std::string p) { ok ? call->ok(p) : call->fail(p); };
    if (n == 0) {
        if (view::isWindowHandle(target)) return runOriginal(s, "screenshot", {path, "--scale=" + scale}, sink);
        Scope sc;
        sc.windows.insert(0);
        return collectView(s, sc, [server, call, target, path, scale, sink](Snapshot snap, std::vector<WinInfo>,
                                                                            std::string err) {
            if (!err.empty()) return call->fail(err);
            for (const Item& it : snap)
                if (it.handle == target) {
                    char region[96];
                    std::snprintf(region, sizeof(region), "--region=%.0f,%.0f,%.0f,%.0f", it.x, it.y, it.w, it.h);
                    return runOriginal(*server, "screenshot", {path, region, "--scale=" + scale}, sink);
                }
            call->fail("no " + target + " in view");
        });
    }
    // An app's window: the app's own picture (its window even when covered).
    auto wins = aggregates(s) ? desktopWindows(s) : std::vector<WinInfo>{};
    const WinInfo* w = findWin(wins, n);
    if (!w) return call->fail("no window w" + std::to_string(n));
    const std::string ep = endpointForPid(w->pid);
    if (ep.empty()) return call->fail("w" + std::to_string(n) + " serves no control endpoint (not a bro app?)");
    std::vector<std::string> argv{"screenshot", path, "--scale=" + scale};
    if (view::isElementHandle(target)) {
        // The element's rect in the app's own coordinates, from its last view.
        ViewState& st = stateOf(s);
        auto c = st.apps.find(w->id);
        const Item* hit = nullptr;
        if (c != st.apps.end())
            for (const Item& it : c->second.items)
                if (view::elementOf(it.handle) == view::elementOf(target)) hit = &it;
        if (!hit) return call->fail("no " + target + " in the last view of w" + std::to_string(n) + " (view it first)");
        char region[96];
        std::snprintf(region, sizeof(region), "--region=%.0f,%.0f,%.0f,%.0f", hit->x, hit->y, hit->w, hit->h);
        argv.push_back(region);
    }
    auto f = startFetch(ep, std::move(argv), n);
    whenAll(s, {f}, 5000, [f, call]() { auto [ok, p] = f->result(); ok ? call->ok(p) : call->fail(p); });
}

void cmdWhoHasKeys(ControlServer& s, const ControlCallPtr& call) {
    auto wins = aggregates(s) ? desktopWindows(s) : std::vector<WinInfo>{};
    collectView(s, defaultScope(wins), [call](Snapshot snap, std::vector<WinInfo>, std::string err) {
        if (!err.empty()) return call->fail(err);
        std::string out;
        for (const Item& it : snap)
            if ((it.isWindow() && it.flags.find('*') != std::string::npos) ||
                (!it.isWindow() && it.flags.find('@') != std::string::npos))
                out += view::formatItem(it, false) + "\n";
        call->ok(out);
    });
}

void cmdClipboard(ControlServer& s, const ControlCallPtr& call) {
    auto local = [&s, call]() {
        s.dispatch({"eval", "navigator.clipboard.readText()"}, [call](bool ok, std::string p) {
            ok ? call->ok(p) : call->fail(p);
        });
    };
    // A display's own clipboard is not its clients' selection (the
    // compositor hands that only to the focused client): ask the focused
    // app, which reads it as any app would.
    if (!aggregates(s) || call->flag("local")) return local();
    std::string ep;
    for (const auto& w : desktopWindows(s))
        if (w.focused) ep = endpointForPid(w.pid);
    if (ep.empty()) return local();
    auto f = startFetch(ep, {"clipboard", "--local"}, 0);
    whenAll(s, {f}, 2000, [f, call]() { auto [ok, p] = f->result(); ok ? call->ok(p) : call->fail(p); });
}

}  // namespace bro::engine::control_view
