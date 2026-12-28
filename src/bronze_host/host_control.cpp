// The agent-control commands that need the page's JS realm
// (docs/agent-control.md): eval, and the DOM views the headless inspector
// already draws (inspect, dom, style). Registered on the engine's
// ControlServer (engine/control.h) when the web host globals install; they
// run on the engine thread between frames, like every control command.
//
// eval compiles the text in-process (bronze's JIT, as `eval()` does) and
// replies with its completion value: a string as itself, anything else as
// JSON (elements as "<tag#id.class>"). A promise is awaited — `(async () =>
// { ... })()` is how a script waits — and a throw or rejection replies as an
// error carrying the stack.
//
// Headless tests reach the same commands through controlCommand(...argv),
// which returns an id, and controlResult(id): null while the command is
// still running (advanceTime plays it out), else { ok, payload }.

#include "bronze_host/host_control.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_context.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_headless_internal.h"
#include "bronze_host/profile_capture.h"

#include "dom/document.h"
#include "dom/element.h"
#include "engine/agent_view.h"
#include "engine/control.h"
#include "engine/engine.h"
#include "platform/control_protocol.h"
#include "platform/inbox_bundle.h"
#include "util/json_out.h"
#include "util/log.h"
#include "util/main_loop_wake.h"
#include "util/time.h"

#include <brolink/paths.h>
#include <brolink/stream.h>
#include <brolink/wire.h>

#include <atomic>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

namespace bro::bronze_host {

namespace {

constexpr const char* kSettleSource = R"JS((function (id, v, thrown, reply) {
  function fmt(x) {
    if (typeof x === 'string') return x;
    if (x === undefined) return 'undefined';
    if (typeof x === 'function') return String(x);
    var seen = new Set();
    try {
      var s = JSON.stringify(x, function (k, val) {
        if (val && typeof val === 'object') {
          if (typeof val.tagName === 'string' && typeof val.getBoundingClientRect === 'function') {
            var d = '<' + val.tagName.toLowerCase();
            if (val.id) d += '#' + val.id;
            var cls = (val.getAttribute('class') || '').trim();
            if (cls) d += '.' + cls.split(/\s+/).join('.');
            return d + '>';
          }
          if (seen.has(val)) return '[circular]';
          seen.add(val);
        }
        if (typeof val === 'bigint') return String(val);
        return val;
      }, 2);
      return s === undefined ? String(x) : s;
    } catch (e) {
      return String(x);
    }
  }
  function err(e) {
    if (e && e.stack) return String(e.stack);
    if (e && e.name) return e.name + ': ' + e.message;
    return String(e);
  }
  if (thrown) { reply(id, false, err(v)); return; }
  if (v && typeof v === 'object' && typeof v.then === 'function') {
    v.then(function (x) { reply(id, true, fmt(x)); }, function (e) { reply(id, false, err(e)); });
    return;
  }
  reply(id, true, fmt(v));
}))JS";

struct EvalState {
    engine::Engine* ownerEngine = nullptr;
    ev::Realm* ownerRealm = nullptr;
    std::unique_ptr<ev::Persistent> settle;
    std::unique_ptr<ev::Persistent> reply;
    uint64_t nextId = 1;
    std::map<uint64_t, engine::ControlCallPtr> pending;
};

// For controlCommand / controlResult.
struct LocalResult {
    std::atomic<bool> done{false};
    bool ok = false;
    std::string payload;
};

struct ClientDone {
    uint64_t id = 0;
    bool ok = false;
    std::string payload;
    std::string file;
};
struct ClientCallback {
    ev::Realm* realm = nullptr;
    std::unique_ptr<ev::Persistent> fn;
};
struct ControlClientQueue {
    std::mutex mu;
    std::vector<ClientDone> done;
};

struct HostControlState {
    EvalState eval;
    std::map<uint64_t, std::shared_ptr<LocalResult>> local;
    uint64_t localNext = 1;
    std::shared_ptr<ControlClientQueue> clientQueue = std::make_shared<ControlClientQueue>();
    std::map<uint64_t, ClientCallback> clientCb;  // engine thread
    uint64_t clientNext = 1;
    std::unique_ptr<ev::Persistent> inboxNs;      // the compiled namespace, once read
    engine::Engine* inboxOwnerEngine = nullptr;
    ev::Realm* inboxOwnerRealm = nullptr;
    engine::Engine* pumpingEngine = nullptr;
};

HostControlState& controlState() {
    return hostContext().slot<HostControlState>(HostSlot::Control);
}

HostControlState* controlStateIfPresent() {
    return hostContext().slotIfPresent<HostControlState>(HostSlot::Control);
}

bool ensureSettle(engine::Engine& engine, std::string* why) {
    auto& evSt = controlState().eval;
    if (evSt.settle && evSt.ownerEngine == &engine && evSt.ownerRealm == ev::currentRealm()) return true;
    auto res = evalScriptJitResult(engine, kSettleSource, "<bro-ctl>", nullptr, false, ScriptGoal::Module);
    if (res.thrown || !ev::isFunction(res.value)) {
        if (why) *why = "could not compile the eval helper";
        return false;
    }
    evSt.ownerEngine = &engine;
    evSt.ownerRealm = ev::currentRealm();
    evSt.settle = std::make_unique<ev::Persistent>(res.value);
    evSt.reply = std::make_unique<ev::Persistent>(ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            if (a.size() < 3) return ev::undefined();
            auto* st = controlStateIfPresent();
            if (!st) return ev::undefined();
            const uint64_t id = static_cast<uint64_t>(ev::toDouble(a[0]));
            const bool ok = ev::toBool(a[1]);
            std::string text = ev::toUtf8(a[2]);
            auto it = st->eval.pending.find(id);
            if (it == st->eval.pending.end()) return ev::undefined();
            engine::ControlCallPtr call = it->second;
            st->eval.pending.erase(it);
            if (ok) call->ok(std::move(text));
            else call->fail(std::move(text));
            return ev::undefined();
        },
        3, "reply"));
    return true;
}

void cmdEval(engine::ControlServer& server, const engine::ControlCallPtr& call) {
    engine::Engine& engine = server.engine();
    std::string code;
    for (const auto& a : call->positional()) code += (code.empty() ? "" : " ") + a;
    if (code.empty()) return call->fail("usage: eval <javascript>  (a promise is awaited)");
    std::string why;
    if (!ensureSettle(engine, &why)) return call->fail(why);

    auto& evSt = controlState().eval;
    const uint64_t id = evSt.nextId++;
    evSt.pending[id] = call;
    // A unit of its own, not a classic script: its declarations are its own
    // bindings while it runs, so a script that reloads the page
    // (`location.reload()`, then more statements) still has them after the
    // page's realm is replaced.
    auto res = evalScriptJitResult(engine, code, "<bro-ctl eval>");
    ev::Persistent value(res.value);
    ev::Persistent idv(ev::fromDouble(static_cast<double>(id)));
    ev::Persistent thrown(ev::fromBool(res.thrown));
    Value args[4] = {idv.get(), value.get(), thrown.get(), evSt.reply->get()};
    auto r = ev::call(evSt.settle->get(), ev::undefined(), std::span<const Value>(args, 4));
    if (r.thrown && !call->done()) {
        evSt.pending.erase(id);
        call->fail("formatting the result threw: " + ev::toUtf8(r.value));
        return;
    }
    if (call->done()) return;

    // A promise: settled by a later frame's microtasks, or timed out.
    engine::ControlServer* s = &server;
    const double deadline = server.clockMs() + call->number("timeout", 10000);
    server.addTicker([s, call, id, deadline]() {
        if (call->done()) return true;
        if (s->clockMs() < deadline) return false;
        if (auto* st = controlStateIfPresent()) st->eval.pending.erase(id);
        call->fail("the promise did not settle in time (--timeout=ms)");
        return true;
    });
}

dom::Element* queryOne(engine::Engine& engine, const std::string& sel, std::string* why) {
    dom::Document* doc = engine.document();
    if (!doc) {
        if (why) *why = "no document";
        return nullptr;
    }
    if (!dom::Element::isValidSelector(sel)) {
        if (why) *why = "bad selector '" + sel + "'";
        return nullptr;
    }
    dom::Element* el = nullptr;
    try {
        el = doc->querySelector(sel);
    } catch (...) {
    }
    if (!el && why) *why = "nothing matches '" + sel + "'";
    if (el) engine.flushLayoutForRead(doc);
    return el;
}

void cmdDom(engine::ControlServer& server, const engine::ControlCallPtr& call) {
    std::string why;
    dom::Element* el = queryOne(server.engine(), call->arg(0, "body"), &why);
    if (!el) return call->fail(why);
    const int depth = std::atoi(call->arg(1, "4").c_str());
    std::ostringstream out;
    buildTreeString(out, el, 0, depth, "");
    call->ok(out.str());
}

void cmdInspect(engine::ControlServer& server, const engine::ControlCallPtr& call) {
    std::string why;
    dom::Element* el = queryOne(server.engine(), call->arg(0), &why);
    if (!el) return call->fail(call->arg(0).empty() ? "usage: inspect <selector> [--verbose]" : why);
    call->ok(buildInspectString(el, call->flag("verbose")));
}

void cmdStyle(engine::ControlServer& server, const engine::ControlCallPtr& call) {
    auto args = call->positional();
    if (args.empty()) return call->fail("usage: style <selector> [property...]");
    std::string why;
    dom::Element* el = queryOne(server.engine(), args[0], &why);
    if (!el) return call->fail(why);
    const auto& cs = el->computedStyle();
    util::JsonOut j;
    j.beginObject();
    if (args.size() > 1) {
        for (size_t i = 1; i < args.size(); ++i) {
            auto it = cs.find(args[i]);
            j.key(args[i]);
            if (it != cs.end()) j.string(it->second);
            else j.null();
        }
    } else {
        for (const auto& [k, v] : cs) j.key(k).string(v);
    }
    j.endObject();
    call->ok(j.take());
}

void cmdCompartments(engine::ControlServer&, const engine::ControlCallPtr& call) {
    const std::vector<CompartmentDiagnostics> comps = compartmentDiagnostics();
    if (call->flag("json")) {
        util::JsonOut j;
        j.beginArray();
        for (const auto& d : comps) {
            j.beginObject()
                .key("id").number(static_cast<double>(d.id))
                .key("kind").string(compartmentKindName(d.kind))
                .key("name").string(d.name)
                .key("responding").boolean(d.responding)
                .key("overruns").number(static_cast<double>(d.overruns))
                .key("longestOverrunMs").number(d.longestOverrunMs)
                .key("longestOverrunSite").string(d.longestOverrunSite)
                .endObject();
        }
        j.endArray();
        return call->ok(j.take());
    }
    if (comps.empty()) return call->ok("no live child compartments\n");
    std::ostringstream out;
    for (const auto& d : comps) {
        out << d.id << " [" << compartmentKindName(d.kind) << "] " << d.name
            << " responding=" << (d.responding ? "true" : "false")
            << " overruns=" << d.overruns
            << " longestOverrunMs=" << d.longestOverrunMs << "\n";
        if (!d.longestOverrunSite.empty()) out << "  site: " << d.longestOverrunSite << "\n";
    }
    call->ok(out.str());
}

// ---------------------------------------------------------------------------
// bro.inbox (docs/inbox-api.js, docs/agent-inbox.md): the agent inbox for a
// page, over a small control-protocol client. A command goes to the session's
// inbox: in-process when this engine is the display (helm's own UI) or no
// display serves (a lone window, headless), otherwise to the display's control
// endpoint on a thread of its own (an app of the session). Replies are handed
// to their callbacks by a frame pump, never inside the call that asked.
// ---------------------------------------------------------------------------

void clearEvalState(const char* why) {
    auto* st = controlStateIfPresent();
    if (!st) return;
    for (auto& [id, call] : st->eval.pending) {
        if (call && !call->done()) call->fail(why);
    }
    st->eval.pending.clear();
    st->eval.settle.reset();
    st->eval.reply.reset();
    st->eval.ownerEngine = nullptr;
    st->eval.ownerRealm = nullptr;
}

void clearInboxState() {
    auto* st = controlStateIfPresent();
    if (!st) return;
    st->clientCb.clear();
    st->inboxNs.reset();
    st->inboxOwnerEngine = nullptr;
    st->inboxOwnerRealm = nullptr;
}

void clientFinished(const std::shared_ptr<ControlClientQueue>& q, uint64_t id, bool ok,
                    std::string payload, std::string file) {
    {
        std::lock_guard<std::mutex> lk(q->mu);
        q->done.push_back({id, ok, std::move(payload), std::move(file)});
    }
    util::wakeMainLoop();
}

// The address to send to, or empty for in-process. `endpoint`: "" the
// session's inbox, "self" this engine's, else a control endpoint's name. A
// named one without an address (a bad name, a socket path longer than the
// system allows) is not this engine: `why` says what is wrong with it.
std::string clientAddress(engine::Engine& engine, const std::string& endpoint, std::string& why) {
    if (endpoint == "self") return {};
    const std::string name = endpoint.empty() ? std::string("display") : endpoint;
    std::string err;
    const std::string address = brolink::local_address(platform::control::kApp, name, &err);
    if (!endpoint.empty() && address.empty()) why = err.empty() ? "no address for '" + name + "'" : err;
    if (endpoint.empty()) {
        // A headless engine is no part of the session (a test beside a live
        // desktop must not reach it): its own inbox, unless one is named.
        if (engine.displayMode() == engine::DisplayMode::Headless) return {};
        if (!engine::controlDisplayServes()) return {};
        if (engine.control().running() && engine.control().socketPath() == address) return {};
    }
    return address;
}

// One request on a connection of its own, on a thread of its own (a held
// poll can take its time without holding anything else up).
void clientSend(std::shared_ptr<ControlClientQueue> q, uint64_t id, std::string address,
                std::vector<std::string> argv, uint64_t outArg) {
    std::thread([q = std::move(q), id, address = std::move(address), argv = std::move(argv), outArg] {
        namespace control = platform::control;
        std::string err;
        auto stream = brolink::connect_local(address, &err);
        if (!stream) return clientFinished(q, id, false, "cannot reach the inbox at " + address + ": " + err, {});
        if (!stream->write(control::encodeRequest(1, argv, outArg)))
            return clientFinished(q, id, false, "the inbox connection failed", {});
        brolink::wire::MessageSplitter split(control::kMaxMessage);
        brolink::wire::MessageSplitter::Message m;
        char buf[65536];
        for (;;) {
            while (split.next(m)) {
                uint64_t rid = 0;
                bool ok = false;
                std::string payload, file;
                if (m.type != control::kReply || !control::decodeReply(m.payload, rid, ok, payload, file))
                    return clientFinished(q, id, false, "a malformed reply from the inbox", {});
                return clientFinished(q, id, ok, std::move(payload), std::move(file));
            }
            const size_t n = stream->read(buf, sizeof buf);
            if (n == 0) return clientFinished(q, id, false, "the inbox closed the connection", {});
            split.feed(buf, n);
        }
    }).detach();
}

// The bytes of a JS value: a string's UTF-8, a typed array's or an
// ArrayBuffer's contents.
std::string bytesOf(Value v) {
    if (ev::isString(v)) return ev::toUtf8(v);
    if (ev::TypedArrayInfo t = ev::typedArrayInfo(v)) {
        if (!t.data || t.byteLength == 0) return {};
        return std::string(reinterpret_cast<const char*>(t.data), t.byteLength);
    }
    if (ev::ArrayBufferInfo b = ev::arrayBufferInfo(v)) {
        if (!b.data || b.byteLength == 0) return {};
        return std::string(reinterpret_cast<const char*>(b.data), b.byteLength);
    }
    return {};
}

uint32_t lengthOf(Value arr) {
    const double d = ev::toDouble(ev::getProperty(arr, "length"));
    if (!std::isfinite(d) || d <= 0.0) return 0;
    return static_cast<uint32_t>(std::min(d, 65536.0));
}

// `--files=` plus the bundle of [{name, data}].
std::string filesArgument(Value list) {
    ev::Persistent files(list);
    std::vector<platform::inbox::File> out;
    const uint32_t n = lengthOf(files.get());
    for (uint32_t i = 0; i < n; ++i) {
        ev::Persistent f(ev::getElement(files.get(), i));
        platform::inbox::File file;
        file.name = ev::toUtf8(ev::getProperty(f.get(), "name"));
        ev::Persistent data(ev::getProperty(f.get(), "data"));
        file.bytes = bytesOf(data.get());
        out.push_back(std::move(file));
    }
    return "--files=" + platform::inbox::encode(out);
}

// __broControl.call(argv, endpoint, outArg, cb): argv's strings, an element
// {files: [{name, data}]} becoming a --files= bundle; cb(ok, payload, files)
// with files [{name, data: Uint8Array}] from the reply's bundle.
Value nativeControlCall(engine::Engine& engine, std::span<const Value> a) {
    if (a.size() < 4 || !ev::isFunction(a[3])) return ev::undefined();
    ev::Persistent arr(a[0]);
    ev::Persistent cb(a[3]);
    const std::string endpoint = ev::isString(a[1]) ? ev::toUtf8(a[1]) : std::string();
    const uint64_t outArg = static_cast<uint64_t>(ev::toDouble(a[2]));
    std::vector<std::string> argv;
    const uint32_t n = lengthOf(arr.get());
    for (uint32_t i = 0; i < n; ++i) {
        ev::Persistent el(ev::getElement(arr.get(), i));
        if (ev::isString(el.get())) {
            argv.push_back(ev::toUtf8(el.get()));
        } else if (ev::isObject(el.get())) {
            ev::Persistent files(ev::getProperty(el.get(), "files"));
            argv.push_back(filesArgument(files.get()));
        } else {
            argv.push_back(ev::toUtf8(el.get()));
        }
    }
    // The host's gate first (host_access.h): sending arbitrary commands to
    // another engine's control socket allows eval in that process (including
    // the desktop shell), so it requires Spawn rather than Net — save the
    // session inbox's own requests that carry no direct file-path arguments.
    // In-process commands ask for the paths they touch, and Spawn on `launch`
    // or `pick` (which seeds persistent file-dialog picks).
    std::string why;
    const std::string address = clientAddress(engine, endpoint, why);
    if (!why.empty()) {
        requireSpawnAccess("control endpoint " + endpoint);
        return ev::throwError("cannot reach the inbox at '" + endpoint + "': " + why);
    }
    std::vector<std::string> argvForPaths = argv;
    if (outArg > 0 && outArg < argvForPaths.size()) argvForPaths[static_cast<size_t>(outArg)].clear();
    const auto paths = controlPaths(argvForPaths);
    const bool inboxRequest =
        endpoint.empty() && !argv.empty() &&
        (argv[0] == "inbox" || argv[0] == "agents" || argv[0] == "ask") && paths.empty();
    if (!address.empty() && !inboxRequest) requireSpawnAccess("control endpoint " + address);
    if (address.empty()) {
        for (const ControlPath& p : paths) requirePathAccess(p.path, p.write);
        if (!argv.empty() && argv[0] == "launch") requireSpawnAccess(argv.size() > 1 ? argv[1] : std::string());
        if (!argv.empty() && argv[0] == "pick") requireSpawnAccess("pick");
    }
    auto& st = controlState();
    const uint64_t id = st.clientNext++;
    st.clientCb[id] = ClientCallback{ev::currentRealm(), std::make_unique<ev::Persistent>(cb.get())};
    if (address.empty()) {
        auto q = st.clientQueue;
        engine.control().dispatchWithFile(
            std::move(argv), static_cast<size_t>(outArg),
            [q, id](bool ok, std::string payload, std::string file) {
                clientFinished(q, id, ok, std::move(payload), std::move(file));
            },
            engine::ControlServer::inProcess());
    } else {
        clientSend(st.clientQueue, id, address, std::move(argv), outArg);
    }
    return ev::fromDouble(static_cast<double>(id));
}

// The frame pump: each finished request's callback, on the engine thread.
void pumpControlClient() {
    auto* st = controlStateIfPresent();
    if (!st) return;
    std::vector<ClientDone> done;
    {
        std::lock_guard<std::mutex> lk(st->clientQueue->mu);
        if (st->clientQueue->done.empty()) return;
        done.swap(st->clientQueue->done);
    }
    for (ClientDone& d : done) {
        auto it = st->clientCb.find(d.id);
        if (it == st->clientCb.end()) continue;
        ClientCallback cb = std::move(it->second);
        st->clientCb.erase(it);
        if (!cb.fn) continue;
        ev::RealmScope realmScope(cb.realm);
        std::vector<platform::inbox::File> files;
        std::string why;
        if (d.ok && !platform::inbox::decode(d.file, files, &why)) LOG_WARN("bro.inbox: %s", why.c_str());
        ev::Persistent list(ev::makeArray(0));
        for (uint32_t i = 0; i < files.size(); ++i) {
            ev::Persistent item(ev::createObject());
            ev::Persistent name(ev::fromUtf8(files[i].name));
            ev::setProperty(item.get(), "name", name.get());
            ev::Persistent data(ev::createTypedArray(ev::elements::Uint8, static_cast<uint32_t>(files[i].bytes.size())));
            ev::fillTypedArray(data.get(), std::span<const uint8_t>(
                                               reinterpret_cast<const uint8_t*>(files[i].bytes.data()), files[i].bytes.size()));
            ev::setProperty(item.get(), "data", data.get());
            ev::setElement(list.get(), i, item.get());
        }
        ev::Persistent okv(ev::fromBool(d.ok));
        ev::Persistent payload(ev::fromUtf8(d.payload));
        Value args[3] = {okv.get(), payload.get(), list.get()};
        auto r = ev::call(cb.fn->get(), ev::undefined(), std::span<const Value>(args, 3));
        if (r.thrown) LOG_WARN("bro.inbox: a callback threw: %s", ev::toUtf8(r.value).c_str());
    }
}

// The namespace itself, in JS over __broControl.call: compiled the first time
// bro.inbox is read, so a page that never touches it pays nothing.
constexpr const char* kInboxSource = R"JS((function (native) {
  'use strict';
  var state = { endpoint: '' };
  function raw(argv, outArg) {
    return new Promise(function (resolve, reject) {
      native.call(argv, state.endpoint, outArg || 0, function (ok, payload, files) {
        if (ok) resolve({ payload: payload, files: files || [] });
        else reject(new Error(payload));
      });
    });
  }
  function json(r) { return JSON.parse(r.payload); }
  function withFiles(r) {
    var s = JSON.parse(r.payload);
    if (s.state === 'done') s.files = r.files;
    return s;
  }
  function me() {
    try { if (globalThis.bro && bro.app && bro.app.id) return String(bro.app.id); } catch (e) {}
    return 'app';
  }
  var defineProp = Object.defineProperty;
  function append(a, x) { defineProp(a, a.length, { value: x, writable: true, enumerable: true, configurable: true }); }
  function appendFiles(argv, files) { if (files && files.length) append(argv, { files: files }); }
  function pause(ms) { return new Promise(function (res) { setTimeout(res, ms); }); }
  var ns = {
    get endpoint() { return state.endpoint; },
    set endpoint(v) { state.endpoint = v ? String(v) : ''; },
    agents: function () { return raw(['agents', '--json']).then(json); },
    ask: function (name, text, o) {
      o = o || {};
      var argv = ['ask', String(name), 'files.bin', '--text=' + String(text), '--from=' + (o.from || me())];
      appendFiles(argv, o.files);
      if (o.wait) append(argv, '--wait=' + Number(o.wait));
      return raw(argv, 2).then(withFiles);
    },
    status: function (id, o) {
      o = o || {};
      var argv = ['inbox', 'status', String(id), '--since=' + (o.since || 0)];
      if (o.wait) append(argv, '--wait=' + Number(o.wait));
      return raw(argv).then(json);
    },
    result: function (id, o) {
      o = o || {};
      var argv = ['inbox', 'result', String(id), 'files.bin'];
      if (o.wait) append(argv, '--wait=' + Number(o.wait));
      return raw(argv, 3).then(withFiles);
    },
    cancel: function (id) { return raw(['inbox', 'cancel', String(id), '--from=' + me()]).then(json); },
    log: function (o) {
      o = o || {};
      var argv = ['inbox', 'log', '--limit=' + (o.limit || 50)];
      if (o.id) append(argv, '--id=' + o.id);
      return raw(argv).then(function (r) {
        return r.payload.split('\n').filter(function (l) { return l.length > 0; })
          .map(function (l) { return JSON.parse(l); });
      });
    },
    events: function (o) {
      o = o || {};
      var argv = ['inbox', 'events', '--since=' + (o.since || 0)];
      if (o.wait) append(argv, '--wait=' + Number(o.wait));
      return raw(argv).then(json);
    },
    watch: function (fn, o) {
      o = o || {};
      var stopped = false;
      var since = o.since;
      (async function () {
        if (since === undefined) {
          try { since = (await ns.events({ since: 0 })).next; } catch (e) { since = 0; }
        }
        while (!stopped) {
          try {
            var r = await ns.events({ since: since, wait: 20 });
            since = r.next;
            for (var i = 0; i < r.events.length && !stopped; i++) {
              try { fn(r.events[i]); } catch (e) { console.error('bro.inbox.watch: ' + e); }
            }
          } catch (e) {
            if (!stopped) await pause(1000);
          }
        }
      })();
      return { stop: function () { stopped = true; } };
    },
    serve: async function (name, o, handler) {
      if (typeof o === 'function') { handler = o; o = {}; }
      o = o || {};
      name = String(name);
      function register(replace) {
        var argv = ['inbox', 'register', name, '--about=' + (o.about || '')];
        if (replace) append(argv, '--replace');
        return raw(argv).then(json).then(function (r) { return r.token; });
      }
      var token = await register(!!o.replace);
      var closed = false;
      var active = {};
      async function answer(req) {
        var ctx = {
          cancelled: false,
          oncancel: null,
          read: function () {
            return raw(['inbox', 'read', token, req.id]).catch(function () {});
          },
          progress: function (t) {
            return raw(['inbox', 'progress', token, req.id, '--text=' + String(t)]).catch(function () {});
          }
        };
        active[req.id] = ctx;
        await ctx.read();
        var argv;
        try {
          var out = await handler(req, ctx);
          if (out === undefined || out === null) out = '';
          if (typeof out === 'string') out = { text: out };
          argv = ['inbox', 'reply', token, req.id, '--text=' + String(out.text || '')];
          appendFiles(argv, out.files);
        } catch (e) {
          argv = ['inbox', 'reply', token, req.id, '--text=' + String((e && e.message) || e), '--failed'];
        }
        delete active[req.id];
        if (!ctx.cancelled) await raw(argv).catch(function () {});
      }
      (async function () {
        while (!closed) {
          var r;
          try {
            r = await raw(['inbox', 'next', token, 'files.bin', '--timeout=20000'], 3);
          } catch (e) {
            if (closed) return;
            try { token = await register(false); } catch (e2) { await pause(2000); }
            continue;
          }
          var ev = JSON.parse(r.payload);
          if (ev.type === 'request') {
            ev.files = r.files;
            answer(ev);
          } else if (ev.type === 'cancel' && active[ev.id]) {
            active[ev.id].cancelled = true;
            if (typeof active[ev.id].oncancel === 'function') active[ev.id].oncancel();
          } else if (ev.type === 'gone') {
            return;
          }
        }
      })();
      return {
        name: name,
        close: function () {
          closed = true;
          return raw(['inbox', 'unregister', token]).catch(function () {});
        }
      };
    }
  };
  return ns;
}))JS";

void installInboxNamespace(engine::Engine& engine) {
    static bool realmHookInstalled = false;
    if (!realmHookInstalled) {
        realmHookInstalled = true;
        ev::addRealmDestroyHook([](ev::Realm* r) {
            if (!onPageRealmThread()) return;  // the inbox and its callbacks are the page's
            auto* st = controlStateIfPresent();
            if (!st) return;
            if (st->eval.ownerRealm == r) clearEvalState("realm destroyed");
            if (st->inboxOwnerRealm == r) clearInboxState();
            for (auto it = st->clientCb.begin(); it != st->clientCb.end();) {
                if (it->second.realm == r) {
                    it = st->clientCb.erase(it);
                } else {
                    ++it;
                }
            }
        });
    }
    auto& st = controlState();
    if (!st.inboxOwnerEngine || st.inboxOwnerEngine == &engine || st.inboxOwnerRealm == ev::currentRealm()) {
        clearInboxState();
        st.inboxOwnerEngine = &engine;
        st.inboxOwnerRealm = ev::currentRealm();
    }
    if (st.pumpingEngine != &engine) {
        st.pumpingEngine = &engine;
        engine.addFramePump(pumpControlClient);
        engine.addShutdownHook([&engine] {
            auto* cur = controlStateIfPresent();
            if (!cur) return;
            if (cur->pumpingEngine == &engine) cur->pumpingEngine = nullptr;
            if (cur->eval.ownerEngine == &engine) clearEvalState("engine shut down");
            if (cur->inboxOwnerEngine == &engine) clearInboxState();
        });
    }
    ev::GlobalValue broG = ev::globalValue("bro");
    if (!broG.found || !ev::isObject(broG.value)) return;
    ev::Persistent bro(broG.value);
    ev::Persistent getter(ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            auto& cur = controlState();
            if (cur.inboxNs && cur.inboxOwnerEngine == &engine && cur.inboxOwnerRealm == ev::currentRealm())
                return cur.inboxNs->get();
            auto res = evalScriptJitResult(engine, kInboxSource, "<bro.inbox>", nullptr, false, ScriptGoal::Module);
            if (res.thrown || !ev::isFunction(res.value)) {
                LOG_ERROR("bro.inbox: could not compile the namespace");
                return ev::undefined();
            }
            ev::Persistent factory(res.value);
            ev::Persistent native(ev::createObject());
            ev::Persistent call(ev::makeFunction(
                [&engine](Value, std::span<const Value> a) -> Value { return nativeControlCall(engine, a); }, 4,
                "call"));
            ev::setProperty(native.get(), "call", call.get());
            Value args[1] = {native.get()};
            auto ns = ev::call(factory.get(), ev::undefined(), std::span<const Value>(args, 1));
            if (ns.thrown) {
                LOG_ERROR("bro.inbox: %s", ev::toUtf8(ns.value).c_str());
                return ev::undefined();
            }
            if (!cur.inboxOwnerEngine || (cur.inboxOwnerEngine == &engine && cur.inboxOwnerRealm == ev::currentRealm())) {
                cur.inboxNs = std::make_unique<ev::Persistent>(ns.value);
                cur.inboxOwnerEngine = &engine;
                cur.inboxOwnerRealm = ev::currentRealm();
            }
            return ns.value;
        },
        0, "get inbox"));
    ev::defineAccessor(bro.get(), "inbox", getter.get(), ev::undefined());
}

}  // namespace

// The files or folders a control command writes, or reads, where its caller
// named (screenshot [path], shot [handle] [path], record [seconds] [dir],
// profile --json= --trace= --against=, verify --sheet=, ask <agent> [out],
// inbox next|result ... [out]): read off the arguments with the exact same
// positional/option rules as engine::ControlCall::positional().
std::vector<ControlPath> controlPaths(const std::vector<std::string>& argv) {
    if (argv.empty()) return {};
    if (argv[0] == "profile") {
        std::vector<ControlPath> out;
        for (size_t i = 1; i < argv.size(); ++i) {
            if (argv[i] == "--against") {
                out.push_back({"true", false});
                continue;
            }
            if (argv[i] == "--trace") {
                out.push_back({"true", true});
                continue;
            }
            for (const char* option : {"--json=", "--trace=", "--against="}) {
                if (argv[i].rfind(option, 0) != 0) continue;
                const std::string path = argv[i].substr(std::string_view(option).size());
                if (!path.empty()) out.push_back({path, std::string_view(option) != "--against="});
            }
        }
        return out;
    }
    if (argv[0] == "verify") {
        std::vector<ControlPath> out;
        for (size_t i = 1; i < argv.size(); ++i) {
            if (argv[i] == "--sheet") {
                out.push_back({"true", true});
                continue;
            }
            if (argv[i].rfind("--sheet=", 0) != 0) continue;
            const std::string path = argv[i].substr(8);
            if (!path.empty()) out.push_back({path, true});
        }
        return out;
    }
    const auto written = [](std::string path) {
        return path.empty() ? std::vector<ControlPath>{} : std::vector<ControlPath>{{std::move(path), true}};
    };
    std::vector<std::string> pos;
    for (size_t i = 1; i < argv.size(); ++i) {
        const std::string& a = argv[i];
        if (a.size() > 2 && a[0] == '-' && a[1] == '-') continue;
        pos.push_back(a);
    }
    auto at = [&](size_t i) { return i < pos.size() ? pos[i] : std::string(); };
    const std::string& cmd = argv[0];
    if (cmd == "screenshot") return written(at(0));
    if (cmd == "record") return written(at(1));
    if (cmd == "shot") {
        const std::string target = at(0);
        if (!target.empty() && !engine::view::isWindowHandle(target) && !engine::view::isElementHandle(target))
            return written(target);  // shot <path>: the screen
        return written(at(1));
    }
    if (cmd == "pick") {
        std::vector<ControlPath> out;
        for (const std::string& p : pos)
            if (!p.empty()) out.push_back({p, true});
        return out;
    }
    if (cmd == "ask") return written(at(1));
    if (cmd == "inbox") {
        const std::string sub = at(0);
        if (sub == "next" || sub == "result") return written(at(2));
    }
    return {};
}

void installControlCommands(engine::Engine& engine) {
    auto& st = controlState();
    if (!st.eval.ownerEngine || st.eval.ownerEngine == &engine || st.eval.ownerRealm == ev::currentRealm()) {
        clearEvalState("realm reloaded");
        st.eval.ownerEngine = &engine;
        st.eval.ownerRealm = ev::currentRealm();
    }
    engine::ControlServer& s = engine.control();
    s.registerCommand("eval",
                      "<javascript> [--timeout=10000]  run in the page's realm; prints the completion value "
                      "(JSON unless a string); a promise is awaited",
                      [&s](const engine::ControlCallPtr& c) { cmdEval(s, c); });
    s.registerCommand("dom", "[selector=body] [depth=4]  the layout tree under an element: tag, size, position",
                      [&s](const engine::ControlCallPtr& c) { cmdDom(s, c); });
    s.registerCommand("inspect", "<selector> [--verbose]  box model, position, computed styles of the first match",
                      [&s](const engine::ControlCallPtr& c) { cmdInspect(s, c); });
    s.registerCommand("style", "<selector> [property...]  computed style of the first match (JSON)",
                      [&s](const engine::ControlCallPtr& c) { cmdStyle(s, c); });
    s.registerCommand("compartments", "[--json]  live child compartments and slice overrun telemetry",
                      [&s](const engine::ControlCallPtr& c) { cmdCompartments(s, c); });

    installInboxNamespace(engine);
    installCtlNamespace(engine);
    registerVerifyControlCommand(engine);
    registerControlLoopCommands(engine);
    registerProfileControlCommand(engine);
    registerHeapControlCommand(engine);

    // Headless tests: drive the same commands without a socket.
    ev::registerGlobal("controlCommand", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            std::vector<std::string> argv;
            for (const Value& v : a) argv.push_back(ev::toUtf8(v));
            // The harness driving the app (host_access.h): under bro-headless
            // a command writing where the script said, or launching an app,
            // is the developer's act; in a windowed bro it asks the gate.
            for (const ControlPath& p : controlPaths(argv)) requireHarnessPathAccess(engine, p.path, p.write);
            if (!argv.empty() && argv[0] == "launch")
                requireHarnessSpawnAccess(engine, argv.size() > 1 ? argv[1] : std::string());
            if (!argv.empty() && argv[0] == "pick") requireHarnessSpawnAccess(engine, "pick");
            auto& st = controlState();
            const uint64_t id = st.localNext++;
            auto res = std::make_shared<LocalResult>();
            st.local[id] = res;
            engine.control().dispatch(std::move(argv), [res](bool ok, std::string payload) {
                res->ok = ok;
                res->payload = std::move(payload);
                // Last, and released: a screenshot replies from its encode thread.
                res->done.store(true, std::memory_order_release);
            });
            return ev::fromDouble(static_cast<double>(id));
        },
        1, "controlCommand"));
    ev::registerGlobal("controlResult", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::null();
            auto* st = controlStateIfPresent();
            if (!st) return ev::null();
            auto it = st->local.find(static_cast<uint64_t>(ev::toDouble(a[0])));
            if (it == st->local.end() || !it->second->done.load(std::memory_order_acquire)) return ev::null();
            auto res = it->second;
            st->local.erase(it);
            ev::Persistent obj(ev::createObject());
            ev::Persistent okv(ev::fromBool(res->ok));
            obj.set(ev::setProperty(obj.get(), "ok", okv.get()));
            ev::Persistent pv(ev::fromUtf8(res->payload));
            obj.set(ev::setProperty(obj.get(), "payload", pv.get()));
            return obj.get();
        },
        1, "controlResult"));
}

}  // namespace bro::bronze_host
