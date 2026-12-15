#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <steam/isteamnetworkingsockets.h>
#include <steam/steamnetworkingtypes.h>

namespace bro::net {

/// Number of GNS lanes configured on every connection (both directions, both
/// ends configure their own send side). Channels map 1:1 onto lanes; the JS
/// binding clamps `channel` to [0, kNetLaneCount-1]. Fixed at connection
/// setup because GNS forbids reducing the lane count later and reconfiguring
/// restarts bandwidth balancing. 8 is the ceiling GNS recommends ("3 or so is
/// fine; >8 is a lot" — lane bookkeeping is linear in lane count). All lanes
/// share equal priority and weight: channels exist to eliminate head-of-line
/// blocking between unrelated streams, not to prioritize one over another.
inline constexpr int kNetLaneCount = 8;

/// Received message from a remote peer.
struct NetworkMessage {
    uint32_t connection;
    std::vector<uint8_t> data;
    int channel = 0;
};

/// Per-send options (subscriber thread → service thread, carried on the
/// command). channel must already be clamped to [0, kNetLaneCount-1].
struct SendOptions {
    bool reliable = true;
    int channel = 0;
    bool nodelay = false;  // flush immediately (NoNagle); unreliable+nodelay
                           // additionally drops instead of buffering (NoDelay)
};

/// Connection statistics snapshot.
struct ConnectionStats {
    float ping = 0.0f;
    float packetLoss = 0.0f;
    float bytesPerSecSent = 0.0f;
    float bytesPerSecRecv = 0.0f;
};

/// Per-connection info visible to subscribers.
struct ConnectionInfo {
    uint32_t handle = 0;
    std::string remoteAddress;
    int64_t userData = 0;
    int state = 0; // ESteamNetworkingConnectionState
};

class NetService;

// ---------------------------------------------------------------------------
// Command (subscriber thread → service thread)
// ---------------------------------------------------------------------------
struct NetCommand {
    enum Type : uint8_t {
        Register,      // new subscriber joined (ptr set)
        Unregister,    // subscriber leaving (ptr set)
        Host,          // port
        Connect,       // address
        Send,          // conn, data, reliable
        Broadcast,     // data, reliable
        Disconnect,    // conn, reason
        CloseHost,
    };
    Type type;
    uint32_t subscriberId = 0;
    uint16_t port = 0;
    uint32_t connection = 0;
    int reason = 0;
    SendOptions send;                             // Send/Broadcast
    std::string address;
    std::vector<uint8_t> data;
    class NetSubscriber* subscriberPtr = nullptr; // Register/Unregister
};

// ---------------------------------------------------------------------------
// Event (service thread → subscriber thread)
// ---------------------------------------------------------------------------
struct NetEvent {
    enum Type : uint8_t {
        HostResult,      // success
        ConnectResult,   // success (initiated)
        Connected,       // connection handle
        Disconnected,    // connection, reason
        Message,         // connection, data
    };
    Type type;
    bool success = false;
    uint32_t connection = 0;
    int reason = 0;
    int channel = 0;   // Message: lane the message arrived on
    std::vector<uint8_t> data;
};

// ---------------------------------------------------------------------------
// SPSC ring buffer (pointer slots; template to avoid coupling to Message type)
// ---------------------------------------------------------------------------
template <typename T, size_t Capacity = 1024>
class Spsc {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be power of two");
public:
    bool push(T* item) {
        size_t tail = tail_.load(std::memory_order_relaxed);
        size_t next = (tail + 1) & (Capacity - 1);
        if (next == head_.load(std::memory_order_acquire)) return false;
        slots_[tail] = item;
        tail_.store(next, std::memory_order_release);
        return true;
    }
    /// Reliable only from the consumer thread (the sole head_ writer).
    bool empty() const {
        return head_.load(std::memory_order_acquire) ==
               tail_.load(std::memory_order_acquire);
    }
    /// Slots the producer may still push into. Call from the producer thread
    /// (the sole tail_ writer). Conservative: the consumer only ever frees
    /// more, so a stale head_ under-reports space and never over-reports it.
    /// Lets the producer apply backpressure instead of pushing and dropping.
    size_t space() const {
        size_t tail = tail_.load(std::memory_order_relaxed);
        size_t head = head_.load(std::memory_order_acquire);
        return (head + Capacity - tail - 1) & (Capacity - 1);
    }
    T* pop() {
        size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_.load(std::memory_order_acquire)) return nullptr;
        T* item = slots_[head];
        slots_[head] = nullptr;
        head_.store((head + 1) & (Capacity - 1), std::memory_order_release);
        return item;
    }
    void clear() { while (T* m = pop()) delete m; }
private:
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
    T* slots_[Capacity]{};
};

// ---------------------------------------------------------------------------
// NetSubscriber — a per-thread handle into the NetService.
//
// Each JS context (main thread, each worker) creates one. Method calls push
// commands; poll() drains the event queue and fires callbacks synchronously
// on the calling thread.
// ---------------------------------------------------------------------------
class NetSubscriber {
public:
    uint32_t id() const { return id_; }

    // Commands (non-blocking; result comes back via the corresponding event)
    void host(uint16_t port);
    void connect(const std::string& address);
    bool send(uint32_t conn, std::vector<uint8_t>&& data, const SendOptions& opts);
    void broadcast(std::vector<uint8_t>&& data, const SendOptions& opts);
    void disconnect(uint32_t conn, int reason = 0);
    void closeHost();

    /// Drain event queue and fire callbacks. Call once per frame.
    void poll();

    /// True if events are queued for the next poll(). Call from the
    /// subscriber's own thread (the queue consumer).
    bool hasQueuedEvents() const { return !events_.empty(); }

    /// Real-time connection stats. Uses the GNS interface directly — safe
    /// because ISteamNetworkingSockets is documented thread-safe for reads.
    bool getConnectionStats(uint32_t conn, ConnectionStats& out) const;

    // Callbacks — bindings set these. Fire on the subscriber's thread
    // during poll().
    std::function<void(bool success)> onHostResult;
    std::function<void(bool success)> onConnectResult;
    std::function<void(uint32_t conn)> onConnect;
    std::function<void(uint32_t conn, int reason)> onDisconnect;
    std::function<void(NetworkMessage&& msg)> onMessage;

private:
    friend class NetService;
    NetSubscriber(NetService* service, uint32_t id);

    // Events are heap nodes owned by the queue. Anything still undrained when
    // the subscriber goes away (JS context torn down mid-session) is ours to
    // free — nothing else holds a pointer to it.
    ~NetSubscriber() {
        events_.clear(); // deletes undrained ring entries
        for (NetEvent* ev : overflow_) delete ev;
    }

    NetService* service_;
    uint32_t id_;
    std::atomic<bool> polling_{false};
    std::atomic<bool> destroyed_{false};
    Spsc<NetEvent> events_;

    // Producer-side spillover, touched only by the service thread (so it needs
    // no lock — it is not shared state). Events land here when the ring is
    // momentarily full and are re-pushed, in order, on the next service
    // iteration. Incoming messages are already throttled against ring space,
    // so in practice only a burst of control events (a mass disconnect) can
    // land here. Dropping one of those would permanently desync the app's
    // connection table, so we hold it rather than destroy it.
    std::deque<NetEvent*> overflow_;
};

// ---------------------------------------------------------------------------
// NetService — owns GNS on a dedicated thread.
//
// Construct once per process (Engine owns it). Subscribers are created and
// destroyed by JS bindings as contexts come and go. GNS init happens on the
// service thread at startup.
// ---------------------------------------------------------------------------
class NetService {
public:
    NetService();
    ~NetService();

    NetService(const NetService&) = delete;
    NetService& operator=(const NetService&) = delete;

    /// Allocate a subscriber and register it with the service. The returned
    /// pointer is non-owning — call destroySubscriber() to release. Safe to
    /// call from any thread.
    NetSubscriber* createSubscriber();

    /// Release a subscriber. After this call the pointer is invalid; the
    /// service thread will tear down any sockets/connections it owns and
    /// free the subscriber asynchronously. Safe to call from any thread, but
    /// do not call poll() on the subscriber after this.
    void destroySubscriber(NetSubscriber* sub);

    /// Real-time stats (thread-safe read through GNS).
    bool getConnectionStats(uint32_t conn, ConnectionStats& out) const;

private:
    friend class NetSubscriber;

    void threadMain();
    void postCommand(NetCommand* cmd);
    void postEventTo(uint32_t subscriberId, NetEvent* ev);
    void flushOverflow();

    // Called from the service thread only.
    void handleCommand(NetCommand& cmd);
    static void statusCallback(SteamNetConnectionStatusChangedCallback_t* info);
    void onStatus(SteamNetConnectionStatusChangedCallback_t* info);

    // --- Service-thread-only state (never touched from other threads) ---
    ISteamNetworkingSockets* sockets_ = nullptr;
    std::unordered_map<uint32_t, NetSubscriber*> subscribers_; // id → subscriber
    std::unordered_map<uint32_t, uint32_t> connectionOwner_;       // conn → subscriberId
    std::unordered_map<HSteamListenSocket, uint32_t> listenOwner_; // socket → subscriberId
    std::unordered_map<uint32_t, HSteamListenSocket> subscriberListen_;
    std::unordered_map<uint32_t, HSteamNetPollGroup> subscriberPollGroup_;

    // --- Command ingress + lifecycle (guarded by m_) ---
    //
    // Producers (any thread) lock, push, notify. The service thread swaps the
    // queue out under the lock and processes outside it. m_ also guards
    // sockets_ for OUTSIDE readers (getConnectionStats from any thread) —
    // including across shutdown, where GameNetworkingSockets_Kill() runs
    // under the lock so an in-flight stats call can never race it. The
    // service thread itself is the only writer and reads sockets_ freely.
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::unique_ptr<NetCommand>> cmdQueue_;
    bool running_ = false;

    std::thread thread_;
    std::atomic<uint32_t> nextSubscriberId_{1};

    // One service per process; the GNS C callback routes through this.
    static NetService* s_instance;
};

} // namespace bro::net
