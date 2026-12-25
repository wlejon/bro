#pragma once
// Finds a way to a peer through whatever lies between (RFC 8445), as
// candidates trickle in (RFC 8838), and keeps asking whether the peer still
// wants to be sent to (RFC 7675).
//
// One component, one UDP socket. The agent has neither that socket nor a clock:
// the owner says what time it is, hands it the datagrams that arrive and sends
// the ones it is given. It sends only to the servers in its configuration, to
// the candidates it is told, and to an address that proved with this agent's
// password that it is the peer.
//
// The callbacks run inside the calls below. They may call the agent again, but
// must not destroy it.

#include "net/rtc/transport/ice_candidate.h"
#include "net/rtc/transport/turn_client.h"

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bro::net::rtc {

struct IceServer {
    NetAddress address;
    bool turn = false;
    std::string user, password;  // of TURN
    // For the owner, who then gives the agent a stand-in for the address.
    ServerWay way = ServerWay::Udp;
    std::string host;            // the name a certificate must be for
};

struct IceCredentials {
    std::string ufrag, password;
    bool operator==(const IceCredentials&) const = default;
    static IceCredentials make();
    /// Whether the characters and lengths are those allowed.
    bool valid() const;
};

struct IceConfig {
    std::vector<NetAddress> hosts;  // this machine's, each with the socket's port, best first
    std::vector<IceServer> servers;
    IceCredentials local;         // as a description has told them; made here when empty
    bool controlling = false;    // the one that offers, usually
    bool relayOnly = false;       // the peer never sees an address of ours
    bool allowLoopback = false;   // candidates on this machine
};

enum class IceState : uint8_t { New, Checking, Connected, Disconnected, Failed, Closed };
enum class IceGathering : uint8_t { New, Gathering, Complete };

class IceAgent {
public:
    struct Callbacks {
        std::function<void(const NetAddress& to, ByteView)> send;
        std::function<void(ByteView)> data;  // what is not STUN, from the peer
        std::function<void(const Candidate&)> candidate;
        std::function<void(IceGathering)> gathering;
        std::function<void(IceState)> state;
        /// A candidate has an mDNS name. Answer with resolved(), or not at all.
        std::function<void(const std::string& name)> resolve;
    };

    IceAgent(IceConfig config, Callbacks callbacks);

    // --- The app's side ---

    const IceCredentials& local() const { return local_; }
    void gather(Micros now);
    /// The peer's, from its description. After a restart(), the new ones.
    bool setRemote(const IceCredentials& remote, Micros now);
    /// May come before setRemote(). False when the candidate is of no use.
    bool addRemote(const Candidate& candidate, Micros now);
    void resolved(const std::string& name, const std::vector<NetAddress>& addresses, Micros now);
    void endOfRemote(Micros now);  // no more candidates will come
    /// New credentials and new candidates. The way there was serves until the
    /// new one is found. Both ends restart; setRemote() then says with whom.
    /// `local` are the new credentials, when a description has told them.
    void restart(Micros now, const IceCredentials* local = nullptr);
    /// The way there was led to somebody else: it serves no longer.
    void forgetRoute(Micros now);
    void setControlling(bool controlling);
    /// False when there is no way to the peer now.
    bool send(ByteView data);
    void close(Micros now);

    IceState state() const { return state_; }
    IceGathering gathering() const { return gathering_; }
    bool controlling() const { return controlling_; }
    const std::vector<Candidate>& localCandidates() const { return candidates_; }
    struct Selected {
        NetAddress remote;
        bool relayed = false;  // through our TURN server
        Micros rtt = 0;
        // What the other end's address was told, or found, to be.
        Candidate::Type type = Candidate::Type::PeerReflexive;
        uint32_t priority = 0;
        std::string ufrag;  // the other end's
        // Since it was chosen: the questions on it, and their answers.
        uint64_t questions = 0, answers = 0;
        Micros rttInAll = 0;
    };
    std::optional<Selected> selected() const;

    // --- The network's side ---

    void receive(const NetAddress& from, ByteView datagram, Micros now);
    /// The connection to a TURN server that is not over UDP has ended.
    void serverLost(const NetAddress& address, Micros now);
    /// This machine has other addresses than before, or none. The new ones are
    /// told and the servers asked again. The route is asked on at once: a peer
    /// that hears it come from elsewhere follows, without any signalling.
    void setHosts(std::vector<NetAddress> hosts, Micros now);
    void tick(Micros now);
    /// When tick() has something to do, if nothing arrives before.
    Micros wake() const;

private:
    // What a datagram leaves through: 0 is the socket, i + 1 the relay of
    // server i. (Every host candidate is the one socket.)
    using Base = int;

    struct Server {
        IceServer config;
        std::optional<StunId> asked;
        std::optional<Resend> resend;
        Micros refreshAt = 0;  // keeps the NAT's mapping until there is a way
        std::unique_ptr<TurnClient> turn;
        bool done = false;
        bool relayTold = false;
        bool again = false;  // it gave us an address once, so it is worth another try
    };
    struct Remote {
        NetAddress address;
        uint32_t priority;
        Candidate::Type type;
    };
    struct Asked {
        StunId id;
        Micros at;
        bool nominating;
        bool controlling;
    };
    struct Pair {
        enum class State : uint8_t { Waiting, Asking, Valid, Failed } state = State::Waiting;
        Base base = 0;
        NetAddress remote;
        uint32_t remotePriority = 0;
        bool direct = false;      // the peer's own address, not a server's
        bool triggered = false;   // the peer has asked, so ask it ahead of the others
        bool nominated = false;   // by the peer
        bool nominating = false;  // by us, not answered yet
        std::vector<Asked> asked;  // the last few
        ByteBuffer request;
        Resend resend{0};
        Micros lastSentAt = 0;
        Micros answeredAt = 0;  // 0 when never
        Micros rtt = 0;
    };
    struct Route {
        Base base = 0;
        NetAddress remote;
        uint64_t priority = 0;
        IceCredentials local, theirs;
        std::vector<StunId> asked;
        std::vector<Micros> askedAt;  // beside `asked`
        Micros answeredAt = 0;
        Micros askAt = 0;
        Micros heardAt = 0;
        Micros rtt = 0;
        uint64_t questions = 0, answers = 0;
        Micros rttInAll = 0;
    };
    struct Early {  // a check that came before the peer's credentials did
        Base base;
        NetAddress from;
        uint32_t priority;
        bool nominated;
        std::string ufrag;
    };

    // ice_gathering.cpp
    void startServer(size_t index, Micros now);
    void askServer(Server& server, Micros now);
    void tickServers(Micros now);
    void watchRelay(size_t index, Micros now);
    void tellReflexive(const NetAddress& mapped, Micros now);
    void tell(Candidate::Type type, const NetAddress& address, uint16_t preference, const NetAddress* related,
              const std::string& foundationOf);
    void checkGathered();
    void tellHosts();
    void gatherMore(Micros now);
    void gatheringAgain();
    bool fromServer(const NetAddress& from, ByteView datagram, Micros now);

    // ice_agent.cpp
    void take(Base base, const NetAddress& from, ByteView datagram, Micros now);
    void onRequest(Base base, const NetAddress& from, const StunMessage& m, Micros now);
    void onAnswer(Base base, const NetAddress& from, const StunMessage& m, Micros now);
    void answer(Base base, const NetAddress& to, const StunMessage& request, const std::string& password, int error);
    void sendOn(Base base, const NetAddress& to, ByteView datagram);
    void addAddress(const NetAddress& address, uint32_t priority, Candidate::Type type, Micros now);
    void makePairs(const Remote& remote, Micros now);
    Pair* addPair(Base base, const Remote& remote, Micros now);
    Pair* findPair(Base base, const NetAddress& remote);
    bool usable(const NetAddress& address) const;
    uint64_t priorityOf(const Pair& pair) const;
    bool ready(const Pair& pair) const;
    void check(Pair& pair, bool nominate, Micros now);
    void runChecks(Micros now);
    const Pair* bestValid() const;
    void nominate(Micros now);
    Micros nominateAt() const;
    void heardFrom(Pair& pair, bool nominated, Micros now);
    void follow(Pair& pair, Micros now);
    void select(Pair& pair, Micros now);
    bool onRoute(const Pair& pair) const;
    const Pair* wayInstead() const;
    Micros leaveAt() const;
    void leaveRoute(Micros now);
    void keepConsent(Micros now);
    void lookForFailure(Micros now);
    void switchRole(bool controlling);
    void setState(IceState state);
    void setWake(Micros now);
    void flush();

    IceConfig config_;
    Callbacks callbacks_;
    IceCredentials local_;
    std::optional<IceCredentials> remote_;
    uint64_t tieBreaker_ = 0;
    bool controlling_ = false;
    IceState state_ = IceState::New;
    IceGathering gathering_ = IceGathering::New;

    std::vector<Server> servers_;
    std::vector<Candidate> candidates_;

    std::vector<Remote> remotes_;
    std::vector<Candidate> waiting_;  // for the credentials
    std::vector<Candidate> named_;    // for the address of their name
    std::vector<Early> early_;
    bool remoteEnd_ = false;
    std::deque<Pair> pairs_;  // a deque, so that adding one moves none
    std::optional<Route> route_;
    bool settled_ = false;  // the route is of this generation, and good
    // Until the route answers a question asked after them; 0 when there is none.
    Micros doubtAt_ = 0;  // the peer was heard elsewhere
    Micros movedAt_ = 0;  // this machine has other addresses
    Micros paceAt_ = 0;
    Micros firstValidAt_ = 0;
    Micros failBy_ = 0;
    Micros wake_ = 0;
    Micros now_ = 0;  // of the call being made

    std::deque<std::function<void()>> events_;  // callbacks to make once nothing is half done
    bool flushing_ = false;
};

}  // namespace bro::net::rtc
