#include "bronze_host/host_matchmedia.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_dom_lists.h"
#include "dom/document.h"
#include "engine/engine.h"
#include "css/parser.h"
#include "util/log.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

// A MediaQueryList is a real EventTarget (bronze's builtin, whose
// addEventListener / removeEventListener / dispatchEvent work only on one),
// given MediaQueryList's prototype, which inherits EventTarget's. A change is
// a MediaQueryListEvent dispatched at it; `onchange` is an event handler, so
// it is a listener registered the first time it is set, in its place among
// the others (HTML 8.1.8.1); addListener / removeListener are the legacy
// spellings of add/removeEventListener('change', fn).

namespace {

struct MqlState {
    uint64_t id = 0;
    dom::Document* doc = nullptr;
    std::string media;
    bool lastMatches = false;
    ev::Persistent onchange;
    bool onchangeRegistered = false;
    ev::Persistent mqlObj;
};

struct HostMatchMediaState {
    uint64_t nextMqlId = 1;
    std::unordered_map<uint64_t, std::shared_ptr<MqlState>> states;
};

HostMatchMediaState& mqlState() {
    return hostContext().slot<HostMatchMediaState>(HostSlot::MatchMedia);
}

HostMatchMediaState* mqlStateIfPresent() {
    return hostContext().slotIfPresent<HostMatchMediaState>(HostSlot::MatchMedia);
}

// self.<method>('change', fn), a throw passed on to the caller.
Value forwardChangeListener(Value self, const char* method, Value fn) {
    ev::Persistent selfP(self);
    ev::Persistent fnP(fn);
    ev::Persistent m(ev::getProperty(selfP.get(), method));
    if (!ev::isFunction(m.get())) return ev::undefined();
    ev::Persistent typeV(ev::fromUtf8("change"));
    Value args[2] = {typeV.get(), fnP.get()};
    ev::CallResult r = ev::call(m.get(), selfP.get(), std::span<const Value>(args, 2));
    if (r.thrown) return ev::throwValue(r.value);
    return ev::undefined();
}

} // namespace

void removeHostMediaQueriesForDocument(dom::Document* doc) {
    auto* ms = mqlStateIfPresent();
    if (!ms || !doc) return;
    for (auto it = ms->states.begin(); it != ms->states.end();) {
        if (it->second->doc == doc) it = ms->states.erase(it);
        else ++it;
    }
}

void clearHostMediaQueries() {
    if (auto* ms = mqlStateIfPresent()) ms->states.clear();
}

Value makeHostMatchMediaObject(const std::string& rawQuery) {
    std::string query = rawQuery;
    size_t start = query.find_first_not_of(" \t\r\n");
    size_t end = query.find_last_not_of(" \t\r\n");
    if (start == std::string::npos) {
        query = "";
    } else {
        query = query.substr(start, end - start + 1);
    }
    std::string mediaStr = query.empty() ? "all" : query;

    dom::Document* doc = currentHostDocument();
    if (!doc && hostEngine()) doc = hostEngine()->document();

    bool matches = false;
    if (mediaStr == "all") {
        matches = true;
    } else if (doc) {
        auto mctx = doc->mediaContext();
        matches = htmlayout::css::evaluateMediaQuery(mediaStr, mctx);
    } else if (auto* eng = hostEngine()) {
        htmlayout::css::MediaContext mctx;
        mctx.viewportWidth = static_cast<float>(eng->contentWidth());
        mctx.viewportHeight = static_cast<float>(eng->contentHeight());
        mctx.resolution = eng->displayScale();
        matches = htmlayout::css::evaluateMediaQuery(mediaStr, mctx);
    }

    ev::GlobalValue etG = ev::globalValue("EventTarget");
    ev::CallResult made = etG.found ? ev::construct(etG.value, {}) : ev::CallResult{};
    if (!etG.found || made.thrown || !ev::isObject(made.value)) {
        return ev::throwTypeError("matchMedia: EventTarget is not installed");
    }
    ObjectBuilder m(made.value);

    auto& ms = mqlState();
    uint64_t id = ms.nextMqlId++;
    auto state = std::make_shared<MqlState>();
    state->id = id;
    state->doc = doc;
    state->media = mediaStr;
    state->lastMatches = matches;
    ms.states[id] = state;

    m.accessor("matches", [id](Value, std::span<const Value>) -> Value {
        auto* cur = mqlStateIfPresent();
        if (!cur) return ev::fromBool(false);
        auto it = cur->states.find(id);
        if (it != cur->states.end() && it->second->doc) {
            auto mctx = it->second->doc->mediaContext();
            bool live = htmlayout::css::evaluateMediaQuery(it->second->media, mctx);
            return ev::fromBool(live);
        }
        return ev::fromBool(false);
    }, nullptr);

    m.set("media", ev::fromUtf8(mediaStr));

    m.accessor("onchange",
        [id](Value, std::span<const Value>) -> Value {
            auto* cur = mqlStateIfPresent();
            if (!cur) return ev::null();
            auto it = cur->states.find(id);
            if (it != cur->states.end() && ev::isFunction(it->second->onchange.get())) {
                return it->second->onchange.get();
            }
            return ev::null();
        },
        [id](Value self, std::span<const Value> a) -> Value {
            auto* cur = mqlStateIfPresent();
            if (!cur) return ev::undefined();
            auto it = cur->states.find(id);
            if (it == cur->states.end()) return ev::undefined();
            std::shared_ptr<MqlState> st = it->second;
            st->onchange.set(!a.empty() && ev::isFunction(a[0]) ? a[0] : ev::null());
            if (st->onchangeRegistered || !ev::isFunction(st->onchange.get())) return ev::undefined();
            // The handler's listener: calls whatever onchange is when the
            // event arrives, with the list as `this`.
            st->onchangeRegistered = true;
            ev::Persistent selfP(self);
            ev::Persistent listener(ev::makeFunction([id](Value, std::span<const Value> args) -> Value {
                auto* live = mqlStateIfPresent();
                if (!live) return ev::undefined();
                auto sit = live->states.find(id);
                if (sit == live->states.end() || !ev::isFunction(sit->second->onchange.get())) {
                    return ev::undefined();
                }
                ev::Persistent handler(sit->second->onchange.get());
                ev::Persistent evt(argAt(args, 0));
                Value arg = evt.get();
                ev::CallResult r = ev::call(handler.get(), sit->second->mqlObj.get(),
                                            std::span<const Value>(&arg, 1));
                if (r.thrown) reportBronzeError("matchMedia onchange", r.value);
                return ev::undefined();
            }, 1));
            return forwardChangeListener(selfP.get(), "addEventListener", listener.get());
        });

    m.def("addListener", 1, [](Value self, std::span<const Value> a) -> Value {
        return forwardChangeListener(self, "addEventListener", argAt(a, 0));
    });
    m.def("removeListener", 1, [](Value self, std::span<const Value> a) -> Value {
        return forwardChangeListener(self, "removeEventListener", argAt(a, 0));
    });

    if (Value proto = mediaQueryListProto(); ev::isObject(proto)) m.obj.set(ev::setPrototype(m.get(), proto));
    Value mqlVal = m.get();
    state->mqlObj.set(mqlVal);
    return mqlVal;
}

void deliverHostMediaQueryChanges() {
    auto* ms = mqlStateIfPresent();
    if (!ms || ms->states.empty()) return;

    for (auto it = ms->states.begin(); it != ms->states.end();) {
        if (!it->second || !it->second->doc || !dom::Document::isLiveDocument(it->second->doc)) {
            it = ms->states.erase(it);
        } else {
            ++it;
        }
    }

    std::vector<std::shared_ptr<MqlState>> states;
    states.reserve(ms->states.size());
    for (auto& [id, st] : ms->states) {
        if (st && st->doc && dom::Document::isLiveDocument(st->doc)) states.push_back(st);
    }

    for (auto& st : states) {
        if (!st->doc || !dom::Document::isLiveDocument(st->doc)) continue;
        if (st->doc->mediaRestylePending()) {
            st->doc->resolveStyles();
        }

        auto mctx = st->doc->mediaContext();
        bool freshMatches = htmlayout::css::evaluateMediaQuery(st->media, mctx);
        if (freshMatches == st->lastMatches) continue;
        st->lastMatches = freshMatches;
        // The event and its listeners are the list's document's compartment's.
        CompartmentScope scope(st->doc);
        if (!scope.entered()) continue;

        // Everything held across the calls is rooted: they all allocate.
        ev::Persistent mql(st->mqlObj.get());
        ev::Persistent init(ev::createObject());
        init.set(ev::setProperty(init.get(), "matches", ev::fromBool(freshMatches)));
        ev::Persistent mediaV(ev::fromUtf8(st->media));
        init.set(ev::setProperty(init.get(), "media", mediaV.get()));
        ev::Persistent evt(hostMakeEvent("MediaQueryListEvent", "change", init.get()));
        if (!ev::isObject(evt.get())) continue;
        ev::Persistent dispatch(ev::getProperty(mql.get(), "dispatchEvent"));
        if (ev::isFunction(dispatch.get())) {
            Value arg = evt.get();
            ev::CallResult r = ev::call(dispatch.get(), mql.get(), std::span<const Value>(&arg, 1));
            if (r.thrown) reportBronzeError("matchMedia change", r.value);
        }

        if (st->doc && dom::Document::isLiveDocument(st->doc)) st->doc->markDirty();
    }
}

} // namespace bro::bronze_host
