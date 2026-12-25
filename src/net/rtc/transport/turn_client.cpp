#include "net/rtc/transport/turn_client.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kSecond = 1'000'000;
constexpr Micros kPermitEvery = 240 * kSecond;  // a permission lasts 300 s
constexpr Micros kBindEvery = 300 * kSecond;    // a channel lasts 600 s
constexpr uint32_t kLifetime = 600;
constexpr size_t kMostPeers = 64;
constexpr size_t kMostText = 763;  // of a realm or nonce
constexpr uint16_t kLastChannel = 0x4FFF;

}  // namespace

TurnClient::TurnClient(std::string user, std::string password, Callbacks callbacks)
    : user_(std::move(user)), password_(std::move(password)), callbacks_(std::move(callbacks)) {}

TurnClient::Peer* TurnClient::find(const NetAddress& peer) {
    const auto it = std::find_if(peers_.begin(), peers_.end(), [&](const Peer& p) { return p.address == peer; });
    return it == peers_.end() ? nullptr : &*it;
}
const TurnClient::Peer* TurnClient::find(const NetAddress& peer) const {
    return const_cast<TurnClient*>(this)->find(peer);
}

void TurnClient::start(Micros now) {
    if (state_ != State::Idle && state_ != State::Failed) return;
    state_ = State::Allocating;
    requests_.clear();
    peers_.clear();
    nextChannel_ = 0x4000;
    ask(StunMethod::Allocate, {}, 0, kLifetime, 0, now);
}

void TurnClient::ask(StunMethod method, const NetAddress& peer, uint16_t channel, uint32_t lifetime, int refusals,
                     Micros now) {
    Request r{method, randomStunId(), peer, channel, lifetime, refusals, haveKey_, {}, Resend(now)};
    StunWriter w(StunClass::Request, method, r.id);
    if (method == StunMethod::Allocate) w.add32(stun::kRequestedTransport, 17u << 24);  // UDP
    if (method == StunMethod::Allocate || method == StunMethod::Refresh) w.add32(stun::kLifetime, lifetime);
    if (method == StunMethod::ChannelBind) w.add32(stun::kChannelNumber, uint32_t{channel} << 16);
    if (method == StunMethod::ChannelBind || method == StunMethod::CreatePermission)
        w.addXorAddress(stun::kXorPeerAddress, peer);
    if (haveKey_) {
        w.add(stun::kUsername, user_).add(stun::kRealm, realm_).add(stun::kNonce, nonce_);
        r.bytes = w.finish(key_);
    } else {
        r.bytes = w.finish();
    }
    callbacks_.send(r.bytes);
    requests_.push_back(std::move(r));
}

void TurnClient::receive(ByteView d, Micros now) {
    if ((state_ != State::Allocating && state_ != State::Ready) || d.size() < 4) return;
    if ((d[0] & 0xC0) == 0x40) {
        const uint16_t channel = wire::get16(d.data());
        const size_t size = wire::get16(d.data() + 2);
        if (size > d.size() - 4) return;
        for (const Peer& p : peers_) {
            if (p.channel != channel || channel == 0) continue;
            const NetAddress from = p.address;  // the callback may add peers
            callbacks_.data(from, d.subspan(4, size));
            return;
        }
        return;
    }
    const auto m = StunMessage::parse(d);
    if (!m) return;
    if (m->kind() == StunClass::Indication) {
        const auto from = m->xorAddress(stun::kXorPeerAddress);
        const auto data = m->find(stun::kData);
        if (m->method() == StunMethod::Data && from && data && find(*from)) {
            callbacks_.data(*from, *data);
        } else if (m->method() == StunMethod::Data && from && data) {
            // The same host from another port, which the permission allows:
            // a peer behind a NAT that gives each destination its own.
            const bool allowed = std::any_of(peers_.begin(), peers_.end(), [&](const Peer& p) {
                return p.permission == Permission::Granted && sameHost(p.address, *from);
            });
            if (allowed) callbacks_.data(*from, *data);
        }
        return;
    }
    if (m->kind() == StunClass::Request) return;
    const auto it = std::find_if(requests_.begin(), requests_.end(), [&](const Request& r) {
        return r.id == m->id() && r.method == m->method();
    });
    if (it == requests_.end()) return;
    if (m->kind() == StunClass::Success && it->signed_ && !m->verify(key_)) return;
    const Request request = std::move(*it);
    requests_.erase(it);
    if (m->kind() == StunClass::Success) answered(request, *m, now);
    else refused(request, &*m, now);
}

void TurnClient::answered(const Request& request, const StunMessage& answer, Micros now) {
    if (state_ == State::Closed) return;
    Peer* const peer = find(request.peer);
    switch (request.method) {
        case StunMethod::Allocate:
        case StunMethod::Refresh: {
            if (request.method == StunMethod::Allocate) {
                const auto relayed = answer.xorAddress(stun::kXorRelayedAddress);
                if (!relayed || relayed->port == 0) {
                    state_ = State::Failed;
                    return;
                }
                relayed_ = *relayed;
                mapped_ = answer.mapped();
                state_ = State::Ready;
            }
            const uint32_t seconds = std::clamp(answer.number32(stun::kLifetime).value_or(kLifetime), 30u, 3600u);
            const Micros life = seconds * kSecond;
            refreshAt_ = now + std::max(life - 60 * kSecond, life / 2);
            return;
        }
        case StunMethod::CreatePermission:
            if (!peer) return;
            peer->permission = Permission::Granted;
            peer->permitAt = now + kPermitEvery;
            return;
        case StunMethod::ChannelBind:
            if (!peer) return;
            peer->bound = true;
            peer->bindAt = now + kBindEvery;
            return;
        default: return;
    }
}

// `answer` is null when there was none.
void TurnClient::refused(const Request& request, const StunMessage* answer, Micros now) {
    if (state_ == State::Closed) return;
    const int code = answer ? answer->errorCode() : 0;
    if ((code == 401 || code == 438) && request.refusals < 2) {
        std::string realm = answer->text(stun::kRealm), nonce = answer->text(stun::kNonce);
        if (!realm.empty() && !nonce.empty() && realm.size() <= kMostText && nonce.size() <= kMostText) {
            // A second 401 to the same realm means the password is wrong.
            if (code == 438 || !request.signed_ || realm != realm_) {
                realm_ = std::move(realm);
                nonce_ = std::move(nonce);
                key_ = longTermKey(user_, realm_, password_);
                haveKey_ = true;
                ask(request.method, request.peer, request.channel, request.lifetime, request.refusals + 1, now);
                return;
            }
        }
    }
    Peer* const peer = find(request.peer);
    switch (request.method) {
        case StunMethod::Allocate:
        case StunMethod::Refresh: state_ = State::Failed; return;
        case StunMethod::CreatePermission:
            if (peer) {
                peer->permission = Permission::Refused;
                peer->permitAt = 0;
            }
            return;
        case StunMethod::ChannelBind:
            // The indications still work, under the permission.
            if (peer) {
                peer->bound = false;
                peer->channel = 0;
                peer->bindAt = 0;
            }
            return;
        default: return;
    }
}

void TurnClient::tick(Micros now) {
    if (state_ != State::Allocating && state_ != State::Ready) return;
    for (size_t i = 0; i < requests_.size();) {
        Request& r = requests_[i];
        if (now < r.resend.at) {
            ++i;
        } else if (r.resend.again(now)) {
            callbacks_.send(r.bytes);
            ++i;
        } else {
            const Request given = std::move(r);
            requests_.erase(requests_.begin() + static_cast<std::ptrdiff_t>(i));
            refused(given, nullptr, now);
            if (state_ == State::Failed) return;
        }
    }
    if (state_ != State::Ready) return;
    if (refreshAt_ && now >= refreshAt_) {
        refreshAt_ = 0;
        ask(StunMethod::Refresh, {}, 0, kLifetime, 0, now);
    }
    for (Peer& p : peers_) {
        if (p.permitAt && now >= p.permitAt) {
            p.permitAt = 0;
            ask(StunMethod::CreatePermission, p.address, 0, 0, 0, now);
        }
        if (p.bindAt && now >= p.bindAt) {
            p.bindAt = 0;
            ask(StunMethod::ChannelBind, p.address, p.channel, 0, 0, now);
        }
    }
}

Micros TurnClient::wake() const {
    Micros at = std::numeric_limits<Micros>::max();
    if (state_ != State::Allocating && state_ != State::Ready) return at;
    for (const Request& r : requests_) at = std::min(at, r.resend.at);
    if (state_ != State::Ready) return at;
    if (refreshAt_) at = std::min(at, refreshAt_);
    for (const Peer& p : peers_) {
        if (p.permitAt) at = std::min(at, p.permitAt);
        if (p.bindAt) at = std::min(at, p.bindAt);
    }
    return at;
}

void TurnClient::confirm(Micros now) {
    if (state_ != State::Ready) return;
    refreshAt_ = 0;
    ask(StunMethod::Refresh, {}, 0, kLifetime, 0, now);
}

void TurnClient::close(Micros now) {
    if (state_ == State::Ready) {
        requests_.clear();
        ask(StunMethod::Refresh, {}, 0, 0, 0, now);
    }
    requests_.clear();
    state_ = State::Closed;
}

void TurnClient::lost() {
    if (state_ != State::Allocating && state_ != State::Ready) return;
    requests_.clear();
    state_ = State::Failed;
}

void TurnClient::permit(const NetAddress& peer, Micros now) {
    if (state_ != State::Ready || find(peer) || peers_.size() >= kMostPeers) return;
    Peer p;
    p.address = peer;
    if (isIpv4(peer) != isIpv4(relayed_)) {
        p.permission = Permission::Refused;  // the relay has no way there
        peers_.push_back(p);
        return;
    }
    p.permission = Permission::Asked;
    peers_.push_back(p);
    ask(StunMethod::CreatePermission, peer, 0, 0, 0, now);
}

TurnClient::Permission TurnClient::permission(const NetAddress& peer) const {
    const Peer* const p = find(peer);
    return p ? p->permission : Permission::None;
}

void TurnClient::bindChannel(const NetAddress& peer, Micros now) {
    Peer* const p = find(peer);
    if (state_ != State::Ready || !p || p->channel != 0 || nextChannel_ > kLastChannel) return;
    p->channel = nextChannel_++;
    ask(StunMethod::ChannelBind, peer, p->channel, 0, 0, now);
}

void TurnClient::send(const NetAddress& peer, ByteView data) {
    if (state_ != State::Ready || data.size() > 0xFFFF - 64) return;
    if (const Peer* const p = find(peer); p && p->bound) {
        ByteBuffer out;
        out.reserve(4 + data.size());
        wire::add16(out, p->channel);
        wire::add16(out, static_cast<uint32_t>(data.size()));
        wire::addBytes(out, data);
        callbacks_.send(out);
        return;
    }
    StunWriter w(StunClass::Indication, StunMethod::Send, randomStunId());
    w.addXorAddress(stun::kXorPeerAddress, peer).add(stun::kData, data);
    callbacks_.send(w.finish({}, false));
}

}  // namespace bro::net::rtc
