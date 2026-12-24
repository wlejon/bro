// The life of an association: how it begins and ends, its timers, and which
// chunk goes where. Data is in sctp_transmit.cpp and sctp_receive.cpp.

#include "net/rtc/session/sctp_association.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <random>

namespace bro::net::rtc {

using namespace sctp;

uint32_t systemRandom() {
    thread_local std::random_device device;
    return static_cast<uint32_t>(device());
}

SctpAssociation::SctpAssociation(SctpConfig config) : config_(std::move(config)) {
    if (!config_.random) config_.random = systemRandom;
    config_.mtu = std::clamp<size_t>(config_.mtu, 400, 16000) & ~size_t{3};
    config_.streams = std::max<uint16_t>(config_.streams, 1);
    config_.receiveWindow = std::clamp<size_t>(config_.receiveWindow, 64 * 1024, size_t{1} << 30);
    while (myTag_ == 0) myTag_ = config_.random();
    myFirstTsn_ = config_.random();
    ackedTsn_ = (uint64_t{1} << 32) + myFirstTsn_ - 1;
    forwardSent_ = forwardTo_ = ackedTsn_;
    nextRequest_ = myFirstTsn_;
    cwnd_ = 10 * config_.mtu;
}

// ---- timing ---------------------------------------------------------------

double SctpAssociation::rto() const {
    const double base =
        srtt_ > 0 ? std::clamp(srtt_ + 4 * rttvar_, config_.rtoMin, config_.rtoMax) : config_.rtoInitial;
    return std::min(base * std::pow(2.0, std::min(backoff_, 16)), config_.rtoMax);
}

void SctpAssociation::measured(double ms) {
    ms = std::max(ms, 0.01);
    if (srtt_ <= 0) {
        srtt_ = ms;
        rttvar_ = ms / 2;
    } else {
        rttvar_ = 0.75 * rttvar_ + 0.25 * std::abs(srtt_ - ms);
        srtt_ = 0.875 * srtt_ + 0.125 * ms;
    }
}

bool SctpAssociation::failedOnceMore(const char* what) {
    ++backoff_;
    if (++failures_ <= config_.maxFailures) return false;
    fail(kCauseUserAbort, what);
    return true;
}

double SctpAssociation::nextTimeout() const {
    return std::min({handshakeTimer_, shutdownTimer_, dataTimer_, ackTimer_, resetTimer_, heartbeatTimer_});
}

void SctpAssociation::tick(double now) {
    if (over_) return;
    if (now >= handshakeTimer_) {
        if (++handshakeTries_ > config_.maxFailures) {
            finish("the other end does not answer");
            return;
        }
        if (state_ == SctpState::CookieWait) sendInit(now);
        else sendCookieEcho(now);
    }
    if (now >= shutdownTimer_) {
        if (++shutdownTries_ > config_.maxFailures) {
            fail(kCauseUserAbort, "the shutdown was not answered");
            return;
        }
        sendShutdownChunk(state_ == SctpState::ShutdownSent ? kShutdown : kShutdownAck, now);
    }
    if (now >= dataTimer_) {
        onRetransmitTimeout(now);
        if (over_) return;
    }
    if (now >= ackTimer_) {
        ackTimer_ = kNever;
        ack_ = AckState::Now;
    }
    if (now >= resetTimer_) {
        resetTimer_ = kNever;
        if (++resetTries_ > config_.maxFailures) {
            fail(kCauseUserAbort, "a stream reset was not answered");
            return;
        }
        if (resetRequest_) sendResetRequest(now);
    }
    if (now >= heartbeatTimer_) {
        if (heartbeatWaiting_ && failedOnceMore("the other end does not answer")) return;
        sendHeartbeat(now);
    }
    flush(now);
}

// ---- packets --------------------------------------------------------------

void SctpAssociation::queueControl(ByteWriter& w) {
    // A packet full of small requests does not get a queue full of answers.
    if (control_.size() < 64) control_.push_back(w.take());
}

void SctpAssociation::sendAlone(ByteWriter& chunk, uint32_t tag) {
    ByteWriter w;
    writeHeader(w, {config_.localPort, config_.remotePort, tag});
    w.bytes(chunk.buffer());
    packets_.push_back(finishPacket(w));
}

void SctpAssociation::sendAbort(uint16_t cause, std::string_view text) {
    if (peerTag_ == 0) return;
    text = text.substr(0, 200);
    ByteWriter w;
    const size_t start = beginChunk(w, kAbort);
    const size_t at = beginParam(w, cause);  // a cause has the shape of a parameter
    w.bytes({reinterpret_cast<const uint8_t*>(text.data()), text.size()});
    endParam(w, at);
    endBlock(w, start);
    sendAlone(w, peerTag_);
}

void SctpAssociation::fail(uint16_t cause, const std::string& text) {
    if (over_) return;
    sendAbort(cause, text);
    finish(text);
}

void SctpAssociation::finish(const std::string& error) {
    if (over_) return;
    over_ = true;
    state_ = SctpState::Closed;
    handshakeTimer_ = shutdownTimer_ = dataTimer_ = ackTimer_ = resetTimer_ = heartbeatTimer_ = kNever;
    control_.clear();
    out_.clear();
    ready_.clear();
    midMessage_.reset();
    outstanding_.clear();
    received_.clear();
    reassembly_.reset();
    resetWanted_.clear();
    resetRequest_.reset();
    queuedTotal_ = flight_ = lost_ = 0;
    ack_ = AckState::None;
    forwardDue_ = false;
    SctpEvent event;
    event.type = SctpEvent::Type::Closed;
    event.error = error;
    events_.push_back(std::move(event));
}

void SctpAssociation::receive(ByteSpan packet, double now) {
    if (over_) return;
    Header header;
    if (!readHeader(packet, header)) return;
    if (header.sourcePort != config_.remotePort || header.destinationPort != config_.localPort) return;

    ChunkReader chunks(packet.subspan(kHeaderSize));
    Chunk chunk;
    bool first = true;
    dataInPacket_ = false;
    while (!over_ && chunks.next(chunk)) {
        if (chunk.type == kInit) {
            // An INIT is alone in its packet, which has no tag.
            if (first && chunks.atEnd() && header.tag == 0) onInit(chunk);
            break;
        }
        const bool reflects = (chunk.type == kAbort || chunk.type == kShutdownComplete) &&
                              (chunk.flags & kFlagTagReflected) != 0;
        if (reflects ? (peerTag_ == 0 || header.tag != peerTag_) : header.tag != myTag_) break;
        first = false;
        if (!handleChunk(chunk, now)) break;
    }
    if (over_) return;
    if (dataInPacket_) wantAck(false, now);
    flush(now);
}

bool SctpAssociation::handleChunk(const Chunk& chunk, double now) {
    const bool open = state_ == SctpState::Established || state_ == SctpState::ShutdownPending ||
                      state_ == SctpState::ShutdownSent || state_ == SctpState::ShutdownReceived;
    switch (chunk.type) {
        case kInitAck:
            onInitAck(chunk, now);
            return false;  // it is alone in its packet as well
        case kCookieEcho:
            onCookieEcho(chunk, now);
            return true;
        case kCookieAck:
            if (state_ == SctpState::CookieEchoed) establish(now);
            return true;
        case kData:
        case kIData:
            if (open) onData(chunk, now);
            return true;
        case kSack:
            if (open || state_ == SctpState::ShutdownAckSent) {
                Sack sack;
                if (parseSack(chunk.body, sack)) onSack(sack, true, now);
            }
            return true;
        case kForwardTsn:
        case kIForwardTsn:
            if (open) onForward(chunk, now);
            return true;
        case kReconfig:
            if (open) onReconfig(chunk.body, now);
            return true;
        case kHeartbeat: {
            if (!open || chunk.whole.size() + kHeaderSize > config_.mtu) return true;
            ByteWriter w;
            const size_t start = beginChunk(w, kHeartbeatAck);
            w.bytes(chunk.body);
            endBlock(w, start);
            queueControl(w);
            return true;
        }
        case kHeartbeatAck:
            if (open) onHeartbeatAck(chunk.body, now);
            return true;
        case kAbort: {
            std::string text;
            ParamReader causes(chunk.body);
            Param cause;
            if (causes.next(cause) && (cause.type == kCauseUserAbort || cause.type == kCauseProtocolViolation)) {
                for (const uint8_t c : cause.value.first(std::min<size_t>(cause.value.size(), 200))) {
                    text.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '?');
                }
            }
            finish(text.empty() ? "the other end aborted" : "the other end aborted: " + text);
            return false;
        }
        case kShutdown:
            onShutdown(chunk.body, now);
            return true;
        case kShutdownAck:
            if (state_ == SctpState::ShutdownSent || state_ == SctpState::ShutdownAckSent) {
                ByteWriter w;
                endBlock(w, beginChunk(w, kShutdownComplete));
                sendAlone(w, peerTag_);
                finish("");
            }
            return false;
        case kShutdownComplete:
            if (state_ == SctpState::ShutdownAckSent) finish("");
            return false;
        case kError:
            return true;
        default:
            onUnknownChunk(chunk);
            return (chunk.type & 0x80) != 0;
    }
}

void SctpAssociation::onUnknownChunk(const Chunk& chunk) {
    if ((chunk.type & 0x40) == 0 || peerTag_ == 0) return;
    ByteWriter w;
    const size_t start = beginChunk(w, kError);
    const size_t cause = beginParam(w, kCauseUnrecognizedChunk);
    w.bytes(chunk.whole.first(std::min<size_t>(chunk.whole.size(), 64)));
    endParam(w, cause);
    endBlock(w, start);
    queueControl(w);
}

// ---- beginning ------------------------------------------------------------

Init SctpAssociation::ourInit() const {
    Init init;
    init.tag = myTag_;
    init.window = static_cast<uint32_t>(config_.receiveWindow);
    init.outStreams = config_.streams;
    init.inStreams = config_.streams;
    init.firstTsn = myFirstTsn_;
    init.forwardTsn = true;
    init.reconfig = true;
    init.interleaving = config_.interleaving;
    return init;
}

void SctpAssociation::connect(double now) {
    if (over_ || state_ != SctpState::Closed) return;
    state_ = SctpState::CookieWait;
    handshakeTries_ = 0;
    sendInit(now);
}

void SctpAssociation::sendInit(double now) {
    ByteWriter w;
    writeInit(w, kInit, ourInit());
    sendAlone(w, 0);
    handshakeTimer_ = now + std::min(config_.rtoInitial * std::pow(2.0, handshakeTries_), config_.rtoMax);
}

void SctpAssociation::sendCookieEcho(double now) {
    ByteWriter w;
    const size_t start = beginChunk(w, kCookieEcho);
    w.bytes(cookie_);
    endBlock(w, start);
    sendAlone(w, peerTag_);
    handshakeTimer_ = now + std::min(config_.rtoInitial * std::pow(2.0, handshakeTries_), config_.rtoMax);
}

void SctpAssociation::onInit(const Chunk& chunk) {
    // Once established, an INIT is a late copy: a new association inside the
    // same DTLS connection does not happen.
    if (state_ != SctpState::Closed && state_ != SctpState::CookieWait && state_ != SctpState::CookieEchoed) return;
    Init theirs;
    if (!parseInit(chunk.body, theirs)) return;

    // The cookie is a number nobody can guess, and what it stands for stays here.
    const Buffer unrecognized = std::exchange(theirs.unrecognized, {});
    auto known = std::find_if(peerInits_.begin(), peerInits_.end(), [&](const PeerInit& p) {
        return p.init.tag == theirs.tag && p.init.firstTsn == theirs.firstTsn;
    });
    if (known == peerInits_.end()) {
        if (peerInits_.size() >= 4) peerInits_.pop_front();
        PeerInit fresh;
        ByteWriter cookie;
        for (int i = 0; i < 4; ++i) cookie.u32(config_.random());
        fresh.cookie = cookie.take();
        fresh.init = theirs;
        peerInits_.push_back(std::move(fresh));
        known = std::prev(peerInits_.end());
    }
    Init answer = ourInit();
    answer.cookie = known->cookie;
    answer.unrecognized = unrecognized;
    ByteWriter w;
    writeInit(w, kInitAck, answer);
    sendAlone(w, theirs.tag);
}

void SctpAssociation::onInitAck(const Chunk& chunk, double now) {
    if (state_ != SctpState::CookieWait) return;
    Init theirs;
    if (!parseInit(chunk.body, theirs) || theirs.cookie.empty()) return;
    adoptPeer(theirs);
    cookie_ = std::move(theirs.cookie);
    state_ = SctpState::CookieEchoed;
    handshakeTries_ = 0;
    sendCookieEcho(now);
}

void SctpAssociation::onCookieEcho(const Chunk& chunk, double now) {
    const auto it = std::find_if(peerInits_.begin(), peerInits_.end(), [&](const PeerInit& p) {
        return std::equal(p.cookie.begin(), p.cookie.end(), chunk.body.begin(), chunk.body.end());
    });
    if (it == peerInits_.end()) return;
    switch (state_) {
        case SctpState::Closed:
        case SctpState::CookieWait:
        case SctpState::CookieEchoed:
            adoptPeer(it->init);
            establish(now);
            break;
        default:
            // Our COOKIE ACK was lost, or both ends began at once.
            if (it->init.tag != peerTag_) return;
            break;
    }
    ByteWriter w;
    endBlock(w, beginChunk(w, kCookieAck));
    queueControl(w);
}

void SctpAssociation::adoptPeer(const Init& init) {
    peerTag_ = init.tag;
    peerForwardTsn_ = init.forwardTsn;
    peerReconfig_ = init.reconfig;
    interleaved_ = config_.interleaving && init.interleaving;
    outLimit_ = std::min(config_.streams, init.inStreams);
    peerWindow_ = init.window;
    ssthresh_ = std::max<size_t>(init.window, 4 * config_.mtu);
    receivedTo_ = (uint64_t{1} << 32) + init.firstTsn - 1;
    peerNextRequest_ = init.firstTsn;
    reassembly_.emplace(interleaved_, config_.maxReceiveMessage);
}

void SctpAssociation::establish(double now) {
    state_ = SctpState::Established;
    handshakeTimer_ = kNever;
    heartbeatTimer_ = now + config_.heartbeatEvery;
    lastDataAt_ = now;
    failures_ = 0;
    SctpEvent event;
    event.type = SctpEvent::Type::Established;
    events_.push_back(std::move(event));
}

// ---- staying alive --------------------------------------------------------

void SctpAssociation::sendHeartbeat(double now) {
    if (state_ != SctpState::Established) {
        heartbeatTimer_ = kNever;
        return;
    }
    heartbeatNumber_ = config_.random();
    heartbeatSentAt_ = now;
    heartbeatWaiting_ = true;
    ByteWriter w;
    const size_t start = beginChunk(w, kHeartbeat);
    const size_t info = beginParam(w, kParamHeartbeatInfo);
    w.u32(heartbeatNumber_);
    endParam(w, info);
    endBlock(w, start);
    queueControl(w);
    heartbeatTimer_ = now + rto();
}

void SctpAssociation::onHeartbeatAck(ByteSpan body, double now) {
    ParamReader params(body);
    Param p;
    if (!heartbeatWaiting_ || !params.next(p) || p.type != kParamHeartbeatInfo || p.value.size() != 4) return;
    if (ByteReader(p.value).u32() != heartbeatNumber_) return;
    heartbeatWaiting_ = false;
    failures_ = 0;
    backoff_ = 0;
    measured(now - heartbeatSentAt_);
    heartbeatTimer_ = now + config_.heartbeatEvery;
}

// ---- ending ---------------------------------------------------------------

void SctpAssociation::abort(std::string_view reason, double) {
    if (over_) return;
    sendAbort(kCauseUserAbort, reason);
    finish("");
}

void SctpAssociation::shutdown(double now) {
    if (over_) return;
    if (state_ == SctpState::Established) {
        state_ = SctpState::ShutdownPending;
        flush(now);
    } else if (state_ == SctpState::Closed || state_ == SctpState::CookieWait || state_ == SctpState::CookieEchoed) {
        abort("closed", now);
    }
}

void SctpAssociation::onShutdown(ByteSpan body, double now) {
    if (body.size() < 4) return;
    switch (state_) {
        case SctpState::Established:
        case SctpState::ShutdownPending:
            state_ = SctpState::ShutdownReceived;
            [[fallthrough]];
        case SctpState::ShutdownReceived: {
            Sack sack;
            sack.cumulative = ByteReader(body).u32();
            onSack(sack, false, now);
            break;
        }
        case SctpState::ShutdownSent:
            state_ = SctpState::ShutdownAckSent;
            shutdownTries_ = 0;
            sendShutdownChunk(kShutdownAck, now);
            break;
        case SctpState::ShutdownAckSent:
            sendShutdownChunk(kShutdownAck, now);
            break;
        default:
            break;
    }
}

void SctpAssociation::advanceShutdown(double now) {
    if (state_ != SctpState::ShutdownPending && state_ != SctpState::ShutdownReceived) return;
    if (!outstanding_.empty() || !ready_.empty()) return;
    heartbeatTimer_ = kNever;
    shutdownTries_ = 0;
    if (state_ == SctpState::ShutdownPending) {
        state_ = SctpState::ShutdownSent;
        sendShutdownChunk(kShutdown, now);
    } else {
        state_ = SctpState::ShutdownAckSent;
        sendShutdownChunk(kShutdownAck, now);
    }
}

void SctpAssociation::sendShutdownChunk(uint8_t type, double now) {
    ByteWriter w;
    const size_t start = beginChunk(w, type);
    if (type == kShutdown) w.u32(static_cast<uint32_t>(receivedTo_));
    endBlock(w, start);
    sendAlone(w, peerTag_);
    shutdownTimer_ = now + rto();
}

}  // namespace bro::net::rtc
