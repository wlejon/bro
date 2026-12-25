#include "bronze_host/host_message_ports.h"

#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_worker_msg.h"
#include "embed/embed_clone.h"
#include "util/log.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::bronze_host {

struct PortChannel {
    struct Side {
        std::deque<std::shared_ptr<Message>> arrived;  // not taken by the side's bridge yet
        RealmLink link;
        uint64_t bridge = 0;  // 0 until received
        bool closed = false;
    };
    std::mutex mu;
    Side sides[2];
};

namespace {

struct Bridge {
    ev::Persistent port;
    std::shared_ptr<PortChannel> channel;
    int side = 0;
    uint64_t compartment = 0;
};

std::atomic<uint64_t> g_nextBridge{1};

// Emptied by closeRealmPorts while the realm stands; see hookTable in
// host_realm_link.cpp for why the table itself is never freed.
std::unordered_map<uint64_t, std::unique_ptr<Bridge>>& bridges() {
    thread_local auto* all = new std::unordered_map<uint64_t, std::unique_ptr<Bridge>>();
    return *all;
}

void deliverArrived(uint64_t id);

void closeChannelSide(const std::shared_ptr<PortChannel>& channel, int side) {
    RealmLink other;
    uint64_t otherBridge = 0;
    std::deque<std::shared_ptr<Message>> dropped;
    {
        std::lock_guard<std::mutex> lock(channel->mu);
        PortChannel::Side& mine = channel->sides[side];
        if (mine.closed) return;
        mine.closed = true;
        dropped.swap(mine.arrived);
        mine.link = {};
        mine.bridge = 0;
        PortChannel::Side& far = channel->sides[1 - side];
        if (!far.closed && far.bridge) {
            other = far.link;
            otherBridge = far.bridge;
        }
    }
    if (!otherBridge) return;
    // What was sent before the close is still delivered, then the bridge goes.
    postToRealm(other, [otherBridge] {
        deliverArrived(otherBridge);
        bridges().erase(otherBridge);
    });
}

void sendAcross(const std::shared_ptr<PortChannel>& channel, int from, std::shared_ptr<Message> msg) {
    RealmLink link;
    uint64_t bridge = 0;
    {
        std::lock_guard<std::mutex> lock(channel->mu);
        PortChannel::Side& far = channel->sides[1 - from];
        if (far.closed) return;
        far.arrived.push_back(std::move(msg));
        bridge = far.bridge;
        if (bridge) link = far.link;
    }
    if (bridge) postToRealm(link, [bridge] { deliverArrived(bridge); });
}

// A message its program's port posted, on its way out.
void forward(uint64_t id, Value event) {
    const auto it = bridges().find(id);
    if (it == bridges().end() || !ev::isObject(event)) return;
    const std::shared_ptr<PortChannel> channel = it->second->channel;
    const int side = it->second->side;
    const ev::Persistent evt(event);
    const ev::Persistent data(ev::getProperty(evt.get(), "data"));
    const ev::Persistent ports(ev::getProperty(evt.get(), "ports"));
    auto msg = std::make_shared<Message>();
    const ev::CallResult r = ev::catchThrow([&]() -> Value {
        const Value args[1] = {ports.get()};
        const std::vector<ev::Persistent> transfers = collectTransferList(std::span<const Value>(args, 1), 0);
        const std::vector<Value> values = currentValues(transfers);
        return ev::fromBool(serializeMessage(data.get(), values, *msg));
    });
    if (r.thrown) {
        LOG_ERROR("[bronze:MessagePort] a message cannot leave its thread: %s", thrownValueText(r.value).c_str());
        return;
    }
    if (ev::toBool(r.value)) sendAcross(channel, side, std::move(msg));
}

void deliverOne(const ev::Persistent& port, const Message& msg) {
    const ev::CallResult r = ev::catchThrow([&]() -> Value {
        std::vector<ev::Persistent> ports;
        const ev::Persistent data(deserializeMessage(msg, 0, &ports));
        const ev::Persistent list(hostArrayOf(ports.size(), [&](size_t i) -> Value { return ports[i].get(); }));
        const Value post = ev::getProperty(port.get(), "postMessage");
        const Value args[2] = {data.get(), list.get()};
        const ev::CallResult sent = ev::call(post, port.get(), std::span<const Value>(args, 2));
        return sent.thrown ? ev::throwValue(sent.value) : ev::undefined();
    });
    if (r.thrown) {
        LOG_ERROR("[bronze:MessagePort] dropping a message that does not deserialize: %s",
                  thrownValueText(r.value).c_str());
    }
}

void deliverArrived(uint64_t id) {
    for (;;) {
        const auto it = bridges().find(id);
        if (it == bridges().end()) return;
        const std::shared_ptr<PortChannel> channel = it->second->channel;
        const ev::Persistent port(it->second->port.get());
        std::shared_ptr<Message> msg;
        {
            std::lock_guard<std::mutex> lock(channel->mu);
            PortChannel::Side& side = channel->sides[it->second->side];
            if (side.arrived.empty()) return;
            msg = std::move(side.arrived.front());
            side.arrived.pop_front();
        }
        deliverOne(port, *msg);
    }
}

// Makes `port` this side's bridge.
void bridge(std::shared_ptr<PortChannel> channel, int side, Value port) {
    const uint64_t id = g_nextBridge.fetch_add(1, std::memory_order_relaxed);
    const RealmLink link = currentRealmLink();
    auto b = std::make_unique<Bridge>();
    b->port.set(port);
    b->channel = channel;
    b->side = side;
    b->compartment = link.compartment;
    const ev::Persistent held(port);
    bridges()[id] = std::move(b);
    bool waiting = false;
    bool farClosed = false;
    {
        std::lock_guard<std::mutex> lock(channel->mu);
        PortChannel::Side& mine = channel->sides[side];
        mine.link = link;
        mine.bridge = id;
        waiting = !mine.arrived.empty();
        farClosed = channel->sides[1 - side].closed;
    }
    const ev::Persistent handler(ev::makeFunction(
        [id](Value, std::span<const Value> a) -> Value {
            forward(id, argAt(a, 0));
            return ev::undefined();
        },
        1));
    // Started, the port gives out what it already holds. (setProperty would
    // define an own `onmessage` and not reach the port's.)
    const ev::Persistent type(ev::fromUtf8("message"));
    const Value listen[2] = {type.get(), handler.get()};
    ev::call(ev::getProperty(held.get(), "addEventListener"), held.get(), std::span<const Value>(listen, 2));
    ev::call(ev::getProperty(held.get(), "start"), held.get(), {});
    if (waiting || farClosed) {
        postToRealm(link, [id, farClosed] {
            deliverArrived(id);
            if (farClosed) bridges().erase(id);
        });
    }
}

}  // namespace

PortEnd& PortEnd::operator=(PortEnd&& o) noexcept {
    if (this != &o) {
        if (channel_) closeChannelSide(channel_, side_);
        channel_ = std::move(o.channel_);
        side_ = o.side_;
    }
    return *this;
}

PortEnd::~PortEnd() {
    if (channel_) closeChannelSide(channel_, side_);
}

bool isMessagePort(Value v) { return ev::isObject(v) && ev::clone::isMessagePort(v); }
bool isDetachedPort(Value v) { return ev::clone::isDetachedMessagePort(v); }

PortEnd sendPort(Value port) {
    auto channel = std::make_shared<PortChannel>();
    bridge(channel, 0, ev::clone::takeMessagePort(port));
    return PortEnd(std::move(channel), 1);
}

Value receivePort(PortEnd end) {
    const std::shared_ptr<PortChannel> channel = std::move(end.channel_);
    end.channel_.reset();
    if (!channel) return ev::throwTypeError("postMessage: a MessagePort was already received");
    // MessageChannel is bronze's builtin, which is a property of the global
    // object and no host global.
    const ev::Persistent global(ev::globalValue("globalThis").value);
    const ev::CallResult made = ev::construct(ev::getProperty(global.get(), "MessageChannel"), {});
    if (made.thrown) return ev::throwValue(made.value);
    const ev::Persistent pair(made.value);
    const ev::Persistent given(ev::getProperty(pair.get(), "port2"));
    bridge(channel, end.side_, ev::getProperty(pair.get(), "port1"));
    return given.get();
}

void closeRealmPorts(uint64_t compartment) {
    std::vector<std::unique_ptr<Bridge>> ending;
    auto& all = bridges();
    for (auto it = all.begin(); it != all.end();) {
        if (it->second->compartment == compartment) {
            ending.push_back(std::move(it->second));
            it = all.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& b : ending) closeChannelSide(b->channel, b->side);
}

}  // namespace bro::bronze_host
