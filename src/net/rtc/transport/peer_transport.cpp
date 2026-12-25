#include "net/rtc/transport/peer_transport.h"

#include "net/rtc/transport/rtp.h"

#include <algorithm>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr size_t kMostRtp = 1400;
constexpr size_t kMostEarly = 8;
constexpr size_t kKept = 512;  // packets of a source, to send again
constexpr size_t kMostSources = 64;
constexpr Micros kKeptFor = 1'000'000;
constexpr Micros kNotAgainFor = 10'000;
constexpr int kMostTimes = 8;

}  // namespace

PeerTransport::PeerTransport(TransportConfig config, Callbacks callbacks)
    : certificate_(config.certificate ? std::move(config.certificate) : Certificate::make()),
      callbacks_(std::move(callbacks)),
      ice_(std::move(config.ice),
           IceAgent::Callbacks{
               [this](const NetAddress& to, ByteView d) { if (callbacks_.send) callbacks_.send(to, d); },
               [this](ByteView d) { arrived(d); },
               [this](const Candidate& c) { if (callbacks_.candidate) callbacks_.candidate(c); },
               [this](IceGathering g) { if (callbacks_.gathering) callbacks_.gathering(g); },
               [this](IceState s) { iceChanged(s); },
               [this](const std::string& name) { if (callbacks_.resolve) callbacks_.resolve(name); },
           }),
      dtls_(certificate_, config.media,
            DtlsConnection::Callbacks{
                [this](ByteView d) { out(d); },
                [this](ByteView d) { if (callbacks_.data) callbacks_.data(d); },
                [this](DtlsState s) { dtlsChanged(s); },
            }) {}

bool PeerTransport::setRemote(DtlsRole ours, std::vector<CertFingerprint> fingerprints, Micros now) {
    if (role_ || fingerprints.empty() || state_ == TransportState::Closed) return false;
    now_ = std::max(now_, now);
    role_ = ours;
    fingerprints_ = std::move(fingerprints);
    startDtls();
    return true;
}

bool PeerTransport::renew(DtlsRole ours, std::vector<CertFingerprint> fingerprints, Micros now) {
    if (fingerprints.empty() || ice_.state() == IceState::Closed) return false;
    now_ = std::max(now_, now);
    role_ = ours;
    fingerprints_ = std::move(fingerprints);
    early_.clear();
    sent_.clear();
    sealer_.reset();
    opener_.reset();
    profile_.reset();
    dtls_.reset();
    // The one before may have closed its end already.
    const bool wasClosed = state_ == TransportState::Closed;
    if (wasClosed) state_ = TransportState::New;
    ice_.forgetRoute(now_);
    update();
    if (wasClosed && state_ == TransportState::New && callbacks_.state) callbacks_.state(state_);
    return true;
}

void PeerTransport::startDtls() {
    if (dtls_.state() != DtlsState::New || !role_) return;
    const auto way = ice_.selected();
    if (!way) return;
    const Micros patience = way->rtt > 0 ? way->rtt * 2 : 100'000;
    dtls_.start(*role_, fingerprints_, patience, now_);
    for (const ByteBuffer& d : std::exchange(early_, {})) dtls_.receive(d, now_);
}

bool PeerTransport::out(ByteView d) {
    if (!ice_.send(d)) return false;
    ++counts_.packetsSent;
    counts_.bytesSent += d.size();
    return true;
}

void PeerTransport::arrived(ByteView d) {
    if (d.empty() || state_ == TransportState::Closed) return;
    ++counts_.packetsReceived;
    counts_.bytesReceived += d.size();
    const uint8_t first = d[0];
    if (first >= 20 && first <= 63) {
        if (dtls_.state() == DtlsState::New) {
            if (early_.size() < kMostEarly) early_.emplace_back(d.begin(), d.end());
            startDtls();
        } else {
            dtls_.receive(d, now_);
        }
    } else if (first >= 128 && first <= 191 && opener_) {
        ByteBuffer packet(d.begin(), d.end());
        if (looksLikeRtcp(d)) {
            if (opener_->unprotectRtcp(packet) && callbacks_.rtcp) callbacks_.rtcp(packet);
        } else {
            if (opener_->unprotectRtp(packet) && callbacks_.rtp) callbacks_.rtp(packet);
        }
    }
}

void PeerTransport::iceChanged(IceState state) {
    if (state == IceState::Connected) startDtls();
    if (callbacks_.iceState) callbacks_.iceState(state);
    update();
}

void PeerTransport::dtlsChanged(DtlsState state) {
    if (state == DtlsState::Connected) {
        if (auto keys = dtls_.srtpKeys()) {
            profile_ = dtls_.srtpProfile();
            sealer_.emplace(*profile_, keys->first);
            opener_.emplace(*profile_, keys->second);
        }
    }
    update();
}

void PeerTransport::update() {
    if (closing_ || state_ == TransportState::Closed) return;
    const IceState ice = ice_.state();
    const DtlsState dtls = dtls_.state();
    TransportState next = TransportState::Connecting;
    if (dtls == DtlsState::Closed || ice == IceState::Closed) next = TransportState::Closed;
    else if (dtls == DtlsState::Failed || ice == IceState::Failed) next = TransportState::Failed;
    else if (ice == IceState::Disconnected) next = TransportState::Disconnected;
    else if (ice == IceState::Connected && dtls == DtlsState::Connected) next = TransportState::Connected;
    else if (ice == IceState::New) next = TransportState::New;
    if (next == state_) return;
    state_ = next;
    if (callbacks_.state) callbacks_.state(next);
}

bool PeerTransport::sendData(ByteView data) { return ice_.selected() && dtls_.send(data); }

bool PeerTransport::sendRtp(ByteView packet, Micros now) {
    if (!sealer_ || packet.size() > kMostRtp || state_ == TransportState::Closed) return false;
    if (rtpHeaderSize(packet) == 0) return false;
    const uint32_t ssrc = wire::get32(packet.data() + 8);
    const uint16_t sequence = wire::get16(packet.data() + 2);
    ByteBuffer sealed(packet.begin(), packet.end());
    if (!sealer_->protectRtp(sealed)) return false;
    const bool gone = out(sealed);
    if (sent_.contains(ssrc) || sent_.size() < kMostSources) {
        std::vector<Sent>& ring = sent_[ssrc];
        if (ring.empty()) ring.resize(kKept);
        ring[sequence % kKept] = {std::move(sealed), sequence, now, now + kNotAgainFor, 0};
    }
    return gone;
}

bool PeerTransport::resendRtp(uint32_t ssrc, uint16_t sequence, Micros now) {
    const auto it = sent_.find(ssrc);
    if (it == sent_.end() || state_ == TransportState::Closed) return false;
    Sent& s = it->second[sequence % kKept];
    if (s.packet.empty() || s.sequence != sequence || now - s.at > kKeptFor || now < s.againAt || s.times >= kMostTimes)
        return false;
    ++s.times;
    s.againAt = now + kNotAgainFor;
    return out(s.packet);
}

bool PeerTransport::sendRtcp(ByteView packet) {
    if (!sealer_ || packet.size() > kMostRtp || state_ == TransportState::Closed) return false;
    ByteBuffer sealed(packet.begin(), packet.end());
    return sealer_->protectRtcp(sealed) && out(sealed);
}

void PeerTransport::receive(const NetAddress& from, ByteView datagram, Micros now) {
    now_ = std::max(now_, now);
    ice_.receive(from, datagram, now_);
}

void PeerTransport::tick(Micros now) {
    now_ = std::max(now_, now);
    ice_.tick(now_);
    dtls_.tick(now_);
}

Micros PeerTransport::wake() const { return std::min(ice_.wake(), dtls_.wake()); }

void PeerTransport::close(Micros now) {
    // The peer may have closed DTLS before; ICE goes on until here.
    if (closing_ || ice_.state() == IceState::Closed) return;
    now_ = std::max(now_, now);
    closing_ = true;  // one change of state, at the end
    dtls_.close();
    ice_.close(now_);
    closing_ = false;
    update();
}

}  // namespace bro::net::rtc
