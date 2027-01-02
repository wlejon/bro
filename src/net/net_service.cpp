#include "net/net_service.h"
#include "net/handshake.h"
#include "util/log.h"
#include "util/main_loop_wake.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <optional>

namespace bro::net {

namespace {

constexpr Micros kMillisecond = 1'000;
constexpr Micros kDialFor = 10'000 * kMillisecond;
constexpr Micros kPublishEvery = 20 * kMillisecond;
constexpr Micros kShortestWait = 200;  // the pacer makes up for it, and the CPU gets some rest
constexpr size_t kMostConnections = 1024;  // of one subscriber
constexpr int kMostAtOnce = 64;  // datagrams, before the other connections have their turn

Micros clockNow() {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count() + 1;
}

}  // namespace

/// A socket, and the connections through it.
struct NetService::Endpoint {
    std::unique_ptr<UdpSocket> socket;
    uint32_t listener = 0;  // the subscriber that takes connections here, or 0
    bool outgoing = false;  // the one that connect() uses
    Greeter greeter;
};

struct NetService::Connection {
    uint32_t id = 0;
    Endpoint* endpoint = nullptr;
    NetAddress peer;
    uint32_t owner = 0;      // subscriber; 0 once it is only seeing itself out
    bool announced = false;  // the owner has been told of it
    bool complained = false;
    std::optional<Link> link;  // once there are keys
    // Of a client, until then
    std::unique_ptr<Dialer> dialer;
    Micros dialAt = 0, dialedAt = 0, giveUpAt = 0;
    int dials = 0;
    // Of a host, in case the client did not get it
    uint32_t clientId = 0;
    std::vector<uint8_t> accept;
    SimulatedNetwork simulated;
};

// =============================================================================
// NetSubscriber
// =============================================================================

NetSubscriber::NetSubscriber(NetService* service, uint32_t id)
    : service_(service), id_(id) {}

static NetCommand* makeCmd(uint32_t sid, NetCommand::Type t) {
    auto* c = new NetCommand();
    c->type = t;
    c->subscriberId = sid;
    return c;
}

void NetSubscriber::host(uint16_t port) {
    auto* c = makeCmd(id_, NetCommand::Host);
    c->port = port;
    service_->postCommand(c);
}

void NetSubscriber::connect(const std::string& address) {
    auto* c = makeCmd(id_, NetCommand::Connect);
    c->address = address;
    service_->postCommand(c);
}

bool NetSubscriber::send(uint32_t conn, std::vector<uint8_t>&& data, const SendOptions& opts) {
    auto* c = makeCmd(id_, NetCommand::Send);
    c->connection = conn;
    c->send = opts;
    c->data = std::move(data);
    service_->postCommand(c);
    return true;
}

void NetSubscriber::broadcast(std::vector<uint8_t>&& data, const SendOptions& opts) {
    auto* c = makeCmd(id_, NetCommand::Broadcast);
    c->send = opts;
    c->data = std::move(data);
    service_->postCommand(c);
}

void NetSubscriber::disconnect(uint32_t conn, int reason) {
    auto* c = makeCmd(id_, NetCommand::Disconnect);
    c->connection = conn;
    c->reason = reason;
    service_->postCommand(c);
}

void NetSubscriber::simulate(uint32_t conn, const SimulatedNetwork& network) {
    auto* c = makeCmd(id_, NetCommand::Simulate);
    c->connection = conn;
    c->simulated = network;
    service_->postCommand(c);
}

void NetSubscriber::closeHost() {
    service_->postCommand(makeCmd(id_, NetCommand::CloseHost));
}

void NetSubscriber::poll() {
    polling_ = true;
    while (NetEvent* ev = events_.pop()) {
        switch (ev->type) {
            case NetEvent::HostResult:
                if (onHostResult) onHostResult(ev->success);
                break;
            case NetEvent::ConnectResult:
                if (onConnectResult) onConnectResult(ev->success);
                break;
            case NetEvent::Connected:
                if (onConnect) onConnect(ev->connection);
                break;
            case NetEvent::Disconnected:
                if (onDisconnect) onDisconnect(ev->connection, ev->reason);
                break;
            case NetEvent::Message:
                if (onMessage) {
                    NetworkMessage m;
                    m.connection = ev->connection;
                    m.channel = ev->channel;
                    m.data = std::move(ev->data);
                    onMessage(std::move(m));
                }
                break;
        }
        delete ev;
        if (destroyed_) break;
    }
    polling_ = false;
    if (destroyed_) {
        service_->destroySubscriber(this);
    }
}

bool NetSubscriber::getConnectionStats(uint32_t conn, ConnectionStats& out) const {
    return service_->getConnectionStats(conn, out);
}

// =============================================================================
// NetService
// =============================================================================

NetService::NetService() { thread_ = std::thread(&NetService::threadMain, this); }

NetService::~NetService() {
    {
        std::lock_guard<std::mutex> lk(m_);
        running_ = false;
    }
    waiter_.wake();
    thread_.join();
    // What was posted after the thread took its last commands.
    for (const auto& cmd : cmdQueue_) {
        if (cmd->type == NetCommand::Register) delete cmd->subscriberPtr;
    }
}

NetSubscriber* NetService::createSubscriber() {
    uint32_t id = nextSubscriberId_.fetch_add(1, std::memory_order_relaxed);
    auto* sub = new NetSubscriber(this, id);
    auto* c = new NetCommand();
    c->type = NetCommand::Register;
    c->subscriberId = id;
    c->subscriberPtr = sub;
    postCommand(c);
    return sub;
}

void NetService::destroySubscriber(NetSubscriber* sub) {
    if (!sub) return;
    if (sub->polling_.load(std::memory_order_acquire)) {
        sub->destroyed_.store(true, std::memory_order_release);
        return;
    }
    auto* c = new NetCommand();
    c->type = NetCommand::Unregister;
    c->subscriberId = sub->id();
    c->subscriberPtr = sub;
    postCommand(c);
}

bool NetService::getConnectionStats(uint32_t conn, ConnectionStats& out) const {
    std::lock_guard<std::mutex> lk(statsMutex_);
    const auto it = stats_.find(conn);
    if (it == stats_.end()) return false;
    out = it->second;
    return true;
}

void NetService::postCommand(NetCommand* cmd) {
    {
        std::lock_guard<std::mutex> lk(m_);
        cmdQueue_.emplace_back(cmd);
    }
    waiter_.wake();
}

void NetService::postEventTo(uint32_t subscriberId, NetEvent* ev) {
    // Service-thread only. subscribers_ is owned by this thread.
    auto it = subscribers_.find(subscriberId);
    if (it == subscribers_.end()) { delete ev; return; }
    NetSubscriber* sub = it->second;

    // Spill rather than drop. Once anything is spilled, everything spills until
    // the backlog clears — otherwise a later event could overtake an earlier
    // one and the app would see a disconnect before its connect.
    static constexpr size_t kMaxOverflowEvents = 16384;
    if (!sub->overflow_.empty() || !sub->events_.push(ev)) {
        if (sub->overflow_.size() >= kMaxOverflowEvents) {
            if (sub->overflow_.size() == kMaxOverflowEvents) {
                LOG_WARN("[net] subscriber %u overflow cap (%zu) reached — dropping new events",
                         subscriberId, kMaxOverflowEvents);
            }
            delete ev;
            return;
        }
        sub->overflow_.push_back(ev);

        // Incoming messages are throttled against ring space, so a backlog that
        // keeps growing means the subscriber has stopped calling poll() (a
        // wedged JS context). Say so — loudly enough to notice, rarely enough
        // not to drown the log: once per power-of-two.
        const size_t n = sub->overflow_.size();
        if (n >= 1024 && (n & (n - 1)) == 0) {
            LOG_WARN("[net] subscriber %u is not polling — %zu events queued",
                     subscriberId, n);
        }
    }
    util::wakeMainLoop();
}

// Re-push spilled events, in order, as the consumer frees ring slots. Called at
// the top of each service iteration, before any new events are produced.
void NetService::flushOverflow() {
    for (auto& [sid, sub] : subscribers_) {
        while (!sub->overflow_.empty()) {
            if (!sub->events_.push(sub->overflow_.front())) break; // still full
            sub->overflow_.pop_front();
        }
    }
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
void NetService::handleCommand(NetCommand& cmd) {
    const Micros now = clockNow();
    const auto owned = [&]() -> Connection* {
        const auto it = connections_.find(cmd.connection);
        return it != connections_.end() && it->second->owner == cmd.subscriberId ? it->second.get() : nullptr;
    };
    const auto sendOn = [&](Connection& c) {
        if (!c.link || c.link->state() != Link::State::Open || c.link->send(cmd.data, cmd.send, now) || c.complained) return;
        c.complained = true;
        LOG_WARN("[net] connection %u: a message of %zu bytes was not sent: it is too big, or too much is waiting already",
                 c.id, cmd.data.size());
    };
    switch (cmd.type) {
        case NetCommand::Register: subscribers_[cmd.subscriberId] = cmd.subscriberPtr; break;
        case NetCommand::Unregister:
            closeOwned(cmd.subscriberId);
            subscribers_.erase(cmd.subscriberId);
            delete cmd.subscriberPtr;
            break;
        case NetCommand::Host: host(cmd.subscriberId, cmd.port); break;
        case NetCommand::Connect: connect(cmd.subscriberId, cmd.address); break;
        case NetCommand::Send:
            if (Connection* c = owned()) sendOn(*c);
            break;
        case NetCommand::Broadcast:
            for (auto& [id, c] : connections_)
                if (c->owner == cmd.subscriberId) sendOn(*c);
            break;
        case NetCommand::Disconnect:
            if (Connection* c = owned()) {
                if (c->link) c->link->close(cmd.reason, now);
                c->owner = 0;
            }
            break;
        case NetCommand::Simulate:
            if (Connection* c = owned()) c->simulated = cmd.simulated;
            break;
        case NetCommand::CloseHost:
            for (const auto& e : endpoints_)
                if (e->listener == cmd.subscriberId) {
                    closeOwned(cmd.subscriberId);
                    break;
                }
            break;
    }
}

void NetService::closeOwned(uint32_t subscriberId) {
    const Micros now = clockNow();
    for (auto& [id, c] : connections_) {
        if (c->owner != subscriberId) continue;
        if (c->link) c->link->close(0, now);
        c->owner = 0;
    }
    for (const auto& e : endpoints_)
        if (e->listener == subscriberId) e->listener = 0;
}

void NetService::host(uint32_t subscriberId, uint16_t port) {
    Endpoint* at = nullptr;
    bool ok = true;
    for (const auto& e : endpoints_) {
        if (e->listener == subscriberId) ok = false;
        if (port != 0 && e->socket->port() == port) at = e.get();
    }
    // One this process still has, for connections that are seeing themselves
    // out, takes new ones again.
    if (at && at->listener != 0) ok = false;
    if (ok && !at) {
        auto socket = UdpSocket::open(port, waiter_);
        if (socket) {
            at = endpoints_.emplace_back(std::make_unique<Endpoint>()).get();
            at->socket = std::move(socket);
        }
        ok = at != nullptr;
    }
    if (ok) {
        at->listener = subscriberId;
        LOG_INFO("[net] Subscriber %u hosting on port %u", subscriberId, at->socket->port());
    } else {
        LOG_ERROR("[net] Subscriber %u host failed on port %u", subscriberId, port);
    }
    auto* ev = new NetEvent{};
    ev->type = NetEvent::HostResult;
    ev->success = ok;
    postEventTo(subscriberId, ev);
}

NetService::Connection& NetService::addConnection(Endpoint& endpoint, const NetAddress& peer, uint32_t owner) {
    uint32_t id = randomId();
    while (connections_.count(id)) id = randomId();
    auto& c = connections_[id] = std::make_unique<Connection>();
    c->id = id;
    c->endpoint = &endpoint;
    c->peer = peer;
    c->owner = owner;
    return *c;
}

void NetService::connect(uint32_t subscriberId, const std::string& address) {
    const auto peer = NetAddress::parse(address);
    Endpoint* from = nullptr;
    if (peer) {
        for (const auto& e : endpoints_)
            if (e->outgoing) from = e.get();
        if (!from) {
            if (auto socket = UdpSocket::open(0, waiter_)) {
                from = endpoints_.emplace_back(std::make_unique<Endpoint>()).get();
                from->socket = std::move(socket);
                from->outgoing = true;
            }
        }
    }
    if (from) {
        Connection& c = addConnection(*from, *peer, subscriberId);
        c.dialer = std::make_unique<Dialer>(c.id);
        c.dialAt = clockNow();
        c.giveUpAt = c.dialAt + kDialFor;
        LOG_INFO("[net] Subscriber %u connecting to %s", subscriberId, address.c_str());
    }
    auto* ev = new NetEvent{};
    ev->type = NetEvent::ConnectResult;
    ev->success = from != nullptr;
    postEventTo(subscriberId, ev);
}

// ---------------------------------------------------------------------------
// Datagrams
// ---------------------------------------------------------------------------
void NetService::receiveAll(Endpoint& endpoint, Micros now) {
    uint8_t buffer[2048];
    NetAddress from;
    for (int i = 0; i < 8 * kMostAtOnce; ++i) {
        const auto size = endpoint.socket->receive(from, buffer);
        if (!size) break;
        if (*size >= 5 && *size <= kMaxDatagram) arrived(endpoint, from, {buffer, *size}, now);
    }
}

void NetService::arrived(Endpoint& endpoint, const NetAddress& from, std::span<uint8_t> datagram, Micros now) {
    if (datagram[0] == static_cast<uint8_t>(PacketType::Hello)) {
        if (endpoint.listener) greet(endpoint, from, datagram, now);
        return;
    }
    uint32_t id = 0;
    std::memcpy(&id, datagram.data() + 1, 4);
    const auto it = connections_.find(id);
    if (it == connections_.end() || it->second->endpoint != &endpoint) return;
    if (!delayed(*it->second, from, false, datagram, now)) take(*it->second, from, datagram, now);
}

void NetService::greet(Endpoint& endpoint, const NetAddress& from, std::span<const uint8_t> datagram, Micros now) {
    uint8_t out[kMaxDatagram];
    size_t reply = 0;
    if (const auto hello = endpoint.greeter.read(datagram, from, now, out, reply)) {
        size_t owned = 0;
        for (auto& [id, c] : connections_) {
            if (c->endpoint == &endpoint && c->clientId == hello->clientId && c->peer == from) {
                endpoint.socket->send(from, c->accept);
                return;
            }
            owned += c->owner == endpoint.listener;
        }
        if (owned >= kMostConnections) {
            reply = Greeter::refuse(hello->clientId, kReasonFull, out);
        } else {
            Connection& c = addConnection(endpoint, from, endpoint.listener);
            SessionKeys keys;
            reply = Greeter::accept(*hello, c.id, keys, out);
            if (reply == 0) {
                connections_.erase(c.id);
                return;
            }
            c.clientId = hello->clientId;
            c.accept.assign(out, out + reply);
            c.link.emplace(keys, true, hello->clientId, hello->rtt, now);
        }
    }
    if (reply) endpoint.socket->send(from, {out, reply});
}

void NetService::take(Connection& c, const NetAddress& from, std::span<uint8_t> datagram, Micros now) {
    if (datagram[0] == static_cast<uint8_t>(PacketType::Data)) {
        // The keys say who it is; a peer whose address changed goes on from there.
        if (c.link && c.link->arrived(datagram, now)) {
            c.peer = from;
            dirty_ = true;
        }
        return;
    }
    if (!c.dialer || from != c.peer) return;
    switch (c.dialer->read(datagram)) {
        case Dialer::Answer::None: break;
        case Dialer::Answer::SayAgain:
            c.dialAt = now;
            c.dials = 0;
            break;
        case Dialer::Answer::Accepted:
            c.link.emplace(c.dialer->keys, false, c.dialer->serverId, now - c.dialedAt, now);
            c.dialer.reset();
            break;
        case Dialer::Answer::Refused:
            c.giveUpAt = now;
            break;
    }
}

void NetService::send(Connection& c, std::span<const uint8_t> datagram, Micros now) {
    dirty_ = true;
    if (!delayed(c, c.peer, true, datagram, now)) c.endpoint->socket->send(c.peer, datagram);
}

// Whether the simulated network has it: to pass on later, or never.
bool NetService::delayed(Connection& c, const NetAddress& from, bool out, std::span<const uint8_t> datagram, Micros now) {
    const SimulatedNetwork& s = c.simulated;
    if (s.loss <= 0 && s.delayMost <= 0) return false;
    if (static_cast<double>(randomId()) / 4294967296.0 < static_cast<double>(s.loss)) return true;
    if (s.delayMost <= 0) return false;
    const Micros lo = std::max<Micros>(0, s.delayLeast);
    const Micros hi = std::max<Micros>(lo, s.delayMost);
    const uint64_t span = static_cast<uint64_t>(hi - lo) + 1u;
    const Micros late = lo + static_cast<Micros>(static_cast<uint64_t>(randomId()) % span);
    delayed_.emplace(now + late, Delayed{c.id, out, from, {datagram.begin(), datagram.end()}});
    return true;
}

void NetService::releaseDelayed(Micros now) {
    while (!delayed_.empty() && delayed_.begin()->first <= now) {
        auto node = delayed_.extract(delayed_.begin());
        Delayed& d = node.mapped();
        const auto it = connections_.find(d.connection);
        if (it == connections_.end()) continue;
        Connection& c = *it->second;
        if (d.out) c.endpoint->socket->send(c.peer, d.datagram);
        else take(c, d.from, d.datagram, now);
    }
}

// ---------------------------------------------------------------------------
// Connections
// ---------------------------------------------------------------------------
void NetService::dial(Connection& c, Micros now) {
    if (now >= c.giveUpAt) {
        auto* ev = new NetEvent{};
        ev->type = NetEvent::Disconnected;
        ev->connection = c.id;
        ev->reason = c.dialer->reason ? c.dialer->reason : kReasonTimeout;
        postEventTo(c.owner, ev);
        c.owner = 0;
        return;
    }
    if (now < c.dialAt) return;
    uint8_t out[kMaxDatagram];
    c.endpoint->socket->send(c.peer, {out, c.dialer->hello(out)});
    c.dialedAt = now;
    c.dialAt = now + (100 * kMillisecond << std::min(c.dials++, 3));
}

// Events for the owner: that it is there, what arrived, that it is gone.
//
// Only as many messages as the subscriber's ring has room for. The rest stay in
// the link, which then lets the peer send no more reliable ones: a slow app
// slows the sender down, and loses nothing. Some room is left for events that
// are not messages; losing one of those would leave the app's list of
// connections wrong for good.
void NetService::deliver(Connection& c) {
    constexpr size_t kControlHeadroom = 64;
    const auto it = subscribers_.find(c.owner);
    if (c.owner == 0 || !c.link || it == subscribers_.end()) return;
    NetSubscriber& subscriber = *it->second;
    if (!c.announced && (!c.clientId || c.link->heard())) {
        c.announced = true;
        publishedAt_ = 0;
        publish(clockNow());
        auto* ev = new NetEvent{};
        ev->type = NetEvent::Connected;
        ev->connection = c.id;
        postEventTo(c.owner, ev);
    }
    while (c.announced && c.link->waiting() && subscriber.overflow_.empty() &&
           subscriber.events_.space() > kControlHeadroom) {
        auto message = c.link->receive();
        if (!message) break;
        auto* ev = new NetEvent{};
        ev->type = NetEvent::Message;
        ev->connection = c.id;
        ev->channel = message->channel;
        ev->data = std::move(message->data);
        postEventTo(c.owner, ev);
    }
    if (!c.link->lost() || (c.announced && c.link->waiting())) return;
    if (c.announced) {
        auto* ev = new NetEvent{};
        ev->type = NetEvent::Disconnected;
        ev->connection = c.id;
        ev->reason = c.link->reason();
        postEventTo(c.owner, ev);
    }
    c.owner = 0;
}

void NetService::pump(Connection& c, Micros now) {
    if (c.dialer && c.owner) dial(c, now);
    if (!c.link || c.link->wake() > now) return;
    uint8_t out[kMaxDatagram];
    for (int i = 0; i < kMostAtOnce; ++i) {
        const size_t size = c.link->next(out, now);
        if (size == 0) break;
        send(c, {out, size}, now);
    }
}

void NetService::forget(Micros now) {
    std::erase_if(connections_, [&](const auto& item) {
        const Connection& c = *item.second;
        return c.owner == 0 && (!c.link || c.link->finished(now));
    });
    std::erase_if(endpoints_, [&](const auto& e) {
        return e->listener == 0 && std::none_of(connections_.begin(), connections_.end(),
                                               [&](const auto& item) { return item.second->endpoint == e.get(); });
    });
}

void NetService::publish(Micros now) {
    if (now - publishedAt_ < kPublishEvery) return;
    publishedAt_ = now;
    dirty_ = false;
    std::lock_guard<std::mutex> lk(statsMutex_);
    stats_.clear();
    for (const auto& [id, c] : connections_) {
        if (!c->owner || !c->announced) continue;
        const LinkStats s = c->link->stats(now);
        stats_[id] = {s.pingMs, s.packetLoss, s.bytesPerSecSent, s.bytesPerSecRecv, c->peer.toString()};
    }
}

/// Below 0: nothing will happen by itself.
Micros NetService::nextWake(Micros now) const {
    Micros at = -1;
    const auto by = [&](Micros t) { at = at < 0 ? t : std::min(at, t); };
    for (const auto& [id, c] : connections_) {
        if (c->dialer && c->owner) by(std::min(c->dialAt, c->giveUpAt));
        if (!c->link) continue;
        by(c->link->wake());
        if (c->link->waiting() && c->owner) by(now + kMillisecond);  // for room in the ring
    }
    for (const auto& [id, s] : subscribers_)
        if (!s->overflow_.empty()) by(now + kMillisecond);
    if (!delayed_.empty()) by(delayed_.begin()->first);
    if (dirty_) by(publishedAt_ + kPublishEvery);
    return at;
}

void NetService::threadMain() {
    std::deque<std::unique_ptr<NetCommand>> batch;
    Micros stopBy = 0;
    for (;;) {
        bool stopping = false;
        {
            std::lock_guard<std::mutex> lk(m_);
            batch.swap(cmdQueue_);
            stopping = !running_;
        }
        for (auto& cmd : batch) handleCommand(*cmd);
        batch.clear();
        flushOverflow();

        Micros now = clockNow();
        if (stopping && stopBy == 0) {
            stopBy = now + 600 * kMillisecond;
            for (const auto& [id, s] : subscribers_) closeOwned(id);
        }
        for (const auto& e : endpoints_) receiveAll(*e, now);
        releaseDelayed(now);
        for (auto& [id, c] : connections_) {
            deliver(*c);
            pump(*c, now);
            if (c->link && c->link->lost()) deliver(*c);
        }
        forget(now);
        if (dirty_) publish(now);

        if (stopBy) {
            const bool closed = std::all_of(connections_.begin(), connections_.end(), [](const auto& item) {
                return !item.second->link || item.second->link->state() == Link::State::Closed;
            });
            if (closed || now >= stopBy) break;
        }
        const Micros wake = nextWake(now);
        now = clockNow();
        if (wake < 0) waiter_.wait(-1);
        else if (wake > now) waiter_.wait(std::max(wake - now, kShortestWait));
    }
    // The goodbyes that would have followed, in case the first was lost.
    for (int i = 1; i <= 2; ++i)
        for (auto& [id, c] : connections_) pump(*c, clockNow() + i * 60 * kMillisecond);

    for (auto& [id, s] : subscribers_) delete s;
    subscribers_.clear();
    connections_.clear();
    endpoints_.clear();
    std::lock_guard<std::mutex> lk(statsMutex_);
    stats_.clear();
}

}  // namespace bro::net
