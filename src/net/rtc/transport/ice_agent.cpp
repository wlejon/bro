#include "net/rtc/transport/ice_agent.h"

#include "net/crypto.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kMillisecond = 1'000;
constexpr Micros kSecond = 1'000'000;
constexpr Micros kPace = 50 * kMillisecond;  // between two checks
constexpr Micros kSearchFor = 30 * kSecond;
constexpr Micros kSearchAfterNews = 15 * kSecond;
constexpr Micros kConsentLasts = 30 * kSecond;
constexpr Micros kConsentRetry = 1 * kSecond;
constexpr Micros kUneasyAfter = 8 * kSecond;  // without an answer
constexpr Micros kQuietRoute = 3 * kSecond;
constexpr Micros kUneasyAfterMove = 2 * kSecond;
constexpr Micros kDoubtFor = 1'500 * kMillisecond;  // two questions on the route, and round trips
constexpr size_t kMostRemotes = 64;
constexpr size_t kMostPairs = 160;
constexpr size_t kMostAsked = 6;
constexpr size_t kMostEarly = 16;
constexpr size_t kMostAddressesOfName = 4;
constexpr Micros kNever = std::numeric_limits<Micros>::max();

bool iceText(const std::string& text, size_t least) {
    return text.size() >= least && text.size() <= 256 && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' || c == '/';
    });
}

std::string randomText(size_t size) {
    static constexpr char kChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<uint8_t> bytes(size);
    randomBytes(bytes);
    std::string text;
    for (const uint8_t b : bytes) text.push_back(kChars[b & 63]);
    return text;
}

ByteView keyOf(const std::string& password) { return wire::view(password); }

}  // namespace

IceCredentials IceCredentials::make() { return {randomText(8), randomText(24)}; }
bool IceCredentials::valid() const { return iceText(ufrag, 4) && iceText(password, 22); }

IceAgent::IceAgent(IceConfig config, Callbacks callbacks)
    : config_(std::move(config)), callbacks_(std::move(callbacks)),
      local_(config_.local.valid() ? config_.local : IceCredentials::make()),
      controlling_(config_.controlling), wake_(kNever) {
    std::array<uint8_t, 8> random;
    randomBytes(random);
    tieBreaker_ = wire::get64(random.data());
}

// --- The peer's candidates ---

bool IceAgent::setRemote(const IceCredentials& remote, Micros now) {
    if (!remote.valid() || state_ == IceState::Closed) return false;
    if (remote_) return *remote_ == remote;
    now_ = now;
    remote_ = remote;
    failBy_ = now + kSearchFor;
    if (!route_) setState(IceState::Checking);
    for (const Early& e : std::exchange(early_, {})) {
        if (e.ufrag != remote.ufrag) continue;
        addAddress(e.from, e.priority, Candidate::Type::PeerReflexive, now);
        if (Pair* const p = findPair(e.base, e.from)) heardFrom(*p, e.nominated, now);
    }
    for (const Candidate& c : std::exchange(waiting_, {})) addRemote(c, now);
    setWake(now);
    flush();
    return true;
}

bool IceAgent::addRemote(const Candidate& c, Micros now) {
    if (state_ == IceState::Closed || !c.udp || c.component != 1) return false;
    now_ = now;
    if (!remote_) {
        if (waiting_.size() >= kMostRemotes) return false;
        waiting_.push_back(c);
        return true;
    }
    if (!c.ufrag.empty() && c.ufrag != remote_->ufrag) return false;
    if (c.isName()) {
        if (named_.size() >= kMostRemotes || c.port == 0) return false;
        named_.push_back(c);
        events_.push_back([this, name = c.host] { if (callbacks_.resolve) callbacks_.resolve(name); });
    } else {
        const auto address = c.address();
        if (!address || !usable(*address)) return false;
        addAddress(*address, c.priority, c.type, now);
    }
    setWake(now);
    flush();
    return true;
}

void IceAgent::resolved(const std::string& name, const std::vector<NetAddress>& addresses, Micros now) {
    if (state_ == IceState::Closed) return;
    now_ = now;
    std::vector<Candidate> found;
    std::erase_if(named_, [&](const Candidate& c) {
        if (c.host != name) return false;
        found.push_back(c);
        return true;
    });
    for (const Candidate& c : found) {
        for (size_t i = 0; i < std::min(addresses.size(), kMostAddressesOfName); ++i) {
            NetAddress a = addresses[i];
            a.port = c.port;
            if (usable(a)) addAddress(a, c.priority, c.type, now);
        }
    }
    setWake(now);
    flush();
}

void IceAgent::endOfRemote(Micros now) {
    remoteEnd_ = true;
    setWake(now);
}

// What a candidate may not make this machine send to.
bool IceAgent::usable(const NetAddress& a) const {
    if (a.port == 0) return false;
    if (isIpv4(a)) {
        const uint8_t first = a.ip[12];
        if (first == 0 || first >= 224 || (first == 127 && !config_.allowLoopback)) return false;
    } else {
        if (a.ip[0] == 0xFF) return false;                                             // multicast
        if (a.ip[0] == 0xFE && (a.ip[1] & 0xC0) == 0x80 && a.scope == 0) return false;  // link-local, on no known link
        if (std::all_of(a.ip.begin(), a.ip.begin() + 15, [](uint8_t b) { return b == 0; }) &&
            (a.ip[15] != 1 || !config_.allowLoopback))
            return false;
    }
    if (std::find(config_.hosts.begin(), config_.hosts.end(), a) != config_.hosts.end()) return false;
    return std::none_of(config_.servers.begin(), config_.servers.end(),
                        [&](const IceServer& s) { return s.address == a; });
}

void IceAgent::addAddress(const NetAddress& address, uint32_t priority, Candidate::Type type, Micros now) {
    for (Remote& r : remotes_) {
        if (r.address != address) continue;
        if (r.type == Candidate::Type::PeerReflexive && type != r.type) {
            // It was found out before it was told of.
            r.type = type;
            r.priority = priority;
            for (Pair& p : pairs_) {
                if (p.remote != address) continue;
                p.remotePriority = priority;
                p.direct = type == Candidate::Type::Host;
            }
        }
        return;
    }
    if (remotes_.size() >= kMostRemotes) return;
    remotes_.push_back({address, priority, type});
    failBy_ = std::max(failBy_, now + kSearchAfterNews);
    makePairs(remotes_.back(), now);
}

void IceAgent::makePairs(const Remote& remote, Micros now) {
    if (!config_.relayOnly) addPair(0, remote, now);
    for (size_t i = 0; i < servers_.size(); ++i)
        if (servers_[i].turn && servers_[i].turn->state() == TurnClient::State::Ready)
            addPair(static_cast<Base>(i) + 1, remote, now);
}

IceAgent::Pair* IceAgent::findPair(Base base, const NetAddress& remote) {
    for (Pair& p : pairs_)
        if (p.base == base && p.remote == remote) return &p;
    return nullptr;
}

IceAgent::Pair* IceAgent::addPair(Base base, const Remote& remote, Micros now) {
    if (Pair* const p = findPair(base, remote.address)) return p;
    if (pairs_.size() >= kMostPairs) return nullptr;
    Pair& p = pairs_.emplace_back();
    p.base = base;
    p.remote = remote.address;
    p.remotePriority = remote.priority;
    p.direct = remote.type == Candidate::Type::Host || remote.type == Candidate::Type::PeerReflexive;
    if (base != 0) servers_[static_cast<size_t>(base) - 1].turn->permit(remote.address, now);
    if (!route_ && (state_ == IceState::New || state_ == IceState::Failed)) setState(IceState::Checking);
    return &p;
}

uint64_t IceAgent::priorityOf(const Pair& p) const {
    const uint64_t ours = p.base == 0 ? icePriority(Candidate::Type::Host, 65535)
                                      : icePriority(Candidate::Type::Relayed, static_cast<uint16_t>(65536 - p.base));
    const uint64_t theirs = p.remotePriority;
    const uint64_t g = controlling_ ? ours : theirs, d = controlling_ ? theirs : ours;
    return (std::min(g, d) << 32) + 2 * std::max(g, d) + (g > d ? 1 : 0);
}

// --- Datagrams ---

void IceAgent::sendOn(Base base, const NetAddress& to, ByteView datagram) {
    if (base == 0) callbacks_.send(to, datagram);
    else servers_[static_cast<size_t>(base) - 1].turn->send(to, datagram);
}

bool IceAgent::send(ByteView data) {
    if (!route_ || state_ == IceState::Closed) return false;
    sendOn(route_->base, route_->remote, data);
    return true;
}

void IceAgent::receive(const NetAddress& from, ByteView datagram, Micros now) {
    if (state_ == IceState::Closed) return;
    now_ = now;
    if (!fromServer(from, datagram, now) && !config_.relayOnly) take(0, from, datagram, now);
    setWake(now);
    flush();
}

void IceAgent::take(Base base, const NetAddress& from, ByteView datagram, Micros now) {
    if (state_ == IceState::Closed) return;
    const bool chosen = route_ && route_->base == base && route_->remote == from;
    if (StunMessage::looksLike(datagram)) {
        const auto m = StunMessage::parse(datagram);
        if (!m || m->method() != StunMethod::Binding) return;
        if (m->kind() == StunClass::Request) onRequest(base, from, *m, now);
        else if (m->kind() != StunClass::Indication) onAnswer(base, from, *m, now);
        return;
    }
    if (chosen) {
        route_->heardAt = now;
    } else {
        // Only from where an answer came to a check of ours. A request alone
        // may be one that somebody caught and sent again.
        const Pair* const p = findPair(base, from);
        if (!p || p->answeredAt == 0) return;
    }
    if (callbacks_.data) callbacks_.data(datagram);
}

void IceAgent::answer(Base base, const NetAddress& to, const StunMessage& request, const std::string& password,
                      int error) {
    StunWriter w(error ? StunClass::Error : StunClass::Success, StunMethod::Binding, request.id());
    if (error == 0) {
        w.addXorAddress(stun::kXorMappedAddress, to);
    } else {
        w.addError(error, error == 487 ? "Role Conflict" : "Unknown Attribute");
        if (error == 420) {
            ByteBuffer types;
            for (const uint16_t type : request.unknownRequired()) wire::add16(types, type);
            w.add(stun::kUnknownAttributes, ByteView(types));
        }
    }
    sendOn(base, to, w.finish(keyOf(password)));
}

void IceAgent::onRequest(Base base, const NetAddress& from, const StunMessage& m, Micros now) {
    const std::string names = m.text(stun::kUsername);
    const size_t colon = names.find(':');
    if (colon == std::string::npos) return;
    const std::string ours = names.substr(0, colon), theirs = names.substr(colon + 1);

    // After a restart the peer goes on asking on the old route for a while.
    const bool old = ours != local_.ufrag;
    if (old && !(route_ && route_->local.ufrag == ours)) return;
    const std::string password = old ? route_->local.password : local_.password;
    if (!m.verify(keyOf(password))) return;
    if (!m.unknownRequired().empty()) return answer(base, from, m, password, 420);
    if (route_ && route_->base == base && route_->remote == from) route_->heardAt = now;
    if (old) return answer(base, from, m, password, 0);

    const auto priority = m.number32(stun::kPriority);
    if (!priority || from.port == 0) return;
    if (controlling_ && m.has(stun::kIceControlling)) {
        if (tieBreaker_ >= m.number64(stun::kIceControlling).value_or(0)) return answer(base, from, m, password, 487);
        switchRole(false);
    } else if (!controlling_ && m.has(stun::kIceControlled)) {
        if (tieBreaker_ < m.number64(stun::kIceControlled).value_or(0)) return answer(base, from, m, password, 487);
        switchRole(true);
    }
    answer(base, from, m, password, 0);

    const bool nominated = m.has(stun::kUseCandidate);
    if (!remote_ || remote_->ufrag != theirs) {
        for (Early& e : early_) {
            if (e.base != base || e.from != from || e.ufrag != theirs) continue;
            e.nominated = e.nominated || nominated;
            return;
        }
        if (early_.size() < kMostEarly && theirs.size() <= 256) early_.push_back({base, from, *priority, nominated, theirs});
        return;
    }
    addAddress(from, *priority, Candidate::Type::PeerReflexive, now);
    if (Pair* const p = findPair(base, from)) heardFrom(*p, nominated, now);
}

// The peer has proved that it is at the other end of `p`.
void IceAgent::heardFrom(Pair& p, bool nominated, Micros now) {
    if (nominated && !controlling_) p.nominated = true;
    if (settled_ && route_ && !onRoute(p)) {
        // It may have moved there. The route is asked, and this pair too.
        if (doubtAt_ == 0) {
            doubtAt_ = now;
            route_->askAt = std::min(route_->askAt, now);
        }
        if (p.state == Pair::State::Valid && p.answeredAt < doubtAt_) p.triggered = true;
    }
    if (p.state == Pair::State::Valid) {
        if (nominated && !controlling_) follow(p, now);
        return;
    }
    if (p.nominating) return;
    if (p.state == Pair::State::Asking && now - p.lastSentAt < kPace) return;
    p.triggered = true;
    if (!route_ && state_ == IceState::Failed) {
        setState(IceState::Checking);
        failBy_ = now + kSearchAfterNews;
    }
}

void IceAgent::onAnswer(Base base, const NetAddress& from, const StunMessage& m, Micros now) {
    if (route_ && route_->base == base && route_->remote == from) {
        const auto it = std::find(route_->asked.begin(), route_->asked.end(), m.id());
        if (it != route_->asked.end()) {
            if (!m.verify(keyOf(route_->theirs.password))) return;
            if (m.kind() == StunClass::Error) {
                if (m.errorCode() == 487 && route_->local == local_) switchRole(!controlling_);
                return;
            }
            const auto when = route_->askedAt.begin() + (it - route_->asked.begin());
            const Micros askedAt = *when;
            route_->rtt = now - askedAt;
            route_->rttInAll += route_->rtt;
            ++route_->answers;
            route_->answeredAt = route_->heardAt = now;
            if (askedAt < std::max(doubtAt_, movedAt_)) {
                // Of the time before; the later question is still open.
                route_->asked.erase(it);
                route_->askedAt.erase(when);
                return;
            }
            doubtAt_ = movedAt_ = 0;
            route_->asked.clear();
            route_->askedAt.clear();
            route_->askAt = now + 4 * kSecond + static_cast<Micros>(randomId() % (2 * kSecond));
            if (route_->local == local_) settled_ = true;
            setState(IceState::Connected);
            return;
        }
    }
    Pair* const p = findPair(base, from);
    if (!p || !remote_) return;
    const auto it = std::find_if(p->asked.begin(), p->asked.end(), [&](const Asked& a) { return a.id == m.id(); });
    if (it == p->asked.end() || !m.verify(keyOf(remote_->password))) return;
    const Asked asked = *it;
    p->asked.erase(it);
    if (m.kind() == StunClass::Error) {
        p->nominating = false;
        if (m.errorCode() == 487) {
            switchRole(!asked.controlling);
            p->state = Pair::State::Waiting;
            p->triggered = true;
        } else {
            p->state = Pair::State::Failed;
        }
        return;
    }
    p->rtt = now - asked.at;
    p->answeredAt = now;
    p->triggered = false;
    if (firstValidAt_ == 0) firstValidAt_ = now;
    if (controlling_) {
        if (asked.nominating) select(*p, now);
        else if (!p->nominating) p->state = Pair::State::Valid;
    } else {
        p->state = Pair::State::Valid;
        if (p->nominated) follow(*p, now);
    }
}

// --- Checks ---

bool IceAgent::ready(const Pair& p) const {
    return p.base == 0 || servers_[static_cast<size_t>(p.base) - 1].turn->permission(p.remote) ==
                              TurnClient::Permission::Granted;
}

void IceAgent::check(Pair& p, bool nominate, Micros now) {
    const StunId id = randomStunId();
    StunWriter w(StunClass::Request, StunMethod::Binding, id);
    w.add(stun::kUsername, remote_->ufrag + ":" + local_.ufrag);
    w.add32(stun::kPriority, icePriority(Candidate::Type::PeerReflexive, static_cast<uint16_t>(65535 - p.base)));
    w.add64(controlling_ ? stun::kIceControlling : stun::kIceControlled, tieBreaker_);
    if (nominate) w.add(stun::kUseCandidate);
    p.request = w.finish(keyOf(remote_->password));
    if (p.asked.size() >= kMostAsked) p.asked.erase(p.asked.begin());
    p.asked.push_back({id, now, nominate, controlling_});
    p.state = Pair::State::Asking;
    p.nominating = nominate;
    p.triggered = false;
    p.resend = Resend(now);
    p.lastSentAt = now;
    sendOn(p.base, p.remote, p.request);
}

void IceAgent::runChecks(Micros now) {
    Pair* next = nullptr;
    for (Pair& p : pairs_) {
        if (p.base != 0 && p.state == Pair::State::Waiting &&
            servers_[static_cast<size_t>(p.base) - 1].turn->permission(p.remote) == TurnClient::Permission::Refused) {
            p.state = Pair::State::Failed;
            p.triggered = false;
        }
        if (p.state == Pair::State::Asking && now >= p.resend.at) {
            if (p.resend.again(now)) {
                p.lastSentAt = now;
                sendOn(p.base, p.remote, p.request);
            } else {
                p.state = Pair::State::Failed;
                p.nominating = false;
            }
        }
        if (!ready(p) || !(p.triggered || (!settled_ && p.state == Pair::State::Waiting))) continue;
        if (!next || p.triggered > next->triggered ||
            (p.triggered == next->triggered && priorityOf(p) > priorityOf(*next)))
            next = &p;
    }
    if (next && now >= paceAt_) {
        check(*next, false, now);
        paceAt_ = now + kPace;
    }
}

const IceAgent::Pair* IceAgent::bestValid() const {
    const Pair* best = nullptr;
    for (const Pair& p : pairs_)
        if (p.state == Pair::State::Valid && (!best || priorityOf(p) > priorityOf(*best))) best = &p;
    return best;
}

// A way through a relay waits a little for a straight one to turn up.
Micros IceAgent::nominateAt() const {
    if (!controlling_ || settled_ || !remote_) return kNever;
    for (const Pair& p : pairs_)
        if (p.nominating) return kNever;
    const Pair* const best = bestValid();
    if (!best) return kNever;
    const uint64_t priority = priorityOf(*best);
    const bool hope = std::any_of(pairs_.begin(), pairs_.end(), [&](const Pair& p) {
        return (p.state == Pair::State::Waiting || (p.state == Pair::State::Asking && p.resend.sent <= 3)) &&
               priorityOf(p) > priority;
    });
    if (!hope) return firstValidAt_;
    return firstValidAt_ + (best->base != 0 ? 1'000 : best->direct ? 100 : 300) * kMillisecond;
}

void IceAgent::nominate(Micros now) {
    if (now < nominateAt()) return;
    const Pair* const best = bestValid();
    if (Pair* const p = findPair(best->base, best->remote)) check(*p, true, now);
}

// The peer has nominated `p`. When it has more than one, the best of them
// counts, or the one that the peer still uses.
void IceAgent::follow(Pair& p, Micros now) {
    if (settled_ && route_ && route_->local == local_ && priorityOf(p) <= route_->priority &&
        now - route_->heardAt < kQuietRoute)
        return;
    select(p, now);
}

void IceAgent::select(Pair& p, Micros now) {
    p.state = Pair::State::Valid;
    p.nominating = p.triggered = false;
    const bool same = route_ && route_->base == p.base && route_->remote == p.remote && route_->local == local_;
    if (!same) {
        Route r;
        r.base = p.base;
        r.remote = p.remote;
        r.local = local_;
        r.theirs = *remote_;
        r.askAt = now + 1 * kSecond;
        // The check that led here was answered.
        r.rtt = r.rttInAll = p.rtt;
        r.questions = r.answers = 1;
        route_ = std::move(r);
    }
    route_->priority = priorityOf(p);
    route_->answeredAt = route_->heardAt = now;
    settled_ = true;
    doubtAt_ = movedAt_ = 0;
    if (p.base != 0) servers_[static_cast<size_t>(p.base) - 1].turn->bindChannel(p.remote, now);
    setState(IceState::Connected);
}

void IceAgent::switchRole(bool controlling) {
    if (controlling_ == controlling) return;
    controlling_ = controlling;
    for (Pair& p : pairs_) {
        p.nominated = false;
        if (p.nominating) {
            p.nominating = false;
            p.state = Pair::State::Waiting;
        }
    }
    if (route_) {
        const Pair* const p = findPair(route_->base, route_->remote);
        if (p) route_->priority = priorityOf(*p);
    }
}

void IceAgent::setControlling(bool controlling) { switchRole(controlling); }

// --- The chosen route ---

bool IceAgent::onRoute(const Pair& p) const {
    return route_ && route_->base == p.base && route_->remote == p.remote;
}

// The best of those that have answered since the route was doubted.
const IceAgent::Pair* IceAgent::wayInstead() const {
    if (doubtAt_ == 0 || !settled_ || !route_) return nullptr;
    const Pair* best = nullptr;
    for (const Pair& p : pairs_) {
        if (p.nominating) return nullptr;
        if (onRoute(p) || p.state != Pair::State::Valid || p.answeredAt < doubtAt_) continue;
        if (!controlling_ && !p.nominated) continue;
        if (!best || priorityOf(p) > priorityOf(*best)) best = &p;
    }
    return best;
}

Micros IceAgent::leaveAt() const {
    return wayInstead() ? doubtAt_ + kDoubtFor + std::min(2 * route_->rtt, 3 * kSecond) : kNever;
}

// The peer has moved: it answers elsewhere, and here no more.
void IceAgent::leaveRoute(Micros now) {
    if (now < leaveAt()) return;
    const Pair* const way = wayInstead();
    Pair* const p = way ? findPair(way->base, way->remote) : nullptr;
    if (!p) return;
    if (controlling_) check(*p, true, now);
    else select(*p, now);
}

void IceAgent::setHosts(std::vector<NetAddress> hosts, Micros now) {
    if (state_ == IceState::Closed || std::is_permutation(hosts.begin(), hosts.end(), config_.hosts.begin(), config_.hosts.end()))
        return;
    now_ = now;
    config_.hosts = std::move(hosts);
    if (route_) {
        // Nothing says that it still leads anywhere.
        movedAt_ = now;
        route_->askAt = now;
        if (config_.hosts.empty() && state_ == IceState::Connected) setState(IceState::Disconnected);
    }
    if (!config_.hosts.empty()) {
        gatherMore(now);
        if (remote_) {
            settled_ = false;
            firstValidAt_ = 0;
            failBy_ = std::max(failBy_, now + kSearchAfterNews);
            for (Pair& p : pairs_) {
                if (p.nominating) continue;
                p.state = Pair::State::Waiting;
                p.nominated = false;
            }
            if (!route_) setState(IceState::Checking);
        }
    }
    setWake(now);
    flush();
}

void IceAgent::keepConsent(Micros now) {
    if (!route_) return;
    const Micros silence = now - route_->answeredAt;
    if (silence >= kConsentLasts) {
        // It may not be sent to any more, whether it is there or not.
        const bool current = route_->local == local_;
        route_.reset();
        settled_ = false;
        // After a restart the search for a new way goes on.
        setState(current ? IceState::Failed : remote_ ? IceState::Checking : IceState::New);
        return;
    }
    const bool uneasy = silence >= kUneasyAfter || (movedAt_ != 0 && now - movedAt_ >= kUneasyAfterMove);
    if (uneasy && state_ == IceState::Connected) {
        setState(IceState::Disconnected);
        if (settled_) {
            // Another way may still be open.
            settled_ = false;
            firstValidAt_ = 0;
            failBy_ = route_->answeredAt + kConsentLasts;
            for (Pair& p : pairs_) {
                if (p.nominating) continue;
                p.state = Pair::State::Waiting;
                p.nominated = false;
            }
        }
    }
    if (now < route_->askAt) return;
    route_->askAt = now + kConsentRetry;
    const StunId id = randomStunId();
    StunWriter w(StunClass::Request, StunMethod::Binding, id);
    w.add(stun::kUsername, route_->theirs.ufrag + ":" + route_->local.ufrag);
    w.add32(stun::kPriority, icePriority(Candidate::Type::PeerReflexive, static_cast<uint16_t>(65535 - route_->base)));
    w.add64(controlling_ ? stun::kIceControlling : stun::kIceControlled, tieBreaker_);
    if (controlling_) w.add(stun::kUseCandidate);
    if (route_->asked.size() >= kMostAsked) {
        route_->asked.erase(route_->asked.begin());
        route_->askedAt.erase(route_->askedAt.begin());
    }
    ++route_->questions;
    route_->asked.push_back(id);
    route_->askedAt.push_back(now);
    sendOn(route_->base, route_->remote, w.finish(keyOf(route_->theirs.password)));
}

void IceAgent::lookForFailure(Micros now) {
    if (state_ != IceState::Checking || route_ || !remote_) return;
    const bool none = remoteEnd_ && gathering_ == IceGathering::Complete && named_.empty() && !pairs_.empty() &&
                      std::all_of(pairs_.begin(), pairs_.end(),
                                  [](const Pair& p) { return p.state == Pair::State::Failed && !p.triggered; });
    if (none || now >= failBy_) setState(IceState::Failed);
}

std::optional<IceAgent::Selected> IceAgent::selected() const {
    if (!route_) return std::nullopt;
    Selected s;
    s.remote = route_->remote;
    s.relayed = route_->base != 0;
    s.rtt = route_->rtt;
    s.ufrag = route_->theirs.ufrag;
    s.questions = route_->questions;
    s.answers = route_->answers;
    s.rttInAll = route_->rttInAll;
    for (const Remote& r : remotes_) {
        if (r.address != route_->remote) continue;
        s.type = r.type;
        s.priority = r.priority;
        break;
    }
    return s;
}

// --- The whole ---

void IceAgent::tick(Micros now) {
    if (state_ == IceState::Closed) return;
    now_ = now;
    tickServers(now);
    if (remote_ && state_ != IceState::Failed) {
        runChecks(now);
        nominate(now);
        leaveRoute(now);
    }
    keepConsent(now);
    lookForFailure(now);
    setWake(now);
    flush();
}

Micros IceAgent::wake() const { return wake_; }

void IceAgent::setWake(Micros) {
    Micros at = kNever;
    if (state_ != IceState::Closed) {
        for (const Server& s : servers_) {
            if (s.resend) at = std::min(at, s.resend->at);
            if (s.refreshAt && !route_) at = std::min(at, s.refreshAt);
            if (s.turn) at = std::min(at, s.turn->wake());
        }
        if (remote_ && state_ != IceState::Failed) {
            for (const Pair& p : pairs_) {
                if (p.state == Pair::State::Asking) at = std::min(at, p.resend.at);
                if ((p.triggered || (!settled_ && p.state == Pair::State::Waiting)) && ready(p)) at = std::min(at, paceAt_);
            }
            at = std::min(at, nominateAt());
            if (state_ == IceState::Checking && !route_) at = std::min(at, failBy_);
        }
        if (route_) {
            at = std::min({at, route_->askAt, route_->answeredAt + kConsentLasts});
            if (state_ == IceState::Connected) {
                at = std::min(at, route_->answeredAt + kUneasyAfter);
                if (movedAt_ != 0) at = std::min(at, movedAt_ + kUneasyAfterMove);
            }
            at = std::min(at, leaveAt());
        }
    }
    wake_ = at;
}

void IceAgent::restart(Micros now, const IceCredentials* local) {
    if (state_ == IceState::Closed) return;
    now_ = now;
    local_ = local && local->valid() ? *local : IceCredentials::make();
    remote_.reset();
    candidates_.clear();
    remotes_.clear();
    waiting_.clear();
    named_.clear();
    early_.clear();
    pairs_.clear();
    remoteEnd_ = settled_ = false;
    firstValidAt_ = doubtAt_ = 0;
    if (!route_) setState(IceState::New);
    if (gathering_ == IceGathering::New) return flush();
    gathering_ = IceGathering::New;
    gather(now);
}

void IceAgent::forgetRoute(Micros now) {
    if (state_ == IceState::Closed || !route_) return;
    now_ = now;
    route_.reset();
    settled_ = false;
    if (remote_) failBy_ = std::max(failBy_, now + kSearchAfterNews);
    setState(remote_ ? IceState::Checking : IceState::New);
    setWake(now);
    flush();
}

void IceAgent::close(Micros now) {
    if (state_ == IceState::Closed) return;
    now_ = now;
    for (Server& s : servers_)
        if (s.turn) s.turn->close(now);
    route_.reset();
    settled_ = false;
    setState(IceState::Closed);
    setWake(now);
    flush();
}

void IceAgent::setState(IceState state) {
    if (state_ == state) return;
    state_ = state;
    events_.push_back([this, state] { if (callbacks_.state) callbacks_.state(state); });
}

void IceAgent::flush() {
    if (flushing_) return;
    flushing_ = true;
    while (!events_.empty()) {
        const auto event = std::move(events_.front());
        events_.pop_front();
        event();
    }
    flushing_ = false;
}

}  // namespace bro::net::rtc
