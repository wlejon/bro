// The open BroadcastChannels of the process (host_broadcast_channel.h), under
// one lock. A message is serialized where it is posted, once for each channel
// that hears it (reading one takes its buffers), and deserialized in the realm
// of that channel, as a task of its own.

#include "bronze_host/host_broadcast_channel.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_worker_msg.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

extern "C" void bro_broadcast_channel_main();

namespace bro::bronze_host {

namespace {

constexpr const char* kHook = "broadcast";

struct Channel {
    uint64_t id = 0;
    std::string origin, name;
    RealmLink link;
};

std::mutex g_mu;
std::vector<Channel> g_channels;  // in the order they were made, which they hear in
uint64_t g_nextId = 1;

// (name) -> the channel's number
Value openChannel(Value, std::span<const Value> a) {
    Channel c;
    c.name = ev::toUtf8(argAt(a, 0));
    c.origin = currentWebOrigin().key();
    c.link = currentRealmLink();
    std::lock_guard<std::mutex> lock(g_mu);
    c.id = g_nextId++;
    const uint64_t id = c.id;
    g_channels.push_back(std::move(c));
    return ev::fromDouble(static_cast<double>(id));
}

Value closeChannel(Value, std::span<const Value> a) {
    const uint64_t id = u64At(a, 0);
    std::lock_guard<std::mutex> lock(g_mu);
    std::erase_if(g_channels, [id](const Channel& c) { return c.id == id; });
    return ev::undefined();
}

// In the hearing realm: the hook gets (id, value, origin, whether it was read).
void deliver(uint64_t id, const Message& msg, const std::string& origin) {
    const ev::CallResult read = ev::catchThrow([&] { return deserializeMessage(msg); });
    const ev::Persistent data(read.thrown ? ev::null() : read.value);
    const ev::Persistent from(ev::fromUtf8(origin));
    const Value args[4] = {ev::fromDouble(static_cast<double>(id)), data.get(), from.get(),
                           ev::fromBool(!read.thrown)};
    callRealmHook(kHook, args);
}

// (id, value, the poster's origin). Throws a DataCloneError for what cannot be
// cloned, whether anyone listens or not.
Value post(Value, std::span<const Value> a) {
    const uint64_t id = u64At(a, 0);
    const ev::Persistent value(argAt(a, 1));
    const std::string origin = ev::toUtf8(argAt(a, 2));
    std::vector<std::pair<uint64_t, RealmLink>> hearers;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        const Channel* from = nullptr;
        for (const Channel& c : g_channels)
            if (c.id == id) from = &c;
        if (!from) return ev::undefined();
        for (const Channel& c : g_channels)
            if (c.id != id && c.name == from->name && c.origin == from->origin) hearers.emplace_back(c.id, c.link);
    }
    std::vector<std::shared_ptr<Message>> messages;
    do {
        auto msg = std::make_shared<Message>();
        if (!serializeMessage(value.get(), {}, *msg)) return ev::undefined();
        messages.push_back(std::move(msg));
    } while (messages.size() < hearers.size());
    for (size_t i = 0; i < hearers.size(); ++i) {
        postToRealm(hearers[i].second, [to = hearers[i].first, msg = std::move(messages[i]), origin] {
            deliver(to, *msg, origin);
        });
    }
    return ev::undefined();
}

}  // namespace

void closeRealmBroadcasts(const RealmLink& link) {
    std::lock_guard<std::mutex> lock(g_mu);
    std::erase_if(g_channels, [&link](const Channel& c) { return c.link.sameRealm(link); });
}

void installBroadcastChannelModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook(kHook, argAt(a, 0));
        return ev::undefined();
    });
    native.def("open", 1, openChannel);
    native.def("close", 1, closeChannel);
    native.def("post", 3, post);
    ev::setProperty(global.get(), "__bro_broadcast", native.get());
    ev::runEntry(bro_broadcast_channel_main);
    ev::deleteProperty(global.get(), "__bro_broadcast");
    adoptGlobalProperty("BroadcastChannel");
}

}  // namespace bro::bronze_host
