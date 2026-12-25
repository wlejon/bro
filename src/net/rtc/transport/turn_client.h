#pragma once
// An address on a TURN server (RFC 8656), over UDP, and the datagrams through
// it. No socket and no clock: the owner passes both in.

#include "net/link.h"
#include "net/rtc/transport/stun.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace bro::net::rtc {

/// When a request is sent again, and when it is given up.
struct Resend {
    static constexpr Micros kFirst = 500'000;
    static constexpr int kMost = 7;
    Micros at = 0;
    Micros wait = kFirst;
    int sent = 1;

    explicit Resend(Micros now) : at(now + kFirst) {}
    /// Counts one more. False when there have been enough.
    bool again(Micros now) {
        if (sent >= kMost) return false;
        ++sent;
        wait = wait < 8'000'000 ? wait * 2 : wait;
        at = now + wait;
        return true;
    }
};

/// What carries the messages to a server.
enum class ServerWay : uint8_t { Udp, Tcp, Tls };

class TurnClient {
public:
    enum class State : uint8_t { Idle, Allocating, Ready, Failed, Closed };
    enum class Permission : uint8_t { None, Asked, Granted, Refused };

    struct Callbacks {
        std::function<void(ByteView)> send;  // to the server
        std::function<void(const NetAddress& peer, ByteView)> data;
    };

    TurnClient(std::string user, std::string password, Callbacks callbacks);

    void start(Micros now);
    /// What came from the server's address.
    void receive(ByteView datagram, Micros now);
    void tick(Micros now);
    Micros wake() const;
    /// Asks whether the server still has the address for us: this machine may
    /// come to it from elsewhere now. Failed when it has not.
    void confirm(Micros now);
    void close(Micros now);  // gives the address back
    /// The connection to the server is gone, and the address with it.
    void lost();

    State state() const { return state_; }
    const NetAddress& relayed() const { return relayed_; }  // once Ready
    const std::optional<NetAddress>& mapped() const { return mapped_; }

    /// Asks the server to let `peer` through, and keeps it so.
    void permit(const NetAddress& peer, Micros now);
    Permission permission(const NetAddress& peer) const;
    /// Gives `peer` a channel, whose datagrams have 4 bytes of header.
    void bindChannel(const NetAddress& peer, Micros now);
    void send(const NetAddress& peer, ByteView data);

private:
    struct Request {
        StunMethod method;
        StunId id;
        NetAddress peer;
        uint16_t channel;
        uint32_t lifetime;
        int refusals;  // for its credentials
        bool signed_;
        ByteBuffer bytes;
        Resend resend;
    };
    struct Peer {
        NetAddress address;
        Permission permission = Permission::None;
        Micros permitAt = 0;
        uint16_t channel = 0;  // 0 when there is none
        bool bound = false;
        Micros bindAt = 0;
    };

    void ask(StunMethod method, const NetAddress& peer, uint16_t channel, uint32_t lifetime, int refusals, Micros now);
    void answered(const Request& request, const StunMessage& answer, Micros now);
    void refused(const Request& request, const StunMessage* answer, Micros now);
    Peer* find(const NetAddress& peer);
    const Peer* find(const NetAddress& peer) const;

    std::string user_, password_, realm_, nonce_;
    std::array<uint8_t, 16> key_{};
    bool haveKey_ = false;
    Callbacks callbacks_;
    State state_ = State::Idle;
    NetAddress relayed_;
    std::optional<NetAddress> mapped_;
    Micros refreshAt_ = 0;
    std::vector<Request> requests_;
    std::vector<Peer> peers_;
    uint16_t nextChannel_ = 0x4000;
};

}  // namespace bro::net::rtc
