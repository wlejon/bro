#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "net/link.h"
#include "net/udp_socket.h"

namespace bro::net {

/// Received message from a remote peer.
struct NetworkMessage {
    uint32_t connection;
    std::vector<uint8_t> data;
    int channel = 0;
};

/// Connection statistics snapshot.
struct ConnectionStats {
    float ping = 0.0f;
    float packetLoss = 0.0f;
    float bytesPerSecSent = 0.0f;
    float bytesPerSecRecv = 0.0f;
    std::string address;  // the peer's
};

/// A worse network than there is, for one connection, in both directions.
struct SimulatedNetwork {
    float loss = 0;  // 0..1
    Micros delayLeast = 0, delayMost = 0;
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
        Simulate,      // conn, simulated
        CloseHost,
    };
    Type type;
    uint32_t subscriberId = 0;
    uint16_t port = 0;
    uint32_t connection = 0;
    int reason = 0;
    SendOptions send;                             // Send/Broadcast
    SimulatedNetwork simulated;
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
    int channel = 0;   // Message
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
    void simulate(uint32_t conn, const SimulatedNetwork& network);
    void closeHost();

    /// Drain event queue and fire callbacks. Call once per frame.
    void poll();

    /// True if events are queued for the next poll(). Call from the
    /// subscriber's own thread (the queue consumer).
    bool hasQueuedEvents() const { return !events_.empty(); }

    /// As they were a moment ago. False when there is no such connection.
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
// NetService — the connections, on a thread of their own.
//
// Subscribers are created and destroyed by the JS bindings as contexts come
// and go. The thread sleeps until a datagram, a command or a connection's own
// time comes; with no connections it does not wake at all.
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
    /// service thread will close the connections it owns and free the
    /// subscriber asynchronously. Safe to call from any thread, but do not
    /// call poll() on the subscriber after this.
    void destroySubscriber(NetSubscriber* sub);

    bool getConnectionStats(uint32_t conn, ConnectionStats& out) const;

private:
    friend class NetSubscriber;
    struct Endpoint;
    struct Connection;

    void postCommand(NetCommand* cmd);

    // --- The service thread's ---
    void threadMain();
    void handleCommand(NetCommand& cmd);
    void postEventTo(uint32_t subscriberId, NetEvent* ev);
    void flushOverflow();

    void host(uint32_t subscriberId, uint16_t port);
    void connect(uint32_t subscriberId, const std::string& address);
    Connection& addConnection(Endpoint& endpoint, const NetAddress& peer, uint32_t owner);
    void closeOwned(uint32_t subscriberId);
    void receiveAll(Endpoint& endpoint, Micros now);
    void arrived(Endpoint& endpoint, const NetAddress& from, std::span<uint8_t> datagram, Micros now);
    void greet(Endpoint& endpoint, const NetAddress& from, std::span<const uint8_t> datagram, Micros now);
    void take(Connection& c, const NetAddress& from, std::span<uint8_t> datagram, Micros now);
    void send(Connection& c, std::span<const uint8_t> datagram, Micros now);
    bool delayed(Connection& c, const NetAddress& from, bool out, std::span<const uint8_t> datagram, Micros now);
    void releaseDelayed(Micros now);
    void deliver(Connection& c);
    void dial(Connection& c, Micros now);
    void pump(Connection& c, Micros now);
    void forget(Micros now);
    void publish(Micros now);
    Micros nextWake(Micros now) const;

    std::unordered_map<uint32_t, NetSubscriber*> subscribers_;  // by id
    std::vector<std::unique_ptr<Endpoint>> endpoints_;
    std::unordered_map<uint32_t, std::unique_ptr<Connection>> connections_;  // by id
    struct Delayed {
        uint32_t connection;
        bool out;
        NetAddress from;
        std::vector<uint8_t> datagram;
    };
    std::multimap<Micros, Delayed> delayed_;
    Micros publishedAt_ = 0;
    bool dirty_ = false;  // the published numbers are out of date

    // --- Shared ---
    std::mutex m_;  // guards the commands and running_
    std::deque<std::unique_ptr<NetCommand>> cmdQueue_;
    bool running_ = true;
    mutable std::mutex statsMutex_;
    std::unordered_map<uint32_t, ConnectionStats> stats_;

    NetWaiter waiter_;
    std::atomic<uint32_t> nextSubscriberId_{1};
    std::thread thread_;  // last: it uses the rest
};

} // namespace bro::net
