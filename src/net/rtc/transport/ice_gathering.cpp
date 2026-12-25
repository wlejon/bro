// The agent's own candidates: its hosts, what its servers see it as, and the
// addresses it has on TURN servers.

#include "net/rtc/transport/ice_agent.h"

#include <algorithm>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kKeepMapping = 15'000'000;  // a NAT may forget one after 30 s

std::string foundationFrom(const std::string& text) {
    uint32_t h = 2166136261u;
    for (const char c : text) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
    return std::to_string(h);
}

}  // namespace

void IceAgent::gather(Micros now) {
    if (gathering_ != IceGathering::New || state_ == IceState::Closed) return;
    now_ = now;
    gathering_ = IceGathering::Gathering;
    events_.push_back([this] { if (callbacks_.gathering) callbacks_.gathering(IceGathering::Gathering); });
    if (servers_.empty()) {
        servers_.reserve(config_.servers.size());
        for (const IceServer& s : config_.servers) {
            Server server;
            server.config = s;
            servers_.push_back(std::move(server));
        }
    }
    tellHosts();
    for (size_t i = 0; i < servers_.size(); ++i) startServer(i, now);
    checkGathered();
    setWake(now);
    flush();
}

void IceAgent::tellHosts() {
    if (config_.relayOnly) return;
    uint16_t preference = 65535;
    for (const NetAddress& host : config_.hosts) {
        const NetAddress* const none = nullptr;
        tell(Candidate::Type::Host, host, preference--, none, hostOf(host));
    }
}

void IceAgent::gatheringAgain() {
    if (gathering_ != IceGathering::Complete) return;
    gathering_ = IceGathering::Gathering;
    events_.push_back([this] { if (callbacks_.gathering) callbacks_.gathering(IceGathering::Gathering); });
}

// With other hosts than before, in the same generation.
void IceAgent::gatherMore(Micros now) {
    if (gathering_ == IceGathering::New) return;  // gather() will
    gatheringAgain();
    tellHosts();
    for (size_t i = 0; i < servers_.size(); ++i) {
        Server& s = servers_[i];
        // An address on a relay may still be ours, from a network that stays.
        if (s.turn && s.turn->state() == TurnClient::State::Ready) s.turn->confirm(now);
        else startServer(i, now);
    }
    checkGathered();
}

void IceAgent::startServer(size_t index, Micros now) {
    Server& s = servers_[index];
    if (!s.config.turn) {
        s.done = config_.relayOnly;
        if (!s.done) {
            s.asked.reset();
            askServer(s, now);
        }
        return;
    }
    if (!s.turn) {
        TurnClient::Callbacks callbacks;
        callbacks.send = [this, to = s.config.address](ByteView d) { callbacks_.send(to, d); };
        callbacks.data = [this, base = static_cast<Base>(index) + 1](const NetAddress& peer, ByteView d) {
            take(base, peer, d, now_);
        };
        s.turn = std::make_unique<TurnClient>(s.config.user, s.config.password, std::move(callbacks));
    }
    s.relayTold = false;
    s.done = false;
    s.turn->start(now);  // unless it has its address already
    watchRelay(index, now);
}

void IceAgent::askServer(Server& s, Micros now) {
    if (!s.asked) {
        s.asked = randomStunId();
        s.resend.emplace(now);
    }
    callbacks_.send(s.config.address, StunWriter(StunClass::Request, StunMethod::Binding, *s.asked).finish());
}

void IceAgent::tickServers(Micros now) {
    for (size_t i = 0; i < servers_.size(); ++i) {
        Server& s = servers_[i];
        if (s.turn) {
            s.turn->tick(now);
            watchRelay(i, now);
            continue;
        }
        if (s.resend && now >= s.resend->at) {
            if (s.resend->again(now)) {
                askServer(s, now);
            } else {
                s.asked.reset();
                s.resend.reset();
                s.done = true;
                checkGathered();
            }
        }
        if (s.refreshAt && now >= s.refreshAt) {
            s.refreshAt = 0;
            if (!route_) askServer(s, now);
        }
    }
}

bool IceAgent::fromServer(const NetAddress& from, ByteView datagram, Micros now) {
    for (size_t i = 0; i < servers_.size(); ++i) {
        Server& s = servers_[i];
        if (s.config.address != from) continue;
        if (s.turn) {
            s.turn->receive(datagram, now);
            watchRelay(i, now);
            return true;
        }
        if (!s.asked) continue;
        const auto m = StunMessage::parse(datagram);
        if (!m || m->id() != *s.asked || m->method() != StunMethod::Binding || m->kind() == StunClass::Request) continue;
        s.asked.reset();
        s.resend.reset();
        s.done = true;
        if (m->kind() == StunClass::Success) {
            s.refreshAt = now + kKeepMapping;
            if (const auto mapped = m->mapped()) tellReflexive(*mapped, now);
        }
        checkGathered();
        return true;
    }
    return false;
}

void IceAgent::serverLost(const NetAddress& address, Micros now) {
    if (state_ == IceState::Closed) return;
    now_ = now;
    for (size_t i = 0; i < servers_.size(); ++i) {
        if (!servers_[i].turn || servers_[i].config.address != address) continue;
        servers_[i].turn->lost();
        watchRelay(i, now);
    }
    setWake(now);
    flush();
}

void IceAgent::watchRelay(size_t index, Micros now) {
    Server& s = servers_[index];
    const Base base = static_cast<Base>(index) + 1;
    if (s.turn->state() == TurnClient::State::Ready && !s.relayTold) {
        s.relayTold = true;
        s.done = true;
        s.again = true;
        // Those of an address it had before, with their permissions.
        std::erase_if(pairs_, [base](const Pair& p) { return p.base == base; });
        const auto mapped = s.turn->mapped();
        if (mapped) tellReflexive(*mapped, now);
        tell(Candidate::Type::Relayed, s.turn->relayed(), static_cast<uint16_t>(65535 - index),
             mapped ? &*mapped : nullptr, s.config.address.toString());
        if (remote_)
            for (const Remote& r : remotes_) addPair(base, r, now);
        checkGathered();
    } else if (s.turn->state() == TurnClient::State::Failed && (!s.done || s.relayTold)) {
        s.done = true;
        s.relayTold = false;
        for (Pair& p : pairs_) {
            if (p.base != base) continue;
            p.state = Pair::State::Failed;
            p.nominating = p.triggered = false;
        }
        if (route_ && route_->base == base) {
            route_.reset();
            settled_ = false;
            firstValidAt_ = 0;
            failBy_ = std::max(failBy_, now + 15'000'000);
            for (Pair& p : pairs_)
                if (p.base != base && !p.nominating) p.state = Pair::State::Waiting;
            setState(IceState::Checking);
        }
        if (std::exchange(s.again, false)) {
            gatheringAgain();
            startServer(index, now);
        }
        checkGathered();
    }
}

void IceAgent::tellReflexive(const NetAddress& mapped, Micros) {
    if (config_.relayOnly || mapped.port == 0) return;
    // Seen as what it is: there is no NAT.
    if (std::find(config_.hosts.begin(), config_.hosts.end(), mapped) != config_.hosts.end()) return;
    tell(Candidate::Type::ServerReflexive, mapped, 65535, config_.hosts.empty() ? nullptr : &config_.hosts.front(),
         "server");
}

void IceAgent::tell(Candidate::Type type, const NetAddress& address, uint16_t preference, const NetAddress* related,
                    const std::string& foundationOf) {
    Candidate c;
    c.host = hostOf(address);
    c.port = address.port;
    c.type = type;
    for (const Candidate& told : candidates_)
        if (told.host == c.host && told.port == c.port && told.type == c.type) return;
    c.foundation = foundationFrom(std::string(iceTypeName(type)) + " " + foundationOf);
    c.priority = icePriority(type, preference);
    if (type != Candidate::Type::Host) {
        const bool show = related && !config_.relayOnly;
        c.relatedHost = show ? hostOf(*related) : "0.0.0.0";
        c.relatedPort = show ? related->port : uint16_t{0};
    }
    c.ufrag = local_.ufrag;
    candidates_.push_back(c);
    events_.push_back([this, c] { if (callbacks_.candidate) callbacks_.candidate(c); });
}

void IceAgent::checkGathered() {
    if (gathering_ != IceGathering::Gathering) return;
    if (!std::all_of(servers_.begin(), servers_.end(), [](const Server& s) { return s.done; })) return;
    gathering_ = IceGathering::Complete;
    events_.push_back([this] { if (callbacks_.gathering) callbacks_.gathering(IceGathering::Complete); });
}

}  // namespace bro::net::rtc
