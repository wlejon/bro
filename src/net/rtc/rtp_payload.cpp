#include "net/rtc/rtp_payload.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr Micros kPatience = 400'000;   // for a packet that is missing
constexpr Micros kAskEvery = 500'000;   // for a key frame
constexpr size_t kMostParts = 4096;

struct Descriptor {
    size_t size = 0;
    bool start = false;
    bool key = false;
};

std::optional<Descriptor> readVp8(ByteView p) {
    if (p.empty()) return std::nullopt;
    Descriptor d;
    size_t at = 1;
    const uint8_t first = p[0];
    if (first & 0x80) {
        if (p.size() < 2) return std::nullopt;
        const uint8_t more = p[1];
        at = 2;
        if (more & 0x80) {
            if (at >= p.size()) return std::nullopt;
            at += (p[at] & 0x80) ? 2 : 1;
        }
        if (more & 0x40) ++at;
        if (more & 0x30) ++at;
    }
    if (at >= p.size()) return std::nullopt;
    d.size = at;
    d.start = (first & 0x10) != 0 && (first & 0x07) == 0;
    d.key = d.start && (p[at] & 1) == 0;
    return d;
}

std::optional<Descriptor> readVp9(ByteView p) {
    if (p.empty()) return std::nullopt;
    const uint8_t first = p[0];
    const bool picture = first & 0x80, predicted = first & 0x40, layers = first & 0x20, flexible = first & 0x10;
    size_t at = 1;
    const auto have = [&](size_t n) { return at + n <= p.size(); };
    if (picture) {
        if (!have(1)) return std::nullopt;
        at += (p[at] & 0x80) ? 2 : 1;
    }
    bool upperLayer = false;
    if (layers) {
        if (!have(1)) return std::nullopt;
        upperLayer = (p[at] >> 1 & 7) != 0;
        at += flexible ? 1 : 2;
    }
    if (flexible && predicted) {
        for (int i = 0; i < 3; ++i) {
            if (!have(1)) return std::nullopt;
            if ((p[at++] & 1) == 0) break;
        }
    }
    if (first & 0x02) {
        if (!have(1)) return std::nullopt;
        const uint8_t s = p[at++];
        if (s & 0x10) at += static_cast<size_t>((s >> 5) + 1) * 4;
        if (s & 0x08) {
            if (!have(1)) return std::nullopt;
            for (int n = p[at++]; n > 0; --n) {
                if (!have(1)) return std::nullopt;
                at += 1 + static_cast<size_t>(p[at] >> 2 & 3);
            }
        }
    }
    if (at >= p.size()) return std::nullopt;
    Descriptor d;
    d.size = at;
    d.start = (first & 0x08) != 0 && !upperLayer;
    d.key = d.start && !predicted;
    return d;
}

}  // namespace

std::vector<ByteBuffer> packetizeFrame(VideoPayload kind, ByteView frame, bool key, uint16_t picture, size_t most) {
    std::vector<ByteBuffer> out;
    if (frame.empty()) return out;
    const size_t header = kind == VideoPayload::Vp8 ? 4 : 3;
    const size_t room = std::max<size_t>(most, header + 100) - header;
    // Of about the same size, so that none is left tiny.
    const size_t count = (frame.size() + room - 1) / room;
    const size_t each = (frame.size() + count - 1) / count;
    for (size_t at = 0; at < frame.size(); at += each) {
        const ByteView piece = frame.subspan(at, std::min(each, frame.size() - at));
        const bool first = at == 0, last = at + piece.size() == frame.size();
        ByteBuffer b;
        b.reserve(header + piece.size());
        if (kind == VideoPayload::Vp8) {
            wire::add8(b, 0x80u | (first ? 0x10u : 0u));
            wire::add8(b, 0x80u);
        } else {
            wire::add8(b, 0x80u | (key ? 0u : 0x40u) | (first ? 0x08u : 0u) | (last ? 0x04u : 0u));
        }
        wire::add16(b, 0x8000u | (picture & 0x7FFFu));
        wire::addBytes(b, piece);
        out.push_back(std::move(b));
    }
    return out;
}

void FrameAssembler::insert(const RtpPacket& packet, Micros now) {
    heard_ = true;
    const int64_t sequence = sequences_.take(packet.sequence);
    if (next_ && sequence < *next_) return;
    const auto d = kind_ == VideoPayload::Vp8 ? readVp8(packet.payload) : readVp9(packet.payload);
    Part part;
    part.timestamp = packet.timestamp;
    part.end = packet.marker;
    part.at = now;
    if (d) {
        part.start = d->start;
        part.key = d->key;
        part.payload.assign(packet.payload.begin() + static_cast<ptrdiff_t>(d->size), packet.payload.end());
    }
    parts_.emplace(sequence, std::move(part));
    if (parts_.size() > kMostParts) {
        parts_.clear();
        next_.reset();
        needKey_ = true;
    }
}

FrameAssembler::Parts::iterator FrameAssembler::endOf(Parts::iterator first) {
    int64_t sequence = first->first;
    for (auto it = first; it != parts_.end() && it->first == sequence; ++it, ++sequence) {
        if (it->second.timestamp != first->second.timestamp) return parts_.end();
        if (it->second.end) return it;
    }
    return parts_.end();
}

VideoFrameData FrameAssembler::takeFrame(Parts::iterator first, Parts::iterator last) {
    VideoFrameData frame;
    frame.timestamp = first->second.timestamp;
    frame.key = first->second.key;
    const auto end = std::next(last);
    for (auto it = first; it != end; ++it)
        frame.bytes.insert(frame.bytes.end(), it->second.payload.begin(), it->second.payload.end());
    next_ = last->first + 1;
    parts_.erase(parts_.begin(), end);
    return frame;
}

std::optional<VideoFrameData> FrameAssembler::next(Micros now) {
    while (!needKey_ && !parts_.empty()) {
        const auto first = parts_.begin();
        const bool follows = next_ && first->first == *next_;
        if (follows && !first->second.start) {
            // Nothing begins here: filling, or a frame that came in part.
            ++*next_;
            const bool filling = first->second.payload.empty();
            parts_.erase(first);
            if (!filling) needKey_ = true;
            continue;
        }
        if (follows)
            if (const auto last = endOf(first); last != parts_.end()) return takeFrame(first, last);
        // Something is missing; whatever came after it waits.
        if (now - first->second.at < kPatience) return std::nullopt;
        ++dropped_;
        needKey_ = true;
    }
    for (auto it = parts_.begin(); it != parts_.end(); ++it) {
        if (!it->second.start || !it->second.key) continue;
        const auto last = endOf(it);
        if (last == parts_.end()) continue;
        needKey_ = false;
        askAt_ = 0;
        return takeFrame(it, last);
    }
    // Only a key frame may still be of use.
    while (!parts_.empty() && now - parts_.begin()->second.at > 2 * kPatience) parts_.erase(parts_.begin());
    return std::nullopt;
}

bool FrameAssembler::wantsKeyFrame(Micros now) {
    if (!needKey_ || !heard_ || now < askAt_) return false;
    askAt_ = now + kAskEvery;
    return true;
}

Micros FrameAssembler::wake() const {
    if (!heard_) return std::numeric_limits<Micros>::max();
    if (needKey_) return askAt_;
    return parts_.empty() ? std::numeric_limits<Micros>::max() : parts_.begin()->second.at + kPatience;
}

}  // namespace bro::net::rtc
