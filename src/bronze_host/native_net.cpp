// `bro.net` (docs/net-api.js) over GameNetworkingSockets (`net::NetService`).

#include "bronze_host/host_access.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_numeric.h"
#include "bronze_host/host_rooted.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_worker_msg.h"
#include "embed/embed_bind.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"
#include "bronze_host/packs/pack_net_internal.h"
#include "engine/engine.h"
#include "net/net_service.h"
#include "runtime/typed_array.h"
#include "util/log.h"

#include <steam/isteamnetworkingutils.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host {

namespace {

static constexpr uint8_t kWireMagic = 0xB7;
enum WireType : uint8_t {
    kWireRaw   = 0x00,
    kWireClone = 0x01,
};
static constexpr size_t kWireHeaderSize = 2;

// One per JS realm: the main document and each Worker own a NetSubscriber
// of their own (net_service.h: a subscriber is a per-thread handle whose
// callbacks fire on the thread that polls it) and the event listeners
// registered on that thread's `bro.net`.
//
// A trivially-destructible thread_local POINTER, never a thread_local
// object: a NetState with a destructor made the CRT register a dynamic TLS
// destructor for every thread in the process, and short-lived driver threads
// (NVIDIA's GL probes) ran ~Persistent after bronze's own TLS was gone
// (ee8505cf). The state is allocated on first use and released by
// releaseNetState() on the thread that owns it, or leaked with the main
// thread at exit, which is what the process teardown wants.
struct NetState {
    net::NetSubscriber* subscriber = nullptr;
    bool hosting = false;
    std::unordered_map<uint32_t, bool> connections;
    ev::Persistent* onConnect = nullptr;
    ev::Persistent* onDisconnect = nullptr;
    ev::Persistent* onMessage = nullptr;
    std::vector<ev::Persistent*> connectListeners;
    std::vector<ev::Persistent*> disconnectListeners;
    std::vector<ev::Persistent*> messageListeners;
};

static thread_local NetState* t_net = nullptr;

static NetState& netState() {
    if (!t_net) t_net = new NetState();
    return *t_net;
}

void addNetListener(std::vector<ev::Persistent*>& list, Value fn) {
    const uint64_t bits = ev::toBits(fn);
    for (ev::Persistent* p : list) {
        if (p && ev::toBits(p->get()) == bits) return;
    }
    list.push_back(new ev::Persistent(fn));
}

void removeNetListener(std::vector<ev::Persistent*>& list, Value fn) {
    const uint64_t bits = ev::toBits(fn);
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i] && ev::toBits(list[i]->get()) == bits) {
            delete list[i];
            list.erase(list.begin() + static_cast<ptrdiff_t>(i));
            return;
        }
    }
}

void freeListeners(std::vector<ev::Persistent*>& list) {
    for (ev::Persistent* p : list) delete p;
    list.clear();
}

void dispatchNetEvent(ev::Persistent* handler,
                      const std::vector<ev::Persistent*>& listeners,
                      std::span<const Value> args) {
    std::vector<std::unique_ptr<ev::Persistent>> argRoots;
    argRoots.reserve(args.size());
    for (Value a : args) argRoots.push_back(std::make_unique<ev::Persistent>(a));

    auto callCb = [&](Value fnVal) {
        std::vector<Value> argv(argRoots.size());
        for (size_t i = 0; i < argRoots.size(); ++i) argv[i] = argRoots[i]->get();
        ev::CallResult r = ev::call(fnVal, ev::undefined(), argv);
        if (r.thrown) reportBronzeError("bro.net", r.value);
    };

    if (handler && ev::isFunction(handler->get())) {
        ev::Persistent cbP(handler->get());
        callCb(cbP.get());
    }

    std::vector<std::unique_ptr<ev::Persistent>> snap;
    snap.reserve(listeners.size());
    for (ev::Persistent* p : listeners) {
        if (p && ev::isFunction(p->get())) snap.push_back(std::make_unique<ev::Persistent>(p->get()));
    }
    for (const auto& cb : snap) {
        callCb(cb->get());
    }
}

net::NetSubscriber* getNetSubscriber() {
    NetState& st = netState();
    auto* eng = hostEngine();
    net::NetService* svc = eng ? netServiceFor(*eng) : nullptr;
    if (!svc) {
        st.subscriber = nullptr;
        return nullptr;
    }
    if (!st.subscriber) {
        // The callbacks fire from poll() on this same thread, so each reads
        // the state back through netState() rather than capturing it.
        st.subscriber = svc->createSubscriber();
        st.subscriber->onHostResult = [](bool success) {
            netState().hosting = success;
        };
        st.subscriber->onConnect = [](uint32_t conn) {
            NetState& s = netState();
            s.connections[conn] = true;
            ev::Persistent c(ev::fromDouble(static_cast<double>(conn)));
            Value argv[1] = {c.get()};
            dispatchNetEvent(s.onConnect, s.connectListeners, argv);
        };
        st.subscriber->onDisconnect = [](uint32_t conn, int reason) {
            NetState& s = netState();
            s.connections.erase(conn);
            ev::Persistent c(ev::fromDouble(static_cast<double>(conn)));
            ev::Persistent r(ev::fromDouble(static_cast<double>(reason)));
            Value argv[2] = {c.get(), r.get()};
            dispatchNetEvent(s.onDisconnect, s.disconnectListeners, argv);
        };
        st.subscriber->onMessage = [](net::NetworkMessage&& msg) {
            if (msg.data.size() < kWireHeaderSize || msg.data[0] != kWireMagic) {
                LOG_WARN("[net] conn %u: dropping message with invalid wire magic (%zu bytes)",
                         msg.connection, msg.data.size());
                return;
            }
            if (msg.data[1] != kWireRaw && msg.data[1] != kWireClone) {
                LOG_WARN("[net] conn %u: dropping message with unknown wire type 0x%02x (%zu bytes)",
                         msg.connection, msg.data[1], msg.data.size());
                return;
            }
            NetState& s = netState();
            const bool hasListeners =
                (s.onMessage && ev::isFunction(s.onMessage->get())) || !s.messageListeners.empty();
            if (!hasListeners) return;

            Value payloadVal;
            if (msg.data[1] == kWireClone) {
                Message m;
                m.data.assign(msg.data.begin() + kWireHeaderSize, msg.data.end());
                ev::CallResult data = ev::catchThrow([&] { return deserializeMessage(m); });
                if (data.thrown) {
                    LOG_WARN("[net] conn %u: dropping malformed clone message (%zu bytes)",
                             msg.connection, msg.data.size());
                    return;
                }
                payloadVal = data.value;
            } else {
                // Raw payload arrives as an ArrayBuffer so callers distinguish it
                // from cloned JS values (`data instanceof ArrayBuffer`).
                const uint8_t* payload = msg.data.data() + kWireHeaderSize;
                const size_t payloadLen = msg.data.size() - kWireHeaderSize;
                payloadVal = ev::createArrayBuffer(std::span<const uint8_t>(payload, payloadLen));
            }
            ev::Persistent payload(payloadVal);
            ev::Persistent conn(ev::fromDouble(static_cast<double>(msg.connection)));
            ev::Persistent chan(ev::fromDouble(static_cast<double>(msg.channel)));
            Value argv[3] = {conn.get(), payload.get(), chan.get()};
            dispatchNetEvent(s.onMessage, s.messageListeners, argv);
        };
    }
    return st.subscriber;
}

// Extracts raw bytes synchronously before any allocating operation (parseSendOptions).
void extractBytes(Value v, std::vector<uint8_t>& out) {
    out.clear();
    if (ev::isNull(v) || ev::isUndefined(v)) return;
    if (ev::isTypedArray(v)) {
        auto info = ev::typedArrayInfo(v);
        if (info.data && info.byteLength) out.assign(info.data, info.data + info.byteLength);
        return;
    }
    if (ev::isArrayBuffer(v)) {
        auto info = ev::arrayBufferInfo(v);
        if (info.data && info.byteLength) out.assign(info.data, info.data + info.byteLength);
        return;
    }
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        out.assign(s.begin(), s.end());
        return;
    }
    if (ev::isObject(v)) {
        ev::Persistent vp(v);
        Value bufV = ev::getProperty(vp.get(), "buffer");
        if (ev::isArrayBuffer(bufV)) {
            ev::Persistent bp(bufV);
            const double offD = ev::toDouble(ev::getProperty(vp.get(), "byteOffset"));
            const double lenD = ev::toDouble(ev::getProperty(vp.get(), "byteLength"));
            auto info = ev::arrayBufferInfo(bp.get());
            if (info.data && offD >= 0 && lenD >= 0 && offD + lenD <= info.byteLength) {
                const size_t off = static_cast<size_t>(offD);
                const size_t len = static_cast<size_t>(lenD);
                out.assign(info.data + off, info.data + off + len);
            }
            return;
        }
        const auto* hdr = vp.get().asObject<bronze::HeapObjectHeader>();
        if (hdr && hdr->flags == bronze::HeapKind::Array) {
            Value lenV = ev::getProperty(vp.get(), "length");
            const uint32_t len = ev::isNumber(lenV) ? static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV))) : 0;
            out.reserve(len);
            for (uint32_t i = 0; i < len; ++i) {
                const double n = ev::toDouble(ev::getElement(vp.get(), i));
                out.push_back(std::isnan(n) ? 0 : static_cast<uint8_t>(static_cast<int64_t>(n) & 0xFF));
            }
            return;
        }
    }
    const std::string s = ev::toUtf8(v);
    out.assign(s.begin(), s.end());
}

bool parseSendOptions(Value optValIn, net::SendOptions& opts, const char* who) {
    opts = net::SendOptions{};
    if (ev::isUndefined(optValIn) || ev::isNull(optValIn)) return true;
    const Rooted optVal(optValIn);
    auto clampChannel = [](Value v) {
        int ch = satCast<int>(ev::toDouble(v));
        if (ch < 0) ch = 0;
        if (ch >= net::kNetLaneCount) ch = net::kNetLaneCount - 1;
        return ch;
    };
    if (ev::isObject(optVal)) {
        const auto* hdr = optVal.get().asObject<bronze::HeapObjectHeader>();
        if (hdr && hdr->flags == bronze::HeapKind::Array) {
            ev::throwTypeError(std::string(who) + ": transfer lists are not supported over the network");
            return false;
        }
        Value relV = ev::getProperty(optVal, "reliable");
        if (!ev::isUndefined(relV) && !ev::isNull(relV)) opts.reliable = ev::toBool(relV);
        Value chanV = ev::getProperty(optVal, "channel");
        if (!ev::isUndefined(chanV) && !ev::isNull(chanV)) opts.channel = clampChannel(chanV);
        Value noDelayV = ev::getProperty(optVal, "nodelay");
        if (!ev::isUndefined(noDelayV) && !ev::isNull(noDelayV)) opts.nodelay = ev::toBool(noDelayV);
    } else if (ev::isNumber(optVal)) {
        opts.channel = clampChannel(optVal);
    } else if (ev::isBool(optVal)) {
        opts.reliable = ev::toBool(optVal);
    }
    return true;
}

std::vector<uint8_t> frameBytes(std::vector<uint8_t>&& raw) {
    std::vector<uint8_t> framed;
    framed.reserve(kWireHeaderSize + raw.size());
    framed.push_back(kWireMagic);
    framed.push_back(kWireRaw);
    framed.insert(framed.end(), raw.begin(), raw.end());
    return framed;
}

// ---- JS bindings -----------------------------------------------------------

uint32_t toPeerId(Value v) {
    const double d = ev::toDouble(v);
    return std::isfinite(d) ? static_cast<uint32_t>(static_cast<int64_t>(d)) : 0u;
}

bool netInitFn() { return getNetSubscriber() != nullptr; }
bool netIsHostingFn() { return netState().hosting; }

Value netHostFn(Value /*self*/, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.net.host: port is required");
    }
    ev::Persistent cbP(args.size() > 1 ? args[1] : ev::undefined());
    const int32_t port = satCast<int32_t>(ev::toDouble(args[0]));
    auto* sub = getNetSubscriber();
    if (!sub) return ev::fromBool(true);
    requireNetAccess("udp-bind://0.0.0.0:" + std::to_string(port));
    netState().hosting = true;
    sub->host(static_cast<uint16_t>(port));
    if (ev::isFunction(cbP.get())) {
        Value a = ev::fromBool(true);
        ev::call(cbP.get(), ev::undefined(), std::span<const Value>(&a, 1));
    }
    return ev::fromBool(true);
}

void netUnhostFn() {
    auto* sub = getNetSubscriber();
    if (sub) sub->closeHost();
    NetState& st = netState();
    st.hosting = false;
    st.connections.clear();
}

Value netConnectFn(Value /*self*/, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.net.connect: address is required");
    }
    ev::Persistent cbP(args.size() > 2 ? args[2] : ev::undefined());
    std::string addr = ev::toUtf8(args[0]);
    const int32_t port = (args.size() > 1 && !ev::isUndefined(args[1]))
        ? satCast<int32_t>(ev::toDouble(args[1]))
        : 0;
    auto* sub = getNetSubscriber();
    if (!sub) return ev::fromDouble(0.0);
    if (port > 0 && addr.find(':') == std::string::npos) {
        addr += ":" + std::to_string(port);
    }
    requireNetAccess("udp://" + addr);
    sub->connect(addr);
    if (ev::isFunction(cbP.get())) {
        Value a = ev::fromDouble(1.0);
        ev::call(cbP.get(), ev::undefined(), std::span<const Value>(&a, 1));
    }
    return ev::fromDouble(1.0);
}

Value netDisconnectFn(Value /*self*/, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.net.disconnect: peerId is required");
    }
    const uint32_t peerId = toPeerId(args[0]);
    const int32_t reason = (args.size() > 1 && !ev::isUndefined(args[1]))
        ? static_cast<int32_t>(static_cast<int64_t>(ev::toDouble(args[1])))
        : 0;
    if (auto* sub = getNetSubscriber()) sub->disconnect(peerId, reason);
    netState().connections.erase(peerId);
    return ev::undefined();
}

void netDisconnectAllFn() {
    auto* sub = getNetSubscriber();
    NetState& st = netState();
    if (sub) {
        for (const auto& [conn, _] : st.connections) sub->disconnect(conn, 0);
    }
    st.connections.clear();
}

Value netPeersFn() {
    ev::ArrayBuilder arr;
    for (const auto& [conn, _] : netState().connections) {
        arr.push(static_cast<double>(conn));
    }
    return arr.build();
}

Value netSendFn(Value /*self*/, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) ev::throwTypeError("bro.net.send: peerId is required");
    if (args.size() < 2 || ev::isUndefined(args[1])) ev::throwTypeError("bro.net.send: data is required");
    ev::Persistent optsP(args.size() > 2 ? args[2] : ev::undefined());
    const uint32_t peerId = toPeerId(args[0]);
    std::vector<uint8_t> raw;
    extractBytes(args[1], raw);
    auto* sub = getNetSubscriber();
    if (!sub) return ev::undefined();
    net::SendOptions opts;
    if (!parseSendOptions(optsP.get(), opts, "send")) return ev::undefined();
    sub->send(peerId, frameBytes(std::move(raw)), opts);
    return ev::undefined();
}

Value netBroadcastFn(Value /*self*/, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) ev::throwTypeError("bro.net.broadcast: data is required");
    ev::Persistent optsP(args.size() > 1 ? args[1] : ev::undefined());
    std::vector<uint8_t> raw;
    extractBytes(args[0], raw);
    auto* sub = getNetSubscriber();
    if (!sub) return ev::undefined();
    net::SendOptions opts;
    if (!parseSendOptions(optsP.get(), opts, "broadcast")) return ev::undefined();
    sub->broadcast(frameBytes(std::move(raw)), opts);
    return ev::undefined();
}

Value netSendUnframedFn(Value /*self*/, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) ev::throwTypeError("bro.net._sendUnframed: peerId is required");
    if (args.size() < 2 || ev::isUndefined(args[1])) ev::throwTypeError("bro.net._sendUnframed: data is required");
    ev::Persistent optsP(args.size() > 2 ? args[2] : ev::undefined());
    const uint32_t peerId = toPeerId(args[0]);
    std::vector<uint8_t> payload;
    extractBytes(args[1], payload);
    auto* sub = getNetSubscriber();
    if (!sub) return ev::fromBool(false);
    net::SendOptions opts;
    if (!parseSendOptions(optsP.get(), opts, "_sendUnframed")) return ev::fromBool(false);
    return ev::fromBool(sub->send(peerId, std::move(payload), opts));
}

Value netSendCloneFn(Value /*self*/, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.net.sendClone: peerId is required");
    }
    const Rooted val(args.size() > 1 ? args[1] : ev::undefined());
    const Rooted optsVal(args.size() > 2 ? args[2] : ev::undefined());
    const uint32_t peerId = toPeerId(args[0]);
    auto* sub = getNetSubscriber();
    if (!sub) return ev::fromBool(false);
    net::SendOptions opts;
    if (!parseSendOptions(optsVal.get(), opts, "sendClone")) return ev::fromBool(false);
    Message msg;
    if (!serializeMessage(val, {}, msg, CloneTarget::Wire)) return ev::fromBool(false);
    if (!msg.buffers.empty() || !msg.transferredImages.empty()) {
        ev::throwTypeError("sendClone: cannot transfer buffers or images across network");
    }
    std::vector<uint8_t> framed;
    framed.reserve(kWireHeaderSize + msg.data.size());
    framed.push_back(kWireMagic);
    framed.push_back(kWireClone);
    framed.insert(framed.end(), msg.data.begin(), msg.data.end());
    sub->send(peerId, std::move(framed), opts);
    return ev::fromBool(true);
}

Value netBroadcastCloneFn(Value /*self*/, std::span<const Value> args) {
    const Rooted val(args.empty() ? ev::undefined() : args[0]);
    const Rooted optsVal(args.size() > 1 ? args[1] : ev::undefined());
    auto* sub = getNetSubscriber();
    if (!sub) return ev::undefined();
    net::SendOptions opts;
    if (!parseSendOptions(optsVal.get(), opts, "broadcastClone")) return ev::undefined();
    Message msg;
    if (!serializeMessage(val, {}, msg, CloneTarget::Wire)) return ev::undefined();
    if (!msg.buffers.empty() || !msg.transferredImages.empty()) {
        ev::throwTypeError("broadcastClone: cannot transfer buffers or images across network");
    }
    std::vector<uint8_t> framed;
    framed.reserve(kWireHeaderSize + msg.data.size());
    framed.push_back(kWireMagic);
    framed.push_back(kWireClone);
    framed.insert(framed.end(), msg.data.begin(), msg.data.end());
    sub->broadcast(std::move(framed), opts);
    return ev::undefined();
}

Value netGetPeerAddressFn(Value /*self*/, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.net.getPeerAddress: peerId is required");
    }
    const uint32_t peerId = toPeerId(args[0]);
    auto* sockets = SteamNetworkingSockets();
    if (!sockets) return ev::fromUtf8("");
    SteamNetConnectionInfo_t info;
    if (!sockets->GetConnectionInfo(static_cast<HSteamNetConnection>(peerId), &info)) {
        return ev::fromUtf8("");
    }
    char buf[128];
    info.m_addrRemote.ToString(buf, sizeof(buf), true);
    return ev::fromUtf8(buf);
}

Value buildStatsObj(float ping, float loss, float sent, float recv) {
    ev::ObjectBuilder o;
    o.set("ping", ping);
    o.set("packetLoss", loss);
    o.set("bytesSent", sent);
    o.set("bytesRecv", recv);
    return o.build();
}

Value peerStatsValue(uint32_t peerId) {
    auto* sub = getNetSubscriber();
    net::ConnectionStats st;
    if (!sub || !sub->getConnectionStats(peerId, st)) return ev::null();
    return buildStatsObj(st.ping, st.packetLoss, st.bytesPerSecSent, st.bytesPerSecRecv);
}

Value netStatsFn(Value /*self*/, std::span<const Value> args) {
    if (!args.empty() && !ev::isUndefined(args[0])) {
        return peerStatsValue(toPeerId(args[0]));
    }
    auto* sub = getNetSubscriber();
    NetState& st = netState();
    if (!sub || st.connections.empty()) return buildStatsObj(0, 0, 0, 0);
    float totalPing = 0, totalLoss = 0, totalSent = 0, totalRecv = 0;
    int count = 0;
    for (const auto& [conn, _] : st.connections) {
        net::ConnectionStats cs;
        if (sub->getConnectionStats(conn, cs)) {
            totalPing += cs.ping;
            totalLoss += cs.packetLoss;
            totalSent += cs.bytesPerSecSent;
            totalRecv += cs.bytesPerSecRecv;
            ++count;
        }
    }
    return buildStatsObj(count ? totalPing / count : 0.0f,
                         count ? totalLoss / count : 0.0f,
                         totalSent, totalRecv);
}

Value netGetPeerStatsFn(Value /*self*/, std::span<const Value> args) {
    if (args.empty() || ev::isUndefined(args[0])) {
        ev::throwTypeError("bro.net.getPeerStats: peerId is required");
    }
    return peerStatsValue(toPeerId(args[0]));
}

Value netSetPeerSimulatedLossFn(Value /*self*/, std::span<const Value> args) {
    const char* missing = nullptr;
    if (args.empty() || ev::isUndefined(args[0])) missing = "peerId";
    else if (args.size() < 2 || ev::isUndefined(args[1])) missing = "chance";
    else if (args.size() < 3 || ev::isUndefined(args[2])) missing = "latencyMin";
    else if (args.size() < 4 || ev::isUndefined(args[3])) missing = "latencyMax";
    if (missing) {
        ev::throwTypeError(std::string("bro.net.setPeerSimulatedLoss: ") + missing + " is required");
    }
    const uint32_t peerId = toPeerId(args[0]);
    const double chance = ev::toDouble(args[1]);
    const double latencyMin = ev::toDouble(args[2]);
    const double latencyMax = ev::toDouble(args[3]);
    auto* utils = SteamNetworkingUtils();
    if (!utils) return ev::undefined();
    const HSteamNetConnection conn = static_cast<HSteamNetConnection>(peerId);
    const float lossPct = static_cast<float>(chance <= 1.0 && chance > 0.0 ? chance * 100.0 : chance);
    if (!utils->SetConnectionConfigValueFloat(conn, k_ESteamNetworkingConfig_FakePacketLoss_Send, lossPct)) {
        utils->SetGlobalConfigValueFloat(k_ESteamNetworkingConfig_FakePacketLoss_Send, lossPct);
    }
    if (!utils->SetConnectionConfigValueFloat(conn, k_ESteamNetworkingConfig_FakePacketLoss_Recv, lossPct)) {
        utils->SetGlobalConfigValueFloat(k_ESteamNetworkingConfig_FakePacketLoss_Recv, lossPct);
    }
    if (latencyMin > 0.0 || latencyMax > 0.0) {
        const int32_t lagMs = static_cast<int32_t>(latencyMin);
        if (!utils->SetConnectionConfigValueInt32(conn, k_ESteamNetworkingConfig_FakePacketLag_Send, lagMs)) {
            utils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_FakePacketLag_Send, lagMs);
        }
        if (!utils->SetConnectionConfigValueInt32(conn, k_ESteamNetworkingConfig_FakePacketLag_Recv, lagMs)) {
            utils->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_FakePacketLag_Recv, lagMs);
        }
    }
    return ev::undefined();
}

Value onConnectGet() { auto* p = netState().onConnect; return p ? p->get() : ev::null(); }
void onConnectSet(Value v) {
    auto& p = netState().onConnect;
    if (!p) p = new ev::Persistent();
    p->set(v);
}

Value onDisconnectGet() { auto* p = netState().onDisconnect; return p ? p->get() : ev::null(); }
void onDisconnectSet(Value v) {
    auto& p = netState().onDisconnect;
    if (!p) p = new ev::Persistent();
    p->set(v);
}

Value onMessageGet() { auto* p = netState().onMessage; return p ? p->get() : ev::null(); }
void onMessageSet(Value v) {
    auto& p = netState().onMessage;
    if (!p) p = new ev::Persistent();
    p->set(v);
}

Value netAddEventListenerFn(Value /*self*/, std::span<const Value> args) {
    if (args.size() < 2) return ev::undefined();
    ev::Persistent fnP(args[1]);
    const std::string type = ev::toUtf8(args[0]);
    NetState& st = netState();
    if (type == "connect") addNetListener(st.connectListeners, fnP.get());
    else if (type == "disconnect") addNetListener(st.disconnectListeners, fnP.get());
    else if (type == "message") addNetListener(st.messageListeners, fnP.get());
    return ev::undefined();
}

Value netRemoveEventListenerFn(Value /*self*/, std::span<const Value> args) {
    if (args.size() < 2) return ev::undefined();
    ev::Persistent fnP(args[1]);
    const std::string type = ev::toUtf8(args[0]);
    NetState& st = netState();
    if (type == "connect") removeNetListener(st.connectListeners, fnP.get());
    else if (type == "disconnect") removeNetListener(st.disconnectListeners, fnP.get());
    else if (type == "message") removeNetListener(st.messageListeners, fnP.get());
    return ev::undefined();
}

}  // namespace

void pollNetPackImpl() {
    if (!t_net || !t_net->subscriber) return;
    auto* eng = hostEngine();
    if (!eng || !netServiceFor(*eng)) {
        t_net->subscriber = nullptr;
        return;
    }
    t_net->subscriber->poll();
}

void releaseNetStatePackImpl() {
    NetState* st = t_net;
    if (!st) return;
    t_net = nullptr;
    auto* eng = hostEngine();
    if (st->subscriber && eng) {
        if (auto* svc = netServiceFor(*eng)) svc->destroySubscriber(st->subscriber);
    }
    delete st->onConnect;
    delete st->onDisconnect;
    delete st->onMessage;
    freeListeners(st->connectListeners);
    freeListeners(st->disconnectListeners);
    freeListeners(st->messageListeners);
    delete st;
}

void installNetApi(Value broRoot) {
    ev::Persistent root(broRoot);
    Value netObj = ev::getProperty(root.get(), "net");
    if (!ev::isObject(netObj)) return;
    ev::Persistent netP(netObj);

    ev::bindNamespace(netP.get(), "bro.net")
        .fn<&netInitFn>("init")
        .rawFn("host", 2, &netHostFn)
        .fn<&netUnhostFn>("unhost")
        .fn<&netUnhostFn>("close")
        .fn<&netUnhostFn>("closeHost")
        .fn<&netIsHostingFn>("isHosting")
        .rawFn("connect", 3, &netConnectFn)
        .rawFn("disconnect", 2, &netDisconnectFn)
        .fn<&netDisconnectAllFn>("disconnectAll")
        .fn<&netPeersFn>("connections")
        .fn<&netPeersFn>("peers")
        .rawFn("send", 3, &netSendFn)
        .rawFn("broadcast", 2, &netBroadcastFn)
        .rawFn("_sendUnframed", 3, &netSendUnframedFn)
        .rawFn("sendClone", 3, &netSendCloneFn)
        .rawFn("broadcastClone", 2, &netBroadcastCloneFn)
        .rawFn("getPeerAddress", 1, &netGetPeerAddressFn)
        .rawFn("stats", 1, &netStatsFn)
        .rawFn("getPeerStats", 1, &netGetPeerStatsFn)
        .rawFn("setPeerSimulatedLoss", 4, &netSetPeerSimulatedLossFn)
        .prop<&onConnectGet, &onConnectSet>("onConnect")
        .prop<&onConnectGet, &onConnectSet>("onconnect")
        .prop<&onDisconnectGet, &onDisconnectSet>("onDisconnect")
        .prop<&onDisconnectGet, &onDisconnectSet>("ondisconnect")
        .prop<&onMessageGet, &onMessageSet>("onMessage")
        .prop<&onMessageGet, &onMessageSet>("onmessage")
        .rawFn("addEventListener", 2, &netAddEventListenerFn)
        .rawFn("removeEventListener", 2, &netRemoveEventListenerFn);

    auto syncG = ev::globalValue("__bro_net_sync");
    if (syncG.found && ev::isFunction(syncG.value)) {
        ev::Persistent fnP(syncG.value);
        Value arg = netP.get();
        ev::CallResult r = ev::call(fnP.get(), ev::undefined(), std::span<const Value>(&arg, 1));
        if (r.thrown) ev::throwValue(r.value);
        ev::Persistent syncVal(r.value);
        ev::setProperty(netP.get(), "sync", syncVal.get());
    }
}

}  // namespace bro::bronze_host
