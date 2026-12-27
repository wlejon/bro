// bro.ctl (docs/ctl-api.js): first-class permission-gated agent-control IPC
// for both windowed bro (helm / desktop agents) and bro-headless.
// Supports persistent pipelined brolink sockets (connect / batchSync),
// structured @view --json, causal actor attribution (--actor / --exclude-actor),
// and non-blocking long-poll watches (watch / call).

#include "bronze_host/host_control.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_runtime.h"

#include "engine/app_permissions.h"
#include "engine/control.h"
#include "engine/engine.h"
#include "platform/control_protocol.h"
#include "util/log.h"
#include "util/main_loop_wake.h"

#include <brolink/paths.h>
#include <brolink/stream.h>
#include <brolink/wire.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace ctlproto = platform::control;

struct CtlClient {
    std::string address;
    std::unique_ptr<brolink::Stream> stream;
    brolink::wire::MessageSplitter split{ctlproto::kMaxMessage};
    uint64_t nextId = 1;
};

HostClass g_ctlClientClass;

CtlClient* unwrapCtl(Value v) {
    if (!ev::isObject(v)) return nullptr;
    return static_cast<CtlClient*>(g_ctlClientClass.unwrap(v));
}

uint32_t arrLen(Value arr) {
    const double d = ev::toDouble(ev::getProperty(arr, "length"));
    if (!std::isfinite(d) || d <= 0.0) return 0;
    return static_cast<uint32_t>(std::min(d, 65536.0));
}

std::vector<std::string> toArgv(Value v) {
    ev::Persistent arr(v);
    const uint32_t n = arrLen(arr.get());
    std::vector<std::string> out;
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) out.push_back(ev::toUtf8(ev::getElement(arr.get(), i)));
    return out;
}

bool isFullEndpointPath(const std::string& ep) {
    return ep.find('/') != std::string::npos || ep.find('\\') != std::string::npos;
}

// The address of `endpoint`, or empty for this process. An endpoint that is
// named and has no address (a bad name, or a socket path longer than the
// system allows) is not this process: `why` then says what is wrong with it.
std::string resolveCtlAddress(engine::Engine& engine, const std::string& endpoint, std::string* why = nullptr) {
    if (endpoint == "self") return {};
    if (!endpoint.empty() && isFullEndpointPath(endpoint)) return endpoint;
    const std::string name = endpoint.empty() ? std::string("display") : endpoint;
    std::string err;
    const std::string addr = brolink::local_address(ctlproto::kApp, name, &err);
    if (!endpoint.empty() && addr.empty() && why) *why = err.empty() ? "no address for '" + name + "'" : err;
    if (endpoint.empty()) {
        if (engine.displayMode() == engine::DisplayMode::Headless) return {};
        if (!engine::controlDisplayServes()) return {};
        if (engine.control().running() && engine.control().socketPath() == addr) return {};
    }
    return addr;
}

void requireCtlAccess(std::string_view target) {
    // Connecting to another bro process's control socket allows `eval` in that
    // process (including the desktop shell), so it requires Spawn — never Net,
    // and never bypassed just because this process is headless.
    requireSpawnAccess("control endpoint " + std::string(target));
}

bool sendCtlReq(CtlClient& c, const std::vector<std::string>& argv) {
    if (!c.stream) return false;
    const uint64_t id = c.nextId++;
    return c.stream->write(ctlproto::encodeRequest(id, argv, 0));
}

bool recvCtlReply(CtlClient& c, bool& ok, std::string& out, std::string& err) {
    if (!c.stream) {
        err = "closed";
        return false;
    }
    brolink::wire::MessageSplitter::Message m;
    char buf[65536];
    for (;;) {
        if (c.split.next(m)) {
            uint64_t rid = 0;
            std::string payload, file;
            if (m.type != ctlproto::kReply || !ctlproto::decodeReply(m.payload, rid, ok, payload, file)) {
                err = "malformed reply";
                return false;
            }
            out = std::move(payload);
            return true;
        }
        const size_t n = c.stream->read(buf, sizeof buf);
        if (n == 0) {
            c.stream.reset();
            err = "control socket closed";
            return false;
        }
        c.split.feed(buf, n);
    }
}

void decorateCtlClient(ObjectBuilder& b) {
    b.accessor("endpoint", [](Value self, std::span<const Value>) {
        auto* c = unwrapCtl(self);
        return ev::fromUtf8(c ? c->address : std::string());
    });
    b.accessor("closed", [](Value self, std::span<const Value>) {
        auto* c = unwrapCtl(self);
        return ev::fromBool(!c || !c->stream);
    });
    b.def("callSync", 1, [](Value self, std::span<const Value> a) -> Value {
        auto* c = unwrapCtl(self);
        if (!c || !c->stream) return ev::throwError("CtlClient.callSync: closed");
        std::vector<std::string> argv;
        if (a.size() == 1 && ev::isObject(a[0]) && arrLen(a[0]) > 0) argv = toArgv(a[0]);
        else for (const Value& v : a) argv.push_back(ev::toUtf8(v));
        if (argv.empty()) return ev::throwTypeError("CtlClient.callSync: argv required");
        if (!sendCtlReq(*c, argv)) {
            c->stream.reset();
            return ev::throwError("CtlClient.callSync: write failed");
        }
        bool ok = false;
        std::string payload, err;
        if (!recvCtlReply(*c, ok, payload, err)) return ev::throwError("CtlClient.callSync: " + err);
        if (!ok) return ev::throwError("bro.ctl: " + payload);
        return ev::fromUtf8(payload);
    });
    b.def("close", 0, [](Value self, std::span<const Value>) -> Value {
        if (auto* c = unwrapCtl(self)) c->stream.reset();
        return ev::undefined();
    });
}

// Async call completion queue for bro.ctl.call() / bro.ctl.watch().
struct AsyncDone {
    uint64_t id = 0;
    bool ok = false;
    std::string payload;
};
struct AsyncCb {
    ev::Realm* realm = nullptr;
    ev::Persistent* fn = nullptr;
};
struct CtlAsyncQueue {
    std::mutex mu;
    std::vector<AsyncDone> done;
    std::atomic<bool> engineAlive{false};
};

struct HostControlCtlState {
    std::shared_ptr<CtlAsyncQueue> queue = std::make_shared<CtlAsyncQueue>();
    std::map<uint64_t, AsyncCb> ctlCb;
    uint64_t ctlNextId = 1;
    std::unique_ptr<ev::Persistent> ctlNs;
    engine::Engine* ctlOwnerEngine = nullptr;
    ev::Realm* ctlOwnerRealm = nullptr;
    engine::Engine* pumpEng = nullptr;
};

HostControlCtlState& ctlState() {
    return hostContext().slot<HostControlCtlState>(HostSlot::ControlCtl);
}

HostControlCtlState* ctlStateIfPresent() {
    return hostContext().slotIfPresent<HostControlCtlState>(HostSlot::ControlCtl);
}

void clearCtlState() {
    auto* st = ctlStateIfPresent();
    if (!st) return;
    for (auto& [id, cb] : st->ctlCb) delete cb.fn;
    st->ctlCb.clear();
    st->ctlNs.reset();
    st->ctlOwnerEngine = nullptr;
    st->ctlOwnerRealm = nullptr;
}

void finishCtlAsync(const std::shared_ptr<CtlAsyncQueue>& q, uint64_t id, bool ok, std::string payload) {
    if (!q->engineAlive.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> lk(q->mu);
        if (!q->engineAlive.load(std::memory_order_relaxed)) return;
        q->done.push_back({id, ok, std::move(payload)});
    }
    util::wakeMainLoop();
}

void pumpCtlAsync() {
    auto* st = ctlStateIfPresent();
    if (!st) return;
    CtlAsyncQueue& q = *st->queue;
    std::vector<AsyncDone> done;
    {
        std::lock_guard<std::mutex> lk(q.mu);
        if (q.done.empty()) return;
        done.swap(q.done);
    }
    for (AsyncDone& d : done) {
        auto it = st->ctlCb.find(d.id);
        if (it == st->ctlCb.end()) continue;
        AsyncCb cb = it->second;
        st->ctlCb.erase(it);
        if (!cb.fn) continue;
        ev::RealmScope scope(cb.realm);
        ev::Persistent okv(ev::fromBool(d.ok));
        ev::Persistent pv(ev::fromUtf8(d.payload));
        Value args[2] = {okv.get(), pv.get()};
        auto r = ev::call(cb.fn->get(), ev::undefined(), std::span<const Value>(args, 2));
        if (r.thrown) LOG_WARN("bro.ctl: callback threw: %s", ev::toUtf8(r.value).c_str());
        delete cb.fn;
    }
}

void sendCtlAsync(std::shared_ptr<CtlAsyncQueue> q, uint64_t id, std::string address,
                  std::vector<std::string> argv) {
    std::thread([q = std::move(q), id, address = std::move(address), argv = std::move(argv)] {
        std::string err;
        auto stream = brolink::connect_local(address, &err);
        if (!stream) return finishCtlAsync(q, id, false, "cannot reach control endpoint " + address + ": " + err);
        if (!stream->write(ctlproto::encodeRequest(1, argv, 0)))
            return finishCtlAsync(q, id, false, "control write failed");
        brolink::wire::MessageSplitter split(ctlproto::kMaxMessage);
        brolink::wire::MessageSplitter::Message m;
        char buf[65536];
        for (;;) {
            if (split.next(m)) {
                uint64_t rid = 0;
                bool ok = false;
                std::string payload, file;
                if (m.type != ctlproto::kReply || !ctlproto::decodeReply(m.payload, rid, ok, payload, file))
                    return finishCtlAsync(q, id, false, "malformed control reply");
                return finishCtlAsync(q, id, ok, std::move(payload));
            }
            const size_t n = stream->read(buf, sizeof buf);
            if (n == 0) return finishCtlAsync(q, id, false, "control connection closed");
            split.feed(buf, n);
        }
    }).detach();
}

Value nativeBatchSync(std::span<const Value> a) {
    if (a.size() < 2 || !ev::isObject(a[0]) || !ev::isObject(a[1]))
        return ev::throwTypeError("bro.ctl.batchSync(clients, argvs)");
    ev::Persistent clientsArr(a[0]);
    ev::Persistent argvsArr(a[1]);
    const uint32_t n = std::min(arrLen(clientsArr.get()), arrLen(argvsArr.get()));
    std::vector<CtlClient*> ptrs(n, nullptr);
    std::vector<bool> sent(n, false);
    for (uint32_t i = 0; i < n; ++i) {
        ptrs[i] = unwrapCtl(ev::getElement(clientsArr.get(), i));
        const auto argv = toArgv(ev::getElement(argvsArr.get(), i));
        if (ptrs[i] && ptrs[i]->stream && !argv.empty()) {
            if (sendCtlReq(*ptrs[i], argv)) sent[i] = true;
            else ptrs[i]->stream.reset();
        }
    }
    ev::Persistent out(ev::makeArray(n));
    for (uint32_t i = 0; i < n; ++i) {
        bool ok = false;
        std::string payload, err;
        if (!ptrs[i] || !ptrs[i]->stream) payload = "bro.ctl: closed";
        else if (!sent[i]) payload = "bro.ctl: empty argv";
        else if (!recvCtlReply(*ptrs[i], ok, payload, err)) payload = "bro.ctl: " + err;
        else if (!ok) payload = "bro.ctl: " + payload;
        ev::Persistent s(ev::fromUtf8(payload));
        out.set(ev::setElement(out.get(), i, s.get()));
    }
    return out.get();
}

constexpr const char* kCtlJsSource = R"JS((function (native) {
  'use strict';
  function pause(ms) { return new Promise(function (res) { setTimeout(res, ms); }); }
  var ns = {
    available: true,
    list: function () { return native.list(); },
    resolve: function (nameOrPath) { return native.resolve(String(nameOrPath || '')); },
    connect: function (nameOrPath) { return native.connect(String(nameOrPath || '')); },
    batchSync: function (clients, argvs) { return native.batchSync(clients, argvs); },
    call: function (argv, opts) {
      opts = opts || {};
      var ep = opts.endpoint !== undefined ? String(opts.endpoint) : '';
      return new Promise(function (resolve, reject) {
        native.callAsync(argv, ep, function (ok, payload) {
          if (ok) resolve(payload);
          else reject(new Error(payload));
        });
      });
    },
    watch: function (fn, opts) {
      opts = opts || {};
      var stopped = false;
      var ep = opts.endpoint !== undefined ? String(opts.endpoint) : '';
      var waitSec = opts.wait !== undefined ? Number(opts.wait) : 5;
      var useJson = opts.json !== false;
      var excl = opts.excludeActor ? String(opts.excludeActor) : '';
      var since = opts.since ? String(opts.since) : '';
      (async function () {
        if (!since) {
          try {
            var initArgs = ['view'];
            if (useJson) initArgs.push('--json');
            var initRaw = await ns.call(initArgs, { endpoint: ep });
            if (useJson) {
              var initObj = JSON.parse(initRaw);
              since = initObj.rev || '';
            } else {
              var m = /^@view\s+(r\d+)/.exec(initRaw);
              since = m ? m[1] : '';
            }
          } catch (e) { since = ''; }
        }
        while (!stopped) {
          try {
            var argv = ['view'];
            if (since) argv.push('--since=' + since);
            if (waitSec > 0) argv.push('--wait=' + waitSec);
            if (useJson) argv.push('--json');
            if (excl) argv.push('--exclude-actor=' + excl);
            var raw = await ns.call(argv, { endpoint: ep });
            if (stopped) break;
            if (useJson) {
              var obj = JSON.parse(raw);
              if (obj.rev) since = obj.rev;
              if (!obj.unchanged) {
                try { fn(obj); } catch (e) { console.error('bro.ctl.watch: ' + e); }
              }
            } else {
              var hm = /^@view\s+(r\d+)(?:\s+(.*))?/.exec(raw);
              if (hm) since = hm[1];
              if (!hm || (hm[2] || '').trim() !== '=') {
                try { fn(raw); } catch (e) { console.error('bro.ctl.watch: ' + e); }
              }
            }
          } catch (e) {
            if (!stopped) await pause(250);
          }
        }
      })();
      return { stop: function () { stopped = true; } };
    },
  };
  return ns;
}))JS";

}  // namespace

void installCtlNamespace(engine::Engine& engine) {
    g_ctlClientClass.install("CtlClient", 0, nullptr, decorateCtlClient);

    static bool realmHook = false;
    if (!realmHook) {
        realmHook = true;
        ev::addRealmDestroyHook([](ev::Realm* r) {
            if (!onPageRealmThread()) return;  // bro.ctl and its callbacks are the page's
            auto* st = ctlStateIfPresent();
            if (!st) return;
            if (st->ctlOwnerRealm == r) clearCtlState();
            for (auto it = st->ctlCb.begin(); it != st->ctlCb.end();) {
                if (it->second.realm == r) {
                    delete it->second.fn;
                    it = st->ctlCb.erase(it);
                } else {
                    ++it;
                }
            }
        });
    }
    auto& st = ctlState();
    if (!st.ctlOwnerEngine || st.ctlOwnerEngine == &engine || st.ctlOwnerRealm == ev::currentRealm()) {
        clearCtlState();
        st.ctlOwnerEngine = &engine;
        st.ctlOwnerRealm = ev::currentRealm();
    }
    st.queue->engineAlive.store(true, std::memory_order_release);
    if (st.pumpEng != &engine) {
        st.pumpEng = &engine;
        engine.addFramePump(pumpCtlAsync);
        engine.addShutdownHook([&engine] {
            auto* cur = ctlStateIfPresent();
            if (!cur) return;
            if (cur->pumpEng == &engine) {
                cur->pumpEng = nullptr;
                CtlAsyncQueue& q = *cur->queue;
                std::lock_guard<std::mutex> lk(q.mu);
                q.engineAlive.store(false, std::memory_order_release);
                q.done.clear();
            }
            if (cur->ctlOwnerEngine == &engine) clearCtlState();
        });
    }

    ev::GlobalValue broG = ev::globalValue("bro");
    if (!broG.found || !ev::isObject(broG.value)) return;
    ev::Persistent bro(broG.value);
    ev::Persistent getter(ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            auto& cur = ctlState();
            if (cur.ctlNs && cur.ctlOwnerEngine == &engine && cur.ctlOwnerRealm == ev::currentRealm())
                return cur.ctlNs->get();
            auto res = evalScriptJitResult(engine, kCtlJsSource, "<bro.ctl>", nullptr, false, ScriptGoal::Module);
            if (res.thrown || !ev::isFunction(res.value)) {
                LOG_ERROR("bro.ctl: could not compile namespace");
                return ev::undefined();
            }
            ev::Persistent factory(res.value);
            ObjectBuilder nat;
            nat.def("list", 0, [](Value, std::span<const Value>) -> Value {
                requireCtlAccess(ctlproto::kApp);
                const auto names = brolink::list_local(ctlproto::kApp);
                ev::Persistent out(ev::makeArray(static_cast<uint32_t>(names.size())));
                for (uint32_t i = 0; i < names.size(); ++i) {
                    ev::Persistent s(ev::fromUtf8(names[i]));
                    out.set(ev::setElement(out.get(), i, s.get()));
                }
                return out.get();
            });
            nat.def("resolve", 1, [&engine](Value, std::span<const Value> a) -> Value {
                const std::string ep = (!a.empty() && ev::isString(a[0])) ? ev::toUtf8(a[0]) : std::string();
                return ev::fromUtf8(resolveCtlAddress(engine, ep));
            });
            nat.def("connect", 1, [&engine](Value, std::span<const Value> a) -> Value {
                if (a.empty() || !ev::isString(a[0])) return ev::throwTypeError("bro.ctl.connect(endpointOrPath)");
                const std::string ep = ev::toUtf8(a[0]);
                std::string why;
                const std::string addr = resolveCtlAddress(engine, ep, &why);
                if (!addr.empty() || !why.empty()) requireCtlAccess(addr.empty() ? ep : addr);
                if (addr.empty()) return ev::null();
                std::string err;
                auto stream = brolink::connect_local(addr, &err);
                if (!stream) return ev::null();
                auto c = std::make_unique<CtlClient>();
                c->address = addr;
                c->stream = std::move(stream);
                return g_ctlClientClass.createInstance(std::move(c));
            });
            nat.def("batchSync", 2, [](Value, std::span<const Value> a) -> Value { return nativeBatchSync(a); });
            nat.def("callAsync", 3, [&engine](Value, std::span<const Value> a) -> Value {
                if (a.size() < 3 || !ev::isObject(a[0]) || !ev::isFunction(a[2]))
                    return ev::throwTypeError("bro.ctl.call(argv, opts)");
                auto argv = toArgv(a[0]);
                const std::string ep = ev::isString(a[1]) ? ev::toUtf8(a[1]) : std::string();
                std::string why;
                const std::string addr = resolveCtlAddress(engine, ep, &why);
                if (!why.empty()) {
                    requireCtlAccess(ep);
                    return ev::throwError("bro.ctl: cannot reach '" + ep + "': " + why);
                }
                if (!addr.empty()) {
                    requireCtlAccess(addr);
                } else {
                    for (const ControlPath& p : controlPaths(argv)) requirePathAccess(p.path, p.write);
                    if (!argv.empty() && argv[0] == "launch")
                        requireSpawnAccess(argv.size() > 1 ? argv[1] : std::string());
                    if (!argv.empty() && argv[0] == "pick") requireSpawnAccess("pick");
                }
                auto& curCtl = ctlState();
                const uint64_t id = curCtl.ctlNextId++;
                curCtl.ctlCb[id] = AsyncCb{ev::currentRealm(), new ev::Persistent(a[2])};
                if (addr.empty()) {
                    auto q = curCtl.queue;
                    engine.control().dispatch(
                        std::move(argv),
                        [q, id](bool ok, std::string payload) { finishCtlAsync(q, id, ok, std::move(payload)); },
                        engine::ControlServer::inProcess());
                } else {
                    sendCtlAsync(curCtl.queue, id, addr, std::move(argv));
                }
                return ev::fromDouble(static_cast<double>(id));
            });
            Value args[1] = {nat.get()};
            auto ns = ev::call(factory.get(), ev::undefined(), std::span<const Value>(args, 1));
            if (ns.thrown) {
                LOG_ERROR("bro.ctl: %s", ev::toUtf8(ns.value).c_str());
                return ev::undefined();
            }
            if (!cur.ctlOwnerEngine || (cur.ctlOwnerEngine == &engine && cur.ctlOwnerRealm == ev::currentRealm())) {
                cur.ctlNs = std::make_unique<ev::Persistent>(ns.value);
                cur.ctlOwnerEngine = &engine;
                cur.ctlOwnerRealm = ev::currentRealm();
            }
            return ns.value;
        },
        0, "get ctl"));
    ev::defineAccessor(bro.get(), "ctl", getter.get(), ev::undefined());
}

}  // namespace bro::bronze_host
