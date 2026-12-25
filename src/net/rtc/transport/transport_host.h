#pragma once
// A thread that gives PeerTransports what they lack: a UDP socket each, the
// time, and a call when their time has come. It sleeps in between.

#include "net/rtc/transport/address_watch.h"
#include "net/rtc/transport/peer_transport.h"
#include "net/rtc/transport/server_stream.h"
#include "net/udp_socket.h"

#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace bro::net::rtc {

/// The addresses of this machine that a peer might reach, with `port`, those
/// to try first in front. No loopback, no link-local ones.
std::vector<NetAddress> localAddresses(uint16_t port);

class TransportHost {
public:
    /// What runs on the thread beside a transport: the session above it.
    struct Session {
        virtual ~Session() = default;
        virtual void tick(Micros now) = 0;
        virtual Micros wake() const = 0;  // the largest number when never
    };

    /// One transport, its socket and its session. All of it belongs to the
    /// thread: touch it only in post() and in the callbacks.
    struct Peer {
        std::unique_ptr<PeerTransport> transport;
        std::unique_ptr<Session> session;  // may be null

    private:
        friend class TransportHost;
        std::unique_ptr<UdpSocket> socket;
        struct Stream {  // to a TURN server that is not over UDP
            IceServer server;  // with its real address
            std::unique_ptr<ServerStream> stream;
        };
        std::vector<Stream> streams;
        std::vector<NetAddress> hosts;  // this machine's, as last seen
        bool follows = false;           // they are what the transport goes by
        bool gone = false;
    };

    TransportHost();
    ~TransportHost();  // closes the transports
    TransportHost(const TransportHost&) = delete;
    TransportHost& operator=(const TransportHost&) = delete;

    /// Runs `work` on the thread, in the order of the calls. From any thread.
    void post(std::function<void(Micros now)> work);

    // --- On the thread ---

    /// Opens a socket and makes a transport on it. `callbacks.send` is filled
    /// in here, and so are the hosts of `config` when it has none; they then
    /// follow this machine to other networks. Null when there is no socket to
    /// be had.
    Peer* add(TransportConfig config, PeerTransport::Callbacks callbacks, uint16_t port = 0);
    /// Closes it. The peer is freed once nothing on the thread is using it.
    void remove(Peer* peer);

    static Micros now();  // the clock of all of this

private:
    void run();
    void receive(Peer& peer);
    void send(Peer& peer, const NetAddress& to, ByteView datagram);
    void open(Peer& peer, size_t stream);
    void lookAtAddresses();

    std::mutex mutex_;  // guards the two below
    std::vector<std::function<void(Micros)>> work_;
    bool running_ = true;

    NetWaiter waiter_;
    AddressWatch watch_{waiter_};
    std::vector<std::unique_ptr<Peer>> peers_;
    std::vector<uint8_t> buffer_;
    std::thread thread_;  // last: it uses the rest
};

}  // namespace bro::net::rtc
