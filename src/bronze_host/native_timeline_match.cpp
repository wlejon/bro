// `timeline.createMatch(tick, opts)`: a game several computers play together.
// bro::net::Match (net/match.h) decides everything; here is what it runs, which
// is the timeline's tracked subsystems, and the way to bro.net or a transport.

#include "bronze_host/native_timeline_internal.h"
#include "net/match.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>

namespace bro::bronze_host::timeline_detail {

namespace {

using Blob = std::shared_ptr<const std::vector<uint8_t>>;

/// The tracked subsystems as a MatchGame. What a frame did not change is kept once.
struct TimelineGame final : net::MatchGame {
    HostTimeline* tl = nullptr;
    ev::Persistent tickFn;
    std::map<uint32_t, std::vector<Blob>> kept;  // one per track, in their order
    // What went wrong in the last call into the engine or the app.
    bool threw = false;
    ev::Persistent exc;
    std::string err;

    bool wrong() const { return threw || !err.empty(); }
    void note(bool didThrow, Value e, const std::string& why) {
        if (wrong()) return;
        threw = didThrow;
        if (didThrow) exc.set(e);
        else err = why;
    }

    bool tick(std::span<const int32_t> inputs, uint32_t frame) override {
        ev::Persistent arr(ev::makeArray(static_cast<uint32_t>(inputs.size())));
        for (uint32_t p = 0; p < inputs.size(); ++p) arr.set(ev::setElement(arr.get(), p, ev::fromDouble(inputs[p])));
        const Value argv[2] = {arr.get(), ev::fromDouble(frame)};
        const auto r = ev::call(tickFn.get(), ev::undefined(), argv);
        if (r.thrown) note(true, r.value, {});
        return !r.thrown;
    }

    std::string keep(uint32_t frame) override {
        std::vector<Blob> state;
        bro::cas::Hasher sum;
        const auto last = kept.lower_bound(frame);
        const std::vector<Blob>* before = last == kept.begin() ? nullptr : &std::prev(last)->second;
        for (size_t t = 0; t < tl->tracks.size(); ++t) {
            std::vector<uint8_t> raw;
            bool didThrow = false;
            Value e = ev::undefined();
            std::string why;
            if (!encodeTrack(tl->tracks[t], raw, didThrow, e, why)) note(didThrow, e, why.empty() ? "a track could not be kept" : why);
            const uint64_t size = raw.size();
            sum.update(&size, sizeof size);
            sum.update(raw.data(), raw.size());
            const bool same = before && t < before->size() && *(*before)[t] == raw;
            state.push_back(same ? (*before)[t] : std::make_shared<const std::vector<uint8_t>>(std::move(raw)));
        }
        kept[frame] = std::move(state);
        return sum.finalize().to_hex();
    }

    bool makeLive(const std::vector<Blob>& state) {
        for (size_t t = 0; t < tl->tracks.size() && t < state.size(); ++t) {
            bool didThrow = false;
            Value e = ev::undefined();
            std::string why;
            if (!restoreTrack(tl->tracks[t], *state[t], didThrow, e, why)) {
                note(didThrow, e, why.empty() ? "a track could not be restored" : why);
                return false;
            }
        }
        return true;
    }

    void restore(uint32_t frame) override {
        const auto it = kept.find(frame);
        if (it != kept.end()) makeLive(it->second);
    }

    void forgetBefore(uint32_t frame) override { kept.erase(kept.begin(), kept.lower_bound(frame)); }

    std::vector<uint8_t> pack(uint32_t frame) override {
        BinWriter w;
        const auto it = kept.find(frame);
        if (it == kept.end()) return {};
        w.u32(static_cast<uint32_t>(it->second.size()));
        for (size_t t = 0; t < it->second.size(); ++t) {
            w.str32(tl->tracks[t].name);
            w.u32(static_cast<uint32_t>(it->second[t]->size()));
            w.bytes(it->second[t]->data(), it->second[t]->size());
        }
        return std::move(w.buf);
    }

    bool unpack(std::span<const uint8_t> bytes, uint32_t) override {
        BinReader r{bytes.data(), bytes.size(), 0};
        uint32_t n = 0;
        std::vector<Blob> state;
        if (!r.u32(n) || n != tl->tracks.size()) return false;
        for (uint32_t t = 0; t < n; ++t) {
            std::string name, raw;
            if (!r.str32(name) || !r.str32(raw) || name != tl->tracks[t].name) return false;
            state.push_back(std::make_shared<const std::vector<uint8_t>>(raw.begin(), raw.end()));
        }
        std::vector<Blob> now;
        for (const auto& tr : tl->tracks) {
            std::vector<uint8_t> raw;
            bool didThrow = false;
            Value e = ev::undefined();
            std::string why;
            encodeTrack(tr, raw, didThrow, e, why);
            now.push_back(std::make_shared<const std::vector<uint8_t>>(std::move(raw)));
        }
        if (makeLive(state)) return true;
        makeLive(now);
        return false;
    }
};

struct MatchState {
    ev::Persistent timelineJs;
    TimelineGame game;
    std::optional<net::Match> match;
    ev::Persistent target;  // has send(peer, bytes, { reliable, channel })
    ev::Persistent netObj;  // bro.net, when listening to it
    ev::Persistent onMessage, onConnect, onDisconnect;
    ev::Persistent onDiverged, onRestored;
    bool busy = false;
    bool closed = false;
};

struct MatchHolder { std::shared_ptr<MatchState> st; };
ev::HostClass g_matchClass;

uint64_t steadyMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint64_t timeArg(std::span<const Value> a, size_t i) {
    return a.size() > i && ev::isNumber(a[i]) ? static_cast<uint64_t>(std::max(0.0, ev::toDouble(a[i]))) : steadyMs();
}

uint32_t u32Arg(std::span<const Value> a, size_t i) {
    return a.size() > i && ev::isNumber(a[i]) ? static_cast<uint32_t>(std::clamp(ev::toDouble(a[i]), 0.0, 4294967295.0)) : 0u;
}

/// Hands on what the match has to say. An app's own error comes last, out of the call that met it.
Value finish(const std::shared_ptr<MatchState>& st, Value result) {
    ev::Persistent out(result);
    st->busy = false;
    for (const net::MatchPacket& p : st->match->takePackets()) {
        if (st->closed || !ev::isObject(st->target.get())) break;
        ev::Persistent bytes(makeUint8Array(p.bytes));
        ObjectBuilder o;
        o.set("reliable", ev::fromBool(p.reliable));
        o.set("channel", ev::fromDouble(p.reliable ? 0 : 1));
        o.set("nodelay", ev::fromBool(true));
        ev::Persistent opts(o.get()), send(ev::getProperty(st->target.get(), "send"));
        const Value argv[3] = {ev::fromDouble(p.peer), bytes.get(), opts.get()};
        ev::call(send.get(), st->target.get(), argv);
    }
    for (const net::MatchEvent& e : st->match->takeEvents()) {
        const ev::Persistent& fn = e.kind == net::MatchEvent::Diverged ? st->onDiverged : st->onRestored;
        if (!ev::isFunction(fn.get())) continue;
        ObjectBuilder o;
        o.set("frame", ev::fromDouble(e.frame));
        o.set("peer", ev::fromDouble(e.peer));
        const Value arg = o.get();
        const auto r = ev::call(fn.get(), ev::undefined(), std::span<const Value>(&arg, 1));
        if (r.thrown) st->game.note(true, r.value, {});
    }
    if (st->game.wrong()) {
        const bool threw = std::exchange(st->game.threw, false);
        const std::string err = std::exchange(st->game.err, {});
        ev::Persistent exc(st->game.exc.get());
        st->game.exc.set(ev::undefined());
        return threw ? ev::throwValue(exc.get()) : ev::throwError("Match: " + err);
    }
    return out.get();
}

/// The match behind `self`, for a call that changes it; null once an error is thrown.
std::shared_ptr<MatchState> enter(Value self, const char* fn) {
    auto* h = static_cast<MatchHolder*>(g_matchClass.unwrap(self));
    if (!h) { ev::throwTypeError(std::string("Match.") + fn + ": not a Match"); return nullptr; }
    if (h->st->closed) { ev::throwError(std::string("Match.") + fn + ": the match is closed"); return nullptr; }
    if (h->st->busy) { ev::throwError(std::string("Match.") + fn + ": called from inside its own tick"); return nullptr; }
    h->st->busy = true;
    return h->st;
}

Value js_step(Value self, std::span<const Value> a) {
    const auto st = enter(self, "step");
    if (!st) return ev::undefined();
    const double in = !a.empty() && ev::isNumber(a[0]) ? ev::toDouble(a[0]) : 0.0;
    const uint32_t ran = st->match->step(static_cast<int32_t>(static_cast<int64_t>(std::isfinite(in) ? in : 0.0)), timeArg(a, 1));
    return finish(st, ev::fromDouble(ran));
}

Value js_poll(Value self, std::span<const Value> a) {
    const auto st = enter(self, "poll");
    if (!st) return ev::undefined();
    st->match->poll(timeArg(a, 0));
    return finish(st, ev::undefined());
}

std::vector<uint8_t> bytesOf(Value v) {
    const auto copy = [](const auto& i) {
        const auto* p = static_cast<const uint8_t*>(i.data);
        return p ? std::vector<uint8_t>(p, p + i.byteLength) : std::vector<uint8_t>();
    };
    if (ev::isTypedArray(v)) return copy(ev::typedArrayInfo(v));
    if (ev::isArrayBuffer(v)) return copy(ev::arrayBufferInfo(v));
    return {};
}

Value js_receive(Value self, std::span<const Value> a) {
    const auto st = enter(self, "receive");
    if (!st) return ev::undefined();
    // Restoring a state calls into the app, which may move the bytes: they are copied.
    const std::vector<uint8_t> bytes = a.size() > 1 ? bytesOf(a[1]) : std::vector<uint8_t>();
    return finish(st, ev::fromBool(st->match->receive(u32Arg(a, 0), bytes, timeArg(a, 2))));
}

Value js_addPeer(Value self, std::span<const Value> a) {
    const auto st = enter(self, "addPeer");
    if (!st) return ev::undefined();
    st->match->addPeer(u32Arg(a, 0));
    return finish(st, ev::undefined());
}

Value js_removePeer(Value self, std::span<const Value> a) {
    const auto st = enter(self, "removePeer");
    if (!st) return ev::undefined();
    st->match->removePeer(u32Arg(a, 0));
    return finish(st, ev::undefined());
}

void listen(MatchState& st, bool on) {
    if (!ev::isObject(st.netObj.get())) return;
    ev::Persistent fn(ev::getProperty(st.netObj.get(), on ? "addEventListener" : "removeEventListener"));
    if (!ev::isFunction(fn.get())) return;
    const auto each = [&](const char* name, const ev::Persistent& f) {
        const Value argv[2] = {ev::fromUtf8(name), f.get()};
        ev::call(fn.get(), st.netObj.get(), argv);
    };
    each("message", st.onMessage);
    each("connect", st.onConnect);
    each("disconnect", st.onDisconnect);
}

void attach(const std::shared_ptr<MatchState>& st) {
    const std::weak_ptr<MatchState> weak = st;
    const auto handler = [weak](auto body) {
        return ev::makeFunction([weak, body](Value, std::span<const Value> a) -> Value {
            const auto s = weak.lock();
            if (!s || s->closed || s->busy || a.empty() || !ev::isNumber(a[0])) return ev::undefined();
            s->busy = true;
            body(s, a);
            return finish(s, ev::undefined());
        }, 2);
    };
    st->onMessage.set(handler([](const std::shared_ptr<MatchState>& s, std::span<const Value> a) {
        if (a.size() > 1) s->match->receive(u32Arg(a, 0), bytesOf(a[1]), steadyMs());
    }));
    st->onConnect.set(handler([](const std::shared_ptr<MatchState>& s, std::span<const Value> a) { s->match->addPeer(u32Arg(a, 0)); }));
    st->onDisconnect.set(handler([](const std::shared_ptr<MatchState>& s, std::span<const Value> a) { s->match->removePeer(u32Arg(a, 0)); }));
    listen(*st, true);
    ev::Persistent peers(ev::getProperty(st->netObj.get(), "peers"));
    if (!ev::isFunction(peers.get())) return;
    const auto r = ev::call(peers.get(), st->netObj.get(), {});
    if (r.thrown || !ev::isArray(r.value)) return;
    ev::Persistent list(r.value);
    for (uint32_t i = 0; i < jsArrayLen(list.get()); ++i) {
        const Value id = ev::getElement(list.get(), i);
        if (ev::isNumber(id)) st->match->addPeer(static_cast<uint32_t>(ev::toDouble(id)));
    }
}

Value js_close(Value self, std::span<const Value>) {
    auto* h = static_cast<MatchHolder*>(g_matchClass.unwrap(self));
    if (!h || h->st->closed) return ev::undefined();
    h->st->closed = true;
    listen(*h->st, false);
    h->st->game.kept.clear();
    return ev::undefined();
}

Value js_stats(Value self, std::span<const Value>) {
    auto* h = static_cast<MatchHolder*>(g_matchClass.unwrap(self));
    if (!h) return ev::throwTypeError("Match.stats: not a Match");
    const net::MatchStats s = h->st->match->stats();
    ObjectBuilder o;
    const auto num = [&](const char* k, double v) { o.set(k, ev::fromDouble(v)); };
    num("frame", s.frame);
    num("settled", s.settled);
    num("delay", s.delay);
    num("rttMs", s.rttMs);
    o.set("waiting", ev::fromBool(s.waiting));
    o.set("restoring", ev::fromBool(s.restoring));
    num("rollbacks", s.rollbacks);
    num("framesRerun", static_cast<double>(s.framesRerun));
    num("diverged", s.diverged);
    num("restored", s.restored);
    num("refused", static_cast<double>(s.refused));
    num("keptFrames", static_cast<double>(h->st->game.kept.size()));
    return o.get();
}

Value js_hashAt(Value self, std::span<const Value> a) {
    auto* h = static_cast<MatchHolder*>(g_matchClass.unwrap(self));
    if (!h) return ev::throwTypeError("Match.hashAt: not a Match");
    const std::string hash = h->st->match->settledHash(u32Arg(a, 0));
    return hash.empty() ? ev::null() : ev::fromUtf8(hash);
}

Value js_inputsAt(Value self, std::span<const Value> a) {
    auto* h = static_cast<MatchHolder*>(g_matchClass.unwrap(self));
    if (!h) return ev::throwTypeError("Match.inputsAt: not a Match");
    const net::Match& m = *h->st->match;
    ev::Persistent arr(ev::makeArray(m.config().players));
    for (uint32_t p = 0; p < m.config().players; ++p) {
        int32_t v = 0;
        if (!m.inputAt(u32Arg(a, 0), p, v)) return ev::null();
        arr.set(ev::setElement(arr.get(), p, ev::fromDouble(v)));
    }
    return arr.get();
}

Value js_createMatch(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.createMatch");
    if (!tl) return ev::undefined();
    if (a.empty() || !ev::isFunction(a[0])) return ev::throwTypeError("Timeline.createMatch(tick, opts): tick(inputs, frame) is a function");
    ev::Persistent timeline(self), tick(a[0]), opts(a.size() > 1 && ev::isObject(a[1]) ? a[1] : ev::createObject());

    net::MatchConfig c;
    const auto num = [&](const char* k, uint32_t& out, uint32_t most) {
        const Value v = ev::getProperty(opts.get(), k);
        if (ev::isNumber(v)) out = static_cast<uint32_t>(std::clamp(ev::toDouble(v), 0.0, static_cast<double>(most)));
    };
    num("players", c.players, net::kMatchPlayers);
    num("me", c.me, net::kMatchPlayers - 1);
    c.host = c.me == 0;
    if (const Value v = ev::getProperty(opts.get(), "host"); ev::isBool(v)) c.host = ev::toBool(v);
    num("window", c.window, 2048);
    num("settle", c.settle, 1024);
    num("hold", c.hold, 1024);
    num("delayMin", c.delayMin, 60);
    num("delayMax", c.delayMax, 60);
    num("catchUp", c.catchUp, 64);
    num("hashEvery", c.hashEvery, 3600);
    if (const Value v = ev::getProperty(opts.get(), "fps"); ev::isNumber(v) && ev::toDouble(v) > 0) c.frameMs = 1000.0 / ev::toDouble(v);

    auto st = std::make_shared<MatchState>();
    st->timelineJs.set(timeline.get());
    st->game.tl = tl;
    st->game.tickFn.set(tick.get());
    st->onDiverged.set(ev::getProperty(opts.get(), "ondiverged"));
    st->onRestored.set(ev::getProperty(opts.get(), "onrestored"));
    st->busy = true;
    st->match.emplace(c, st->game);

    const Value transport = ev::getProperty(opts.get(), "transport");
    if (ev::isObject(transport)) {
        st->target.set(transport);
    } else {
        Value net = ev::getProperty(opts.get(), "net");
        if (!ev::isObject(net)) {
            const ev::GlobalValue bro = ev::globalValue("bro");
            if (bro.found && ev::isObject(bro.value)) net = ev::getProperty(bro.value, "net");
        }
        if (!ev::isObject(net)) return ev::throwError("Timeline.createMatch: there is no bro.net here; pass a transport");
        st->target.set(net);
        st->netObj.set(net);
        attach(st);
    }
    ev::Persistent inst(g_matchClass.createInstance(std::make_unique<MatchHolder>(MatchHolder{st})));
    ev::setProperty(inst.get(), "timeline", timeline.get());
    return finish(st, inst.get());
}

}  // namespace

void decorateTimelineMatchMethods(ObjectBuilder& proto) {
    g_matchClass.install("Match", 0, nullptr, [](ev::ObjectBuilder& b) {
        b.def("step", 1, &js_step);
        b.def("poll", 0, &js_poll);
        b.def("receive", 2, &js_receive);
        b.def("addPeer", 1, &js_addPeer);
        b.def("removePeer", 1, &js_removePeer);
        b.def("stats", 0, &js_stats);
        b.def("hashAt", 1, &js_hashAt);
        b.def("inputsAt", 1, &js_inputsAt);
        b.def("close", 0, &js_close);
    }, /*global=*/false);
    proto.def("createMatch", 2, &js_createMatch);
}

}  // namespace bro::bronze_host::timeline_detail
