// Data going out: queues, packets, congestion control, what a SACK tells,
// sending again, and giving up on messages that may be given up on.

#include "net/rtc/session/sctp_association.h"

#include <algorithm>
#include <map>
#include <utility>

namespace bro::net::rtc {

using namespace sctp;

namespace {
constexpr size_t kMaxOutstanding = 30000;  // a gap in a SACK has 16 bits
constexpr size_t kSmallestCut = 256;       // a message is not cut to fill less than this
}  // namespace

// ---- queueing -------------------------------------------------------------

SctpSendResult SctpAssociation::send(uint16_t id, uint32_t ppid, Buffer data, const SctpSendOptions& options,
                                     double now) {
    if (state_ != SctpState::Established) return SctpSendResult::NotOpen;
    if (id >= outLimit_) return SctpSendResult::BadStream;
    if (data.empty()) return SctpSendResult::Empty;
    if (options.counted && queuedTotal_ + data.size() > config_.maxQueued) return SctpSendResult::QueueFull;
    OutStream& stream = out_[id];
    if (stream.reset != Reset::None) return SctpSendResult::NotOpen;

    OutMessage message;
    message.id = nextMessage_++;
    message.ppid = ppid;
    message.unordered = options.unordered;
    message.counted = options.counted;
    message.policy.maxRetransmits = options.maxRetransmits;
    if (options.lifetimeMs) message.policy.expires = now + *options.lifetimeMs;
    const size_t size = data.size();
    message.data = std::make_shared<const Buffer>(std::move(data));

    if (stream.queue.empty()) {
        stream.pass = std::max(stream.pass, virtualTime_);
        ready_.insert({stream.pass, id});
    }
    stream.queue.push_back(std::move(message));
    if (options.counted) stream.queued += size;
    queuedTotal_ += size;
    flush(now);
    return SctpSendResult::Ok;
}

size_t SctpAssociation::queued(uint16_t id) const {
    const auto it = out_.find(id);
    return it == out_.end() ? 0 : it->second.queued;
}

void SctpAssociation::setWeight(uint16_t id, uint16_t weight) {
    if (!over_) out_[id].weight = std::max<double>(weight, 1);
}

std::vector<uint16_t> SctpAssociation::takeDrained() {
    std::vector<uint16_t> ids(drained_.begin(), drained_.end());
    drained_.clear();
    return ids;
}

void SctpAssociation::drained(uint16_t id, OutStream& stream, size_t bytes, bool counted) {
    queuedTotal_ -= bytes;
    if (!counted) return;
    stream.queued -= bytes;
    drained_.insert(id);
}

/// The message at the front is out of the queue, all sent or given up.
void SctpAssociation::messageDone(uint16_t id, OutStream& stream) {
    const OutMessage& message = stream.queue.front();
    drained(id, stream, message.data->size() - message.sent, message.counted);
    stream.queue.pop_front();
    midMessage_.reset();
    if (stream.queue.empty()) ready_.erase({stream.pass, id});
}

/// The stream whose turn it is, once messages that are too late are gone.
SctpAssociation::OutStream* SctpAssociation::nextStream(double now) {
    while (!ready_.empty()) {
        const uint16_t id = midMessage_ ? *midMessage_ : ready_.begin()->second;
        OutStream& stream = out_[id];
        const OutMessage& message = stream.queue.front();
        if (now <= message.policy.expires || (message.sent > 0 && !peerForwardTsn_)) return &stream;
        if (message.sent > 0) {
            abandon(message.id, outstanding_.size());
            updateForward(now);
        } else {
            messageDone(id, stream);
        }
    }
    return nullptr;
}

// ---- packets --------------------------------------------------------------

bool SctpAssociation::mayTransmit() const {
    return state_ == SctpState::Established || state_ == SctpState::ShutdownPending ||
           state_ == SctpState::ShutdownReceived;
}

bool SctpAssociation::windowOpen(size_t wire) const {
    // With nothing on its way one chunk goes whatever the window says, to find
    // out when it opens.
    return flight_ == 0 || flight_ + wire <= peerWindow_;
}

void SctpAssociation::writeChunk(ByteWriter& w, const OutChunk& chunk) const {
    Data data;
    data.tsn = static_cast<uint32_t>(chunk.tsn);
    data.stream = chunk.stream;
    data.mid = chunk.mid;
    data.fsn = chunk.fsn;
    data.ppid = chunk.ppid;
    data.flags = chunk.flags;
    data.payload = ByteSpan(*chunk.data).subspan(chunk.offset, chunk.size);
    writeData(w, interleaved_, data);
}

SctpAssociation::Append SctpAssociation::appendLost(ByteWriter& w, size_t& from, bool& pastWindow, double now) {
    if (lost_ == 0) return Append::Nothing;
    while (from < outstanding_.size() && outstanding_[from].state != ChunkState::Lost) ++from;
    if (from == outstanding_.size()) return Append::Nothing;
    OutChunk& chunk = outstanding_[from];
    if (w.size() + chunk.wire > config_.mtu) return Append::NoRoom;
    if (!pastWindow && (flight_ >= cwnd_ || !windowOpen(chunk.wire))) return Append::Nothing;
    chunk.state = ChunkState::InFlight;
    chunk.sentAt = now;
    chunk.floor = ackedTsn_ + outstanding_.size();
    chunk.missing = 0;
    ++chunk.sends;
    --lost_;
    flight_ += chunk.wire;
    writeChunk(w, chunk);
    return Append::Done;
}

SctpAssociation::Append SctpAssociation::appendNew(ByteWriter& w, double now) {
    if (outstanding_.size() >= kMaxOutstanding || flight_ >= cwnd_) return Append::Nothing;
    OutStream* const stream = nextStream(now);
    if (stream == nullptr || outstanding_.size() >= kMaxOutstanding) return Append::Nothing;
    const uint16_t id = midMessage_ ? *midMessage_ : ready_.begin()->second;
    OutMessage& message = stream->queue.front();

    const size_t header = interleaved_ ? kIDataHeader : kDataHeader;
    const size_t left = message.data->size() - message.sent;
    const size_t room = config_.mtu - std::min(w.size(), config_.mtu);
    if (room < header + 4) return Append::NoRoom;
    const size_t fits = (room - header) & ~size_t{3};
    if (left > fits && fits < kSmallestCut) return Append::NoRoom;
    const size_t size = std::min(left, fits);
    const size_t wire = header + ((size + 3) & ~size_t{3});
    if (!windowOpen(wire)) return Append::Nothing;

    if (message.sent == 0) message.mid = message.unordered ? stream->nextUnordered++ : stream->nextOrdered++;
    OutChunk chunk;
    chunk.data = message.data;
    chunk.offset = message.sent;
    chunk.size = size;
    chunk.wire = wire;
    chunk.message = message.id;
    chunk.tsn = chunk.floor = ackedTsn_ + 1 + outstanding_.size();
    chunk.sentAt = now;
    chunk.ppid = message.ppid;
    chunk.mid = message.unordered && !interleaved_ ? 0 : message.mid;
    chunk.fsn = message.fsn++;
    chunk.stream = id;
    chunk.policy = message.policy;
    if (message.unordered) chunk.flags |= kFlagUnordered;
    if (message.sent == 0) chunk.flags |= kFlagFirst;
    if (size == left) chunk.flags |= kFlagLast;
    writeChunk(w, chunk);
    flight_ += wire;
    outstanding_.push_back(std::move(chunk));

    message.sent += size;
    drained(id, *stream, size, message.counted);
    ready_.erase({stream->pass, id});
    virtualTime_ = std::max(virtualTime_, stream->pass);
    stream->pass += static_cast<double>(wire) / stream->weight;
    ready_.insert({stream->pass, id});
    if (size == left) {
        messageDone(id, *stream);
    } else if (!interleaved_) {
        midMessage_ = id;
    }
    return Append::Done;
}

void SctpAssociation::flush(double now) {
    if (over_) return;
    if (mayTransmit()) {
        if (flight_ == 0 && now - lastDataAt_ > rto()) {
            // After a silence the path is not what it was.
            cwnd_ = std::max(cwnd_ / 2, std::min(cwnd_, 4 * config_.mtu));
            lastDataAt_ = now;
        }
        prepareReset(now);
    }
    bool pastWindow = std::exchange(fastPacket_, false);
    size_t lostFrom = 0;
    for (;;) {
        ByteWriter w;
        writeHeader(w, {config_.localPort, config_.remotePort, peerTag_});
        while (!control_.empty() &&
               (w.size() == kHeaderSize || w.size() + control_.front().size() <= config_.mtu)) {
            w.bytes(control_.front());
            control_.pop_front();
        }
        if (reassembly_ && (ack_ == AckState::Now || (ack_ == AckState::Delayed && mayTransmit() &&
                                                      (lost_ > 0 || !ready_.empty())))) {
            appendSack(w);
        }
        if (mayTransmit()) {
            if (forwardDue_) appendForward(w, now);
            Append got = Append::Done;
            bool any = false;
            while (got == Append::Done) {
                got = appendLost(w, lostFrom, pastWindow, now);
                any = any || got == Append::Done;
            }
            pastWindow = false;
            if (got == Append::Nothing) {
                got = Append::Done;
                while (got == Append::Done) {
                    got = appendNew(w, now);
                    any = any || got == Append::Done;
                }
            }
            if (any) {
                lastDataAt_ = now;
                if (dataTimer_ == kNever) dataTimer_ = now + rto();
            }
        }
        if (w.size() == kHeaderSize) {
            // Looking for something to send may have found a message to give up.
            if (forwardDue_ && mayTransmit()) continue;
            break;
        }
        packets_.push_back(finishPacket(w));
    }
    if (mayTransmit()) {
        if (!outstanding_.empty() && dataTimer_ == kNever) dataTimer_ = now + rto();
        // The last message of a stream may just have gone out.
        if (!resetWanted_.empty() && !resetRequest_) {
            prepareReset(now);
            if (!control_.empty()) {
                ByteWriter w;
                writeHeader(w, {config_.localPort, config_.remotePort, peerTag_});
                w.bytes(control_.front());
                control_.pop_front();
                packets_.push_back(finishPacket(w));
            }
        }
        advanceShutdown(now);
    }
}

// ---- what a SACK tells ----------------------------------------------------

void SctpAssociation::acked(OutChunk& chunk, double now) {
    if (chunk.state != ChunkState::InFlight && chunk.state != ChunkState::Lost) return;
    if (chunk.state == ChunkState::InFlight) flight_ -= chunk.wire;
    else --lost_;
    chunk.state = ChunkState::Acked;
    newlyAcked_ += chunk.wire;
    if (chunk.tsn > newestAcked_) {
        newestAcked_ = chunk.tsn;
        // One sent twice does not say which of the two was answered.
        rttSample_ = chunk.sends == 1 ? now - chunk.sentAt : -1;
    }
}

void SctpAssociation::onSack(const Sack& sack, bool withGaps, double now) {
    const uint64_t cumulative = unwrap(sack.cumulative, ackedTsn_);
    if (cumulative < ackedTsn_) return;                        // overtaken by a later one
    if (cumulative > ackedTsn_ + outstanding_.size()) return;  // of what was never sent

    const size_t flightBefore = flight_;
    const bool advanced = cumulative > ackedTsn_;
    newlyAcked_ = 0;
    newestAcked_ = 0;
    rttSample_ = -1;
    failures_ = 0;
    if (state_ == SctpState::Established) {
        heartbeatWaiting_ = false;
        heartbeatTimer_ = now + config_.heartbeatEvery;
    }

    while (ackedTsn_ < cumulative) {
        acked(outstanding_.front(), now);
        outstanding_.pop_front();
        ++ackedTsn_;
    }

    size_t reported = 0;  // chunks before this index are told of, one way or the other
    if (withGaps) {
        peerWindow_ = sack.window;
        size_t i = 0;
        const auto notThere = [&](size_t until) {
            for (; i < std::min(until, outstanding_.size()); ++i) {
                OutChunk& chunk = outstanding_[i];
                if (chunk.state != ChunkState::Acked) continue;
                // The other end took back what it had said it has.
                chunk.state = ChunkState::InFlight;
                chunk.missing = 0;
                chunk.floor = ackedTsn_ + outstanding_.size();
                flight_ += chunk.wire;
            }
        };
        size_t before = 0;
        for (const Sack::Gap& gap : sack.gaps) {
            if (gap.first <= before || gap.last < gap.first) break;
            before = gap.last;
            notThere(static_cast<size_t>(gap.first) - 1);
            for (; i < std::min<size_t>(gap.last, outstanding_.size()); ++i) acked(outstanding_[i], now);
            reported = i;
        }
        notThere(outstanding_.size());
    }

    if (rttSample_ >= 0) {
        measured(rttSample_);
        backoff_ = 0;
    }
    if (advanced) backoff_ = 0;

    if (advanced && recovering_ && ackedTsn_ >= recoverTo_) {
        recovering_ = false;
        partialAcked_ = 0;
    }
    if (advanced && !recovering_ && newlyAcked_ > 0) {
        // Only a window that was used says anything about a larger one.
        const bool used = flightBefore + config_.mtu >= cwnd_;
        if (cwnd_ <= ssthresh_) {
            if (used) cwnd_ += std::min(newlyAcked_, config_.mtu);
        } else {
            partialAcked_ += newlyAcked_;
            if (partialAcked_ >= cwnd_) {
                partialAcked_ -= cwnd_;
                if (used) cwnd_ += config_.mtu;
            }
        }
        if (flight_ == 0) partialAcked_ = 0;
    }

    // A chunk is lost when three SACKs tell of later ones and not of it.
    bool lostSome = false;
    for (size_t i = 0; i < std::min(reported, outstanding_.size()); ++i) {
        OutChunk& chunk = outstanding_[i];
        if (chunk.state != ChunkState::InFlight) continue;
        const bool overtaken = newestAcked_ > chunk.floor;
        const bool stillOut = recovering_ && advanced && chunk.sends == 1;
        if (!overtaken && !stillOut) continue;
        if (++chunk.missing >= 3) lostSome = lose(i, now) || lostSome;
    }
    if (lostSome) {
        if (!recovering_) {
            recovering_ = true;
            recoverTo_ = ackedTsn_ + outstanding_.size();
            ssthresh_ = std::max(cwnd_ / 2, 4 * config_.mtu);
            cwnd_ = ssthresh_;
            partialAcked_ = 0;
        }
        fastPacket_ = true;
    }

    updateForward(now);
    if (outstanding_.empty()) dataTimer_ = kNever;
    else if (advanced || dataTimer_ == kNever) dataTimer_ = now + rto();
}

void SctpAssociation::onRetransmitTimeout(double now) {
    dataTimer_ = kNever;
    if (outstanding_.empty()) return;
    if (failedOnceMore("the other end does not answer")) return;
    ssthresh_ = std::max(cwnd_ / 2, 4 * config_.mtu);
    cwnd_ = config_.mtu;
    partialAcked_ = 0;
    recovering_ = false;
    // Giving up on a message may add a chunk at the end, which is not in flight.
    for (size_t i = 0; i < outstanding_.size(); ++i) {
        if (outstanding_[i].state == ChunkState::InFlight) lose(i, now);
    }
    forwardSent_ = ackedTsn_;
    updateForward(now);
    dataTimer_ = now + rto();
}

// ---- giving up ------------------------------------------------------------

/// Marks a chunk in flight as lost, or its message as given up when it has had
/// its chances. True either way: the network dropped something.
bool SctpAssociation::lose(size_t index, double now) {
    OutChunk& chunk = outstanding_[index];
    const bool spent = chunk.policy.maxRetransmits && chunk.sends > *chunk.policy.maxRetransmits;
    if (peerForwardTsn_ && (spent || now > chunk.policy.expires)) {
        abandon(chunk.message, index);
        return true;
    }
    chunk.state = ChunkState::Lost;
    chunk.missing = 0;
    flight_ -= chunk.wire;
    ++lost_;
    return true;
}

/// Gives up on a message: its chunks from `near` in both directions, and what
/// is still queued of it.
void SctpAssociation::abandon(uint64_t message, size_t near) {
    bool allSent = false;
    const auto drop = [&](OutChunk& chunk) {
        if (chunk.state == ChunkState::InFlight) flight_ -= chunk.wire;
        if (chunk.state == ChunkState::Lost) --lost_;
        chunk.state = ChunkState::Abandoned;
        chunk.data.reset();
        allSent = allSent || (chunk.flags & kFlagLast) != 0;
    };
    for (size_t i = std::min(near + 1, outstanding_.size()); i-- > 0;) {
        OutChunk& chunk = outstanding_[i];
        if (chunk.message != message) continue;
        drop(chunk);
        if ((chunk.flags & kFlagFirst) != 0) break;
    }
    for (size_t i = near + 1; i < outstanding_.size() && !allSent; ++i) {
        OutChunk& chunk = outstanding_[i];
        if (chunk.message == message) drop(chunk);
    }
    if (allSent) return;

    // Not all of it was sent. The other end may have acknowledged everything
    // that was, so one more number is used up, for it to be told to skip.
    for (const auto& [pass, id] : ready_) {
        OutStream& stream = out_[id];
        const OutMessage& front = stream.queue.front();
        if (front.id != message) continue;
        OutChunk end;
        end.message = message;
        end.tsn = end.floor = ackedTsn_ + 1 + outstanding_.size();
        end.sentAt = 0;
        end.ppid = front.ppid;
        end.mid = front.unordered && !interleaved_ ? 0 : front.mid;
        end.fsn = front.fsn;
        end.stream = id;
        end.flags = static_cast<uint8_t>(kFlagLast | (front.unordered ? kFlagUnordered : 0));
        end.state = ChunkState::Abandoned;
        outstanding_.push_back(std::move(end));
        messageDone(id, stream);
        return;
    }
}

void SctpAssociation::updateForward(double now) {
    size_t given = 0;
    while (given < outstanding_.size() && outstanding_[given].state == ChunkState::Abandoned) ++given;
    forwardTo_ = ackedTsn_ + given;
    forwardDue_ = given > 0 && (forwardTo_ > forwardSent_ || now - forwardSentAt_ > std::max(srtt_, 50.0));
}

void SctpAssociation::appendForward(ByteWriter& w, double now) {
    const size_t each = interleaved_ ? 8 : 4;
    if (w.size() + 8 + each > config_.mtu) return;  // in the next packet
    const size_t most = (config_.mtu - w.size() - 8) / each;
    Forward forward;
    std::map<std::pair<uint16_t, bool>, uint32_t> last;
    uint64_t to = ackedTsn_;
    for (const OutChunk& chunk : outstanding_) {
        if (chunk.tsn > forwardTo_) break;
        const bool unordered = (chunk.flags & kFlagUnordered) != 0;
        if (interleaved_ || !unordered) {
            const std::pair<uint16_t, bool> key{chunk.stream, unordered};
            const auto it = last.find(key);
            if (it != last.end()) {
                // Chunks lie in the order they were sent, not that of their messages.
                if (static_cast<int32_t>(chunk.mid - it->second) > 0) it->second = chunk.mid;
            } else {
                if (last.size() == most) break;
                last.emplace(key, chunk.mid);
            }
        }
        to = chunk.tsn;
    }
    forward.cumulative = static_cast<uint32_t>(to);
    for (const auto& [key, mid] : last) forward.skipped.push_back({key.first, key.second, mid});
    writeForward(w, interleaved_, forward);
    forwardSent_ = to;
    forwardSentAt_ = now;
    forwardDue_ = false;
}

}  // namespace bro::net::rtc
