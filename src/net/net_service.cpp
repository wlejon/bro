#include "net/net_service.h"
#include "util/log.h"
#include "util/main_loop_wake.h"

#include <steam/steamnetworkingsockets.h>
#include <steam/isteamnetworkingutils.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstring>

namespace bro::net {

NetService* NetService::s_instance = nullptr;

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

// Configure the fixed lane set on a fresh connection (service thread only).
// Equal priority, equal weight (both nullptr): lanes exist to eliminate
// head-of-line blocking between unrelated streams, not to prioritize. Each
// side configures the lanes for the direction it sends; we call this at both
// accept (incoming) and connect (outgoing) so every connection has all
// kNetLaneCount lanes available in both directions.
static void configureLanes(ISteamNetworkingSockets* sockets, HSteamNetConnection conn) {
    EResult r = sockets->ConfigureConnectionLanes(conn, kNetLaneCount, nullptr, nullptr);
    if (r != k_EResultOK) {
        LOG_WARN("[net] ConfigureConnectionLanes(%d) failed on conn %u (EResult %d) — "
                 "sends on channel > 0 will be dropped",
                 kNetLaneCount, static_cast<uint32_t>(conn), static_cast<int>(r));
    }
}

// Map SendOptions to GNS send flags. nodelay disables Nagle batching; for
// unreliable sends it additionally sets NoDelay ("drop instead of buffering
// if it can't go out now") — the freshest-data-only semantics wanted for
// high-rate unreliable state, and what k_nSteamNetworkingSend_UnreliableNoDelay
// is for. Reliable sends never drop, so NoDelay does not apply there.
static int sendFlags(const SendOptions& opts) {
    int flags = opts.reliable ? k_nSteamNetworkingSend_Reliable
                              : k_nSteamNetworkingSend_Unreliable;
    if (opts.nodelay) {
        flags |= k_nSteamNetworkingSend_NoNagle;
        if (!opts.reliable) flags |= k_nSteamNetworkingSend_NoDelay;
    }
    return flags;
}

// Newer GNS added a 4th `bool bDeleteFailedMessages` parameter to
// SendMessages (older releases always freed failed messages, equivalent to
// passing true). Detect the signature at compile time so we build against
// both — vcpkg ships different versions per platform.
template <typename S>
static auto sendMessagesCompat(S* sockets, SteamNetworkingMessage_t** msg,
                               int64* result, int)
    -> decltype(sockets->SendMessages(1, msg, result)) {
    sockets->SendMessages(1, msg, result);
}
template <typename S>
static void sendMessagesCompat(S* sockets, SteamNetworkingMessage_t** msg,
                               int64* result, long) {
    sockets->SendMessages(1, msg, result, /*bDeleteFailedMessages=*/true);
}

// Queue one message on a connection with lane routing. SendMessageToConnection
// has no lane parameter, so lanes require the AllocateMessage + SendMessages
// path (one copy into the GNS-owned buffer, same as SendMessageToConnection).
static void sendOnLane(ISteamNetworkingSockets* sockets, uint32_t conn,
                       const std::vector<uint8_t>& data, const SendOptions& opts) {
    if (data.size() > static_cast<size_t>(INT_MAX)) {
        LOG_WARN("[net] send on conn %u rejected: payload too large (%zu bytes)",
                 conn, data.size());
        return;
    }
    if (opts.channel < 0 || opts.channel > 65535) {
        LOG_WARN("[net] send on conn %u rejected: invalid channel %d",
                 conn, opts.channel);
        return;
    }
    SteamNetworkingMessage_t* msg =
        SteamNetworkingUtils()->AllocateMessage(static_cast<int>(data.size()));
    if (!msg) return;
    if (!data.empty()) std::memcpy(msg->m_pData, data.data(), data.size());
    msg->m_conn = conn;
    msg->m_nFlags = sendFlags(opts);
    msg->m_idxLane = static_cast<uint16_t>(opts.channel);
    int64 result = 0;  // GNS's own int64 — int64_t is `long` on Linux, GNS wants `long long`
    sendMessagesCompat(sockets, &msg, &result, 0);
    if (result == -k_EResultInvalidParam) {
        // Almost always "lane not configured" — a real bug worth hearing about
        // (unlike transient buffer-full/not-connected results, which GNS's own
        // flow control handles and which would spam the log).
        LOG_WARN("[net] send on conn %u channel %d rejected (InvalidParam)",
                 conn, opts.channel);
    }
}

NetService::NetService() {
    if (s_instance) {
        LOG_ERROR("[net] NetService: second instance created — there can be only one.");
    }
    s_instance = this;
    running_ = true;
    thread_ = std::thread(&NetService::threadMain, this);
}

NetService::~NetService() {
    {
        std::lock_guard<std::mutex> lk(m_);
        running_ = false;
    }
    cv_.notify_one();
    if (thread_.joinable()) thread_.join();

    // Any stragglers pushed after the thread drained and exited (or if threadMain
    // exited early before processing cmdQueue_): delete any unregistered
    // subscribers whose Register command is still queued, then free commands.
    {
        std::lock_guard<std::mutex> lk(m_);
        for (const auto& cmd : cmdQueue_) {
            if (cmd && cmd->type == NetCommand::Register) {
                delete cmd->subscriberPtr;
            }
        }
        cmdQueue_.clear();
    }

    if (s_instance == this) s_instance = nullptr;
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
    // Hold m_ across the GNS call: the service thread nulls sockets_ and runs
    // GameNetworkingSockets_Kill() under the same lock, so this can never
    // observe a torn pointer or race the library teardown. GNS itself is
    // thread-safe against the service thread's pump.
    std::lock_guard<std::mutex> lk(m_);
    if (!sockets_) return false;
    SteamNetConnectionRealTimeStatus_t status;
    if (sockets_->GetConnectionRealTimeStatus(conn, &status, 0, nullptr) != k_EResultOK)
        return false;
    out.ping = static_cast<float>(status.m_nPing);
    out.packetLoss = 1.0f - status.m_flConnectionQualityLocal;
    out.bytesPerSecSent = status.m_flOutBytesPerSec;
    out.bytesPerSecRecv = status.m_flInBytesPerSec;
    return true;
}

void NetService::postCommand(NetCommand* cmd) {
    {
        std::lock_guard<std::mutex> lk(m_);
        cmdQueue_.emplace_back(cmd);
    }
    cv_.notify_one();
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
// GNS C callback — single entry point routed via s_instance. Fires on the
// thread that called RunCallbacks(), which is always the service thread.
// ---------------------------------------------------------------------------
void NetService::statusCallback(SteamNetConnectionStatusChangedCallback_t* info) {
    if (s_instance) s_instance->onStatus(info);
}

void NetService::onStatus(SteamNetConnectionStatusChangedCallback_t* info) {
    HSteamNetConnection conn = info->m_hConn;

    switch (info->m_info.m_eState) {
        case k_ESteamNetworkingConnectionState_Connecting: {
            auto lit = listenOwner_.find(info->m_info.m_hListenSocket);
            if (lit != listenOwner_.end()) {
                uint32_t owner = lit->second;
                size_t ownerConns = 0;
                for (const auto& [c, o] : connectionOwner_) {
                    if (o == owner) ++ownerConns;
                }
                if (ownerConns >= 1024) {
                    sockets_->CloseConnection(conn, 0, "connection limit", false);
                    break;
                }
                if (sockets_->AcceptConnection(conn) != k_EResultOK) {
                    sockets_->CloseConnection(conn, 0, "accept failed", false);
                    break;
                }
                auto pgIt = subscriberPollGroup_.find(owner);
                if (pgIt != subscriberPollGroup_.end()) {
                    sockets_->SetConnectionPollGroup(conn, pgIt->second);
                }
                configureLanes(sockets_, conn);
                connectionOwner_[conn] = owner;
            }
            break;
        }
        case k_ESteamNetworkingConnectionState_Connected: {
            auto it = connectionOwner_.find(conn);
            if (it == connectionOwner_.end()) break;
            auto* ev = new NetEvent{};
            ev->type = NetEvent::Connected;
            ev->connection = static_cast<uint32_t>(conn);
            postEventTo(it->second, ev);
            break;
        }
        case k_ESteamNetworkingConnectionState_ClosedByPeer:
        case k_ESteamNetworkingConnectionState_ProblemDetectedLocally: {
            int reason = info->m_info.m_eEndReason;
            auto it = connectionOwner_.find(conn);
            if (it != connectionOwner_.end()) {
                auto* ev = new NetEvent{};
                ev->type = NetEvent::Disconnected;
                ev->connection = static_cast<uint32_t>(conn);
                ev->reason = reason;
                postEventTo(it->second, ev);
                connectionOwner_.erase(it);
            }
            sockets_->CloseConnection(conn, 0, nullptr, false);
            break;
        }
        default: break;
    }
}

// ---------------------------------------------------------------------------
// Subscriber teardown helper (service thread).
// ---------------------------------------------------------------------------
static void closeSubscriberResources(ISteamNetworkingSockets* sockets,
                                     uint32_t sid,
                                     std::unordered_map<uint32_t, uint32_t>& connectionOwner,
                                     std::unordered_map<HSteamListenSocket, uint32_t>& listenOwner,
                                     std::unordered_map<uint32_t, HSteamListenSocket>& subscriberListen,
                                     std::unordered_map<uint32_t, HSteamNetPollGroup>& subscriberPollGroup)
{
    for (auto it = connectionOwner.begin(); it != connectionOwner.end(); ) {
        if (it->second == sid) {
            sockets->CloseConnection(it->first, 0, "subscriber gone", false);
            it = connectionOwner.erase(it);
        } else ++it;
    }
    auto ls = subscriberListen.find(sid);
    if (ls != subscriberListen.end()) {
        sockets->CloseListenSocket(ls->second);
        listenOwner.erase(ls->second);
        subscriberListen.erase(ls);
    }
    auto pg = subscriberPollGroup.find(sid);
    if (pg != subscriberPollGroup.end()) {
        sockets->DestroyPollGroup(pg->second);
        subscriberPollGroup.erase(pg);
    }
}

// ---------------------------------------------------------------------------
// Command handling (service thread)
// ---------------------------------------------------------------------------
void NetService::handleCommand(NetCommand& cmd) {
    switch (cmd.type) {
        case NetCommand::Register: {
            subscribers_[cmd.subscriberId] = cmd.subscriberPtr;
            break;
        }
        case NetCommand::Unregister: {
            closeSubscriberResources(sockets_, cmd.subscriberId,
                                     connectionOwner_, listenOwner_,
                                     subscriberListen_, subscriberPollGroup_);
            subscribers_.erase(cmd.subscriberId);
            delete cmd.subscriberPtr;
            break;
        }
        case NetCommand::Host: {
            if (subscriberListen_.count(cmd.subscriberId)) {
                auto* ev = new NetEvent{};
                ev->type = NetEvent::HostResult;
                ev->success = false;
                postEventTo(cmd.subscriberId, ev);
                break;
            }
            SteamNetworkingIPAddr addr;
            addr.Clear();
            addr.m_port = cmd.port;

            SteamNetworkingConfigValue_t opt;
            opt.SetPtr(k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged,
                       reinterpret_cast<void*>(&NetService::statusCallback));

            HSteamListenSocket sock = sockets_->CreateListenSocketIP(addr, 1, &opt);
            bool ok = (sock != k_HSteamListenSocket_Invalid);
            if (ok) {
                auto pgIt = subscriberPollGroup_.find(cmd.subscriberId);
                HSteamNetPollGroup pg = (pgIt == subscriberPollGroup_.end())
                    ? sockets_->CreatePollGroup()
                    : pgIt->second;
                if (pgIt == subscriberPollGroup_.end())
                    subscriberPollGroup_[cmd.subscriberId] = pg;
                subscriberListen_[cmd.subscriberId] = sock;
                listenOwner_[sock] = cmd.subscriberId;
                LOG_INFO("[net] Subscriber %u hosting on port %u",
                         cmd.subscriberId, cmd.port);
            } else {
                LOG_ERROR("[net] Subscriber %u host failed on port %u",
                          cmd.subscriberId, cmd.port);
            }
            auto* ev = new NetEvent{};
            ev->type = NetEvent::HostResult;
            ev->success = ok;
            postEventTo(cmd.subscriberId, ev);
            break;
        }
        case NetCommand::Connect: {
            SteamNetworkingIPAddr addr;
            if (!addr.ParseString(cmd.address.c_str())) {
                auto* ev = new NetEvent{};
                ev->type = NetEvent::ConnectResult;
                ev->success = false;
                postEventTo(cmd.subscriberId, ev);
                break;
            }
            SteamNetworkingConfigValue_t opt;
            opt.SetPtr(k_ESteamNetworkingConfig_Callback_ConnectionStatusChanged,
                       reinterpret_cast<void*>(&NetService::statusCallback));

            HSteamNetConnection conn = sockets_->ConnectByIPAddress(addr, 1, &opt);
            bool ok = (conn != k_HSteamNetConnection_Invalid);
            if (ok) {
                auto pgIt = subscriberPollGroup_.find(cmd.subscriberId);
                HSteamNetPollGroup pg = (pgIt == subscriberPollGroup_.end())
                    ? sockets_->CreatePollGroup()
                    : pgIt->second;
                if (pgIt == subscriberPollGroup_.end())
                    subscriberPollGroup_[cmd.subscriberId] = pg;
                sockets_->SetConnectionPollGroup(conn, pg);
                configureLanes(sockets_, conn);
                connectionOwner_[conn] = cmd.subscriberId;
                LOG_INFO("[net] Subscriber %u connecting to %s",
                         cmd.subscriberId, cmd.address.c_str());
            }
            auto* ev = new NetEvent{};
            ev->type = NetEvent::ConnectResult;
            ev->success = ok;
            postEventTo(cmd.subscriberId, ev);
            break;
        }
        case NetCommand::Send: {
            auto cit = connectionOwner_.find(cmd.connection);
            if (cit == connectionOwner_.end() || cit->second != cmd.subscriberId) break;
            sendOnLane(sockets_, cmd.connection, cmd.data, cmd.send);
            break;
        }
        case NetCommand::Broadcast: {
            for (auto& [conn, owner] : connectionOwner_) {
                if (owner == cmd.subscriberId)
                    sendOnLane(sockets_, conn, cmd.data, cmd.send);
            }
            break;
        }
        case NetCommand::Disconnect: {
            auto cit = connectionOwner_.find(cmd.connection);
            if (cit == connectionOwner_.end() || cit->second != cmd.subscriberId) break;
            sockets_->CloseConnection(cmd.connection, cmd.reason, "", false);
            connectionOwner_.erase(cit);
            break;
        }
        case NetCommand::CloseHost: {
            auto it = subscriberListen_.find(cmd.subscriberId);
            if (it == subscriberListen_.end()) break;
            for (auto cit = connectionOwner_.begin(); cit != connectionOwner_.end(); ) {
                if (cit->second == cmd.subscriberId) {
                    sockets_->CloseConnection(cit->first, 0, "host closing", false);
                    cit = connectionOwner_.erase(cit);
                } else ++cit;
            }
            sockets_->CloseListenSocket(it->second);
            listenOwner_.erase(it->second);
            subscriberListen_.erase(it);
            auto pgIt = subscriberPollGroup_.find(cmd.subscriberId);
            if (pgIt != subscriberPollGroup_.end()) {
                sockets_->DestroyPollGroup(pgIt->second);
                subscriberPollGroup_.erase(pgIt);
            }
            break;
        }
    }
}

// ---------------------------------------------------------------------------
// Service thread main
// ---------------------------------------------------------------------------
void NetService::threadMain() {
    SteamNetworkingErrMsg errMsg;
    if (!GameNetworkingSockets_Init(nullptr, errMsg)) {
        LOG_ERROR("[net] GameNetworkingSockets_Init failed: %s", errMsg);
        std::lock_guard<std::mutex> lk(m_);
        running_ = false;
        return;
    }
    {
        std::lock_guard<std::mutex> lk(m_);
        sockets_ = SteamNetworkingSockets();
    }
    if (!sockets_) {
        LOG_ERROR("[net] Failed to get ISteamNetworkingSockets interface");
        GameNetworkingSockets_Kill();
        std::lock_guard<std::mutex> lk(m_);
        running_ = false;
        return;
    }
    SteamNetworkingUtils()->SetDebugOutputFunction(
        k_ESteamNetworkingSocketsDebugOutputType_Msg,
        [](ESteamNetworkingSocketsDebugOutputType type, const char* msg) {
            if (type == k_ESteamNetworkingSocketsDebugOutputType_Bug ||
                type == k_ESteamNetworkingSocketsDebugOutputType_Error) {
                LOG_ERROR("[net/gns] %s", msg);
            } else if (type == k_ESteamNetworkingSocketsDebugOutputType_Warning) {
                LOG_WARN("[net/gns] %s", msg);
            } else {
                LOG_INFO("[net/gns] %s", msg);
            }
        });

    LOG_INFO("[net] NetService started");

    std::deque<std::unique_ptr<NetCommand>> batch;
    while (true) {
        // 1. Take pending commands (FIFO) and process them outside the lock;
        //    pace the loop. With live sockets we tick at 1ms so the GNS pump
        //    stays responsive; fully idle we block until a command arrives —
        //    zero wakeups for apps that never touch networking.
        {
            std::unique_lock<std::mutex> lk(m_);
            const bool active = !connectionOwner_.empty() ||
                                !subscriberListen_.empty() ||
                                !subscriberPollGroup_.empty();
            if (running_ && cmdQueue_.empty()) {
                if (active) {
                    cv_.wait_for(lk, std::chrono::milliseconds(1), [this] {
                        return !cmdQueue_.empty() || !running_;
                    });
                } else {
                    cv_.wait(lk, [this] {
                        return !cmdQueue_.empty() || !running_;
                    });
                }
            }
            if (!running_ && cmdQueue_.empty()) break;
            batch.swap(cmdQueue_);
        }
        for (auto& cmd : batch) handleCommand(*cmd);
        batch.clear();

        // 1b. Re-push anything that spilled while the consumer was behind, so
        //     the backlog drains before we produce anything new.
        flushOverflow();

        // 2. Run GNS callbacks (fires onStatus for state changes).
        sockets_->RunCallbacks();

        // 3. Drain incoming messages for each subscriber's poll group.
        //
        // Only pull what the subscriber's event ring can actually hold. Pulling
        // a message out of GNS and then dropping it because the ring is full
        // destroys it for good — a silent loss the sender still counts as
        // delivered. Left in GNS instead, it simply waits, and GNS applies its
        // own flow control back to the sender if the backlog persists. That
        // turns "silently lose the packet" into "slow the sender down", which
        // is what a reliable channel is supposed to do.
        //
        // Headroom keeps the tail of the ring free for control events
        // (connect/disconnect/status). Those come from RunCallbacks above, not
        // from here, and a lost disconnect desyncs the app's connection table
        // permanently — far worse than a late message.
        constexpr size_t kControlHeadroom = 64;
        for (auto& [sid, pg] : subscriberPollGroup_) {
            auto subIt = subscribers_.find(sid);
            if (subIt == subscribers_.end()) continue;
            // Backlog still spilled (flushOverflow above couldn't place it all):
            // the ring is saturated, so anything pulled now would only spill too.
            if (!subIt->second->overflow_.empty()) continue;

            const size_t space = subIt->second->events_.space();
            if (space <= kControlHeadroom) continue; // JS hasn't drained; let GNS hold them
            const size_t budget = space - kControlHeadroom;

            SteamNetworkingMessage_t* msgs[64];
            const int want = static_cast<int>(budget < 64 ? budget : 64);
            int n = sockets_->ReceiveMessagesOnPollGroup(pg, msgs, want);
            for (int i = 0; i < n; ++i) {
                auto* m = msgs[i];
                auto* ev = new NetEvent{};
                ev->type = NetEvent::Message;
                ev->connection = static_cast<uint32_t>(m->m_conn);
                ev->channel = static_cast<int>(m->m_idxLane);
                ev->data.assign(static_cast<const uint8_t*>(m->m_pData),
                                static_cast<const uint8_t*>(m->m_pData) + m->m_cbSize);
                postEventTo(sid, ev);
                m->Release();
            }
        }
    }

    // Shutdown: close all resources and free remaining subscribers.
    for (auto& [sid, sock] : subscriberListen_) sockets_->CloseListenSocket(sock);
    for (auto& [conn, owner] : connectionOwner_) sockets_->CloseConnection(conn, 0, "shutdown", false);
    for (auto& [sid, pg] : subscriberPollGroup_) sockets_->DestroyPollGroup(pg);
    for (auto& [sid, sub] : subscribers_) delete sub;
    subscriberListen_.clear();
    listenOwner_.clear();
    connectionOwner_.clear();
    subscriberPollGroup_.clear();
    subscribers_.clear();

    // Null the pointer and kill GNS under the lock so a getConnectionStats
    // in flight on another thread either completes first or sees nullptr.
    {
        std::lock_guard<std::mutex> lk(m_);
        sockets_ = nullptr;
        GameNetworkingSockets_Kill();
    }
    LOG_INFO("[net] NetService stopped");
}

} // namespace bro::net
