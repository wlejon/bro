// Data coming in and what is said back about it, and the reset of streams in
// both directions.

#include "net/rtc/session/sctp_association.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace bro::net::rtc {

using namespace sctp;

namespace {

constexpr uint64_t kMaxAhead = 65535;  // what a SACK can speak of
constexpr size_t kMaxDuplicates = 32;
constexpr size_t kMaxGaps = 200;

enum ResetResult : uint32_t {
    kNothingToDo = 0,
    kPerformed = 1,
    kDenied = 2,
    kAlreadyInProgress = 4,
    kBadNumber = 5,
    kInProgress = 6,
};

}  // namespace

// ---- data -----------------------------------------------------------------

bool SctpAssociation::haveTsn(uint64_t tsn) const {
    if (tsn <= receivedTo_) return true;
    auto it = received_.upper_bound(tsn);
    if (it == received_.begin()) return false;
    return tsn <= std::prev(it)->second;
}

/// Takes down one TSN, or with a jump all up to it.
void SctpAssociation::noteTsn(uint64_t tsn) {
    if (tsn > receivedTo_ + 1) {
        auto next = received_.upper_bound(tsn);
        const bool toNext = next != received_.end() && next->first == tsn + 1;
        const bool toPrev = next != received_.begin() && std::prev(next)->second + 1 == tsn;
        if (toPrev) {
            auto prev = std::prev(next);
            prev->second = toNext ? next->second : tsn;
            if (toNext) received_.erase(next);
        } else if (toNext) {
            const uint64_t last = next->second;
            received_.erase(next);
            received_.emplace(tsn, last);
        } else {
            received_.emplace(tsn, tsn);
        }
        return;
    }
    receivedTo_ = std::max(receivedTo_, tsn);
    while (!received_.empty() && received_.begin()->first <= receivedTo_ + 1) {
        receivedTo_ = std::max(receivedTo_, received_.begin()->second);
        received_.erase(received_.begin());
    }
}

void SctpAssociation::collectMessages() {
    for (Message& message : reassembly_->take()) {
        SctpEvent event;
        event.type = SctpEvent::Type::Message;
        event.stream = message.stream;
        event.ppid = message.ppid;
        event.data = std::move(message.data);
        events_.push_back(std::move(event));
    }
}

void SctpAssociation::onData(const Chunk& chunk, double now) {
    if ((chunk.type == kIData) != interleaved_) {
        fail(kCauseProtocolViolation, "data in the form that was not agreed on");
        return;
    }
    Data data;
    if (!parseData(chunk, data)) {
        fail(kCauseProtocolViolation, "data without data");
        return;
    }
    const uint64_t tsn = unwrap(data.tsn, receivedTo_);
    if (haveTsn(tsn)) {
        if (duplicates_.size() < kMaxDuplicates) duplicates_.push_back(data.tsn);
        wantAck(true, now);
        return;
    }
    if (tsn > receivedTo_ + kMaxAhead) return;
    // When there is no room, only the chunk everything waits for gets in.
    if (reassembly_->buffered() >= config_.receiveWindow && tsn != receivedTo_ + 1) {
        wantAck(true, now);
        return;
    }
    if (reassembly_->buffered() >= 2 * config_.receiveWindow) {
        fail(kCauseOutOfResource, "too many unfinished messages");
        return;
    }

    Fragment fragment;
    fragment.stream = data.stream;
    fragment.unordered = (data.flags & kFlagUnordered) != 0;
    fragment.first = (data.flags & kFlagFirst) != 0;
    fragment.last = (data.flags & kFlagLast) != 0;
    fragment.mid = data.mid;
    fragment.index = interleaved_ ? data.fsn : tsn;
    fragment.ppid = data.ppid;
    fragment.payload = data.payload;
    switch (reassembly_->add(fragment)) {
        case Reassembly::Result::Ok:
            break;
        case Reassembly::Result::Invalid:
            fail(kCauseProtocolViolation, "a fragment that was there already");
            return;
        case Reassembly::Result::TooLarge:
            fail(kCauseProtocolViolation, "a message larger than allowed");
            return;
    }
    collectMessages();

    const bool hadGaps = !received_.empty();
    noteTsn(tsn);
    dataInPacket_ = true;
    if (hadGaps || !received_.empty() || (data.flags & kFlagAckNow) != 0) wantAck(true, now);
}

void SctpAssociation::onForward(const Chunk& chunk, double now) {
    if ((chunk.type == kIForwardTsn) != interleaved_) {
        fail(kCauseProtocolViolation, "a skip in the form that was not agreed on");
        return;
    }
    Forward forward;
    if (!parseForward(chunk, forward)) return;
    wantAck(true, now);
    const uint64_t to = unwrap(forward.cumulative, receivedTo_);
    if (to <= receivedTo_) return;
    receivedTo_ = to;
    noteTsn(to);  // joins what was received beyond
    for (const Forward::Skipped& s : forward.skipped) reassembly_->skip(s.stream, s.mid, s.unordered);
    if (!interleaved_) reassembly_->skipUnorderedTo(to);
    collectMessages();
}

void SctpAssociation::wantAck(bool atOnce, double now) {
    if (atOnce || ack_ != AckState::None) {
        ack_ = AckState::Now;
        ackTimer_ = kNever;
    } else {
        ack_ = AckState::Delayed;
        ackTimer_ = now + config_.ackDelay;
    }
}

void SctpAssociation::appendSack(ByteWriter& w) {
    constexpr size_t kFixed = 16;
    if (w.size() + kFixed > config_.mtu) return;  // in the next packet
    size_t room = (config_.mtu - w.size() - kFixed) / 4;
    Sack sack;
    sack.cumulative = static_cast<uint32_t>(receivedTo_);
    const size_t held = std::min(reassembly_->buffered(), config_.receiveWindow);
    sack.window = static_cast<uint32_t>(config_.receiveWindow - held);
    for (const auto& [first, last] : received_) {
        if (room == 0 || sack.gaps.size() == kMaxGaps) break;
        --room;
        // A skip can leave what was received a little further off than it was let in.
        if (last - receivedTo_ > kMaxAhead) break;
        sack.gaps.push_back(
            {static_cast<uint16_t>(first - receivedTo_), static_cast<uint16_t>(last - receivedTo_)});
    }
    if (duplicates_.size() > room) duplicates_.resize(room);
    sack.duplicates = std::exchange(duplicates_, {});
    writeSack(w, sack);
    ack_ = AckState::None;
    ackTimer_ = kNever;
}

// ---- stream reset ---------------------------------------------------------

void SctpAssociation::resetStream(uint16_t id, double now) {
    if (state_ != SctpState::Established || id >= outLimit_) return;
    OutStream& stream = out_[id];
    if (stream.reset != Reset::None) return;
    stream.reset = Reset::Wanted;
    resetWanted_.insert(id);
    flush(now);
}

void SctpAssociation::prepareReset(double now) {
    if (resetWanted_.empty() || resetRequest_ || state_ != SctpState::Established) return;
    std::vector<uint16_t> streams;
    const size_t most = (config_.mtu - kHeaderSize - 20) / 2;
    for (const uint16_t id : resetWanted_) {
        if (streams.size() == most) break;
        if (out_[id].queue.empty()) streams.push_back(id);
    }
    if (streams.empty()) return;
    for (const uint16_t id : streams) {
        resetWanted_.erase(id);
        out_[id].reset = Reset::Requested;
    }
    resetRequest_ = ResetRequest{};
    resetRequest_->lastTsn = ackedTsn_ + outstanding_.size();
    resetRequest_->streams = std::move(streams);
    if (!peerReconfig_) {
        // The other end knows nothing of this, so both directions end here.
        SctpEvent event;
        event.type = SctpEvent::Type::IncomingReset;
        event.streams = resetRequest_->streams;
        finishReset(false);
        events_.push_back(std::move(event));
        return;
    }
    resetTries_ = 0;
    resetRenumber_ = true;
    sendResetRequest(now);
}

void SctpAssociation::sendResetRequest(double now) {
    if (std::exchange(resetRenumber_, false)) resetRequest_->number = nextRequest_++;
    ByteWriter w;
    const size_t start = beginChunk(w, kReconfig);
    const size_t param = beginParam(w, kParamResetOutgoing);
    w.u32(resetRequest_->number);
    w.u32(peerNextRequest_ - 1);
    w.u32(static_cast<uint32_t>(resetRequest_->lastTsn));
    for (const uint16_t id : resetRequest_->streams) w.u16(id);
    endParam(w, param);
    endBlock(w, start);
    queueControl(w);
    resetTimer_ = now + rto();
}

void SctpAssociation::finishReset(bool numbersToo) {
    for (const uint16_t id : resetRequest_->streams) {
        OutStream& stream = out_[id];
        stream.reset = Reset::None;
        if (numbersToo) stream.nextOrdered = stream.nextUnordered = 0;
    }
    SctpEvent event;
    event.type = SctpEvent::Type::OutgoingReset;
    event.streams = std::move(resetRequest_->streams);
    events_.push_back(std::move(event));
    resetRequest_.reset();
    resetTimer_ = kNever;
}

void SctpAssociation::onReconfigResponse(uint32_t number, uint32_t result, double now) {
    if (!resetRequest_ || resetRenumber_ || number != resetRequest_->number) return;
    failures_ = 0;
    switch (result) {
        case kNothingToDo:
        case kPerformed:
            finishReset(true);
            break;
        case kInProgress:
        case kAlreadyInProgress:
            // Some data has not arrived there. Some implementations repeat this
            // answer for the same number, so the next request has another.
            resetRenumber_ = true;
            resetTries_ = 0;
            resetTimer_ = now + rto();
            break;
        default:
            finishReset(false);
            break;
    }
}

uint32_t SctpAssociation::onResetOutgoing(uint64_t lastTsn, const std::vector<uint16_t>& streams) {
    if (lastTsn > receivedTo_) return kInProgress;
    reassembly_->reset(streams);
    SctpEvent event;
    event.type = SctpEvent::Type::IncomingReset;
    event.streams = streams;
    events_.push_back(std::move(event));
    return kPerformed;
}

void SctpAssociation::onReconfig(ByteSpan body, double now) {
    const auto answer = [&](uint32_t number, auto&& decide) {
        uint32_t result = kBadNumber;
        if (number == peerNextRequest_) {
            result = peerLastResult_ = decide();
            ++peerNextRequest_;
        } else if (number == peerNextRequest_ - 1) {
            if (peerLastResult_ == kInProgress) peerLastResult_ = decide();
            result = peerLastResult_;
        }
        ByteWriter w;
        const size_t start = beginChunk(w, kReconfig);
        const size_t param = beginParam(w, kParamReconfigResponse);
        w.u32(number);
        w.u32(result);
        endParam(w, param);
        endBlock(w, start);
        queueControl(w);
    };

    ParamReader params(body);
    Param p;
    for (int count = 0; count < 2 && params.next(p); ++count) {
        ByteReader r(p.value);
        const uint32_t number = r.u32();
        if (!r.ok()) return;
        switch (p.type) {
            case kParamResetOutgoing: {
                r.u32();  // the last request of ours it saw
                const uint32_t lastTsn = r.u32();
                if (!r.ok() || r.left() % 2 != 0) return;
                std::vector<uint16_t> streams;
                streams.reserve(r.left() / 2);
                while (r.left() > 0) streams.push_back(r.u16());
                answer(number, [&] { return onResetOutgoing(unwrap(lastTsn, receivedTo_), streams); });
                break;
            }
            case kParamReconfigResponse: {
                const uint32_t result = r.u32();
                if (r.ok()) onReconfigResponse(number, result, now);
                break;
            }
            case kParamAddOutgoing:
                // Streams are made when something comes in on them.
                answer(number, [] { return static_cast<uint32_t>(kPerformed); });
                break;
            case kParamResetIncoming:
            case kParamResetTsn:
            case kParamAddIncoming:
                answer(number, [] { return static_cast<uint32_t>(kDenied); });
                break;
            default:
                break;
        }
    }
}

}  // namespace bro::net::rtc
