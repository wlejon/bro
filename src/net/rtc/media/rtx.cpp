#include "net/rtc/media/rtx.h"

#include <algorithm>
#include <utility>

namespace bro::net::rtc {

void SentPackets::keep(ByteView packet, Micros now) {
    if (packet.size() < 12) return;
    Source& s = sources_[wire::get32(packet.data() + 8)];
    if (s.ring.empty()) s.ring.resize(kKept);
    s.newest = wire::get16(packet.data() + 2);
    One& one = s.ring[s.newest % kKept];
    one.packet.assign(packet.begin(), packet.end());
    one.sequence = s.newest;
    one.at = one.last = now;
    one.times = 0;
}

const ByteBuffer* SentPackets::again(uint32_t ssrc, uint16_t sequence, Micros apart, Micros now) {
    const auto it = sources_.find(ssrc);
    if (it == sources_.end()) return nullptr;
    One& one = it->second.ring[sequence % kKept];
    if (one.packet.empty() || one.sequence != sequence || now - one.at > kKeptFor || one.times >= kMostTimes) return nullptr;
    if (now - one.last < apart) return nullptr;
    one.last = now;
    ++one.times;
    return &one.packet;
}

const ByteBuffer* SentPackets::filling(uint32_t ssrc, size_t bytes, Micros now) const {
    const auto it = sources_.find(ssrc);
    if (it == sources_.end()) return nullptr;
    const ByteBuffer* best = nullptr;
    for (uint16_t back = 0; back < 32; ++back) {
        const One& one = it->second.ring[static_cast<uint16_t>(it->second.newest - back) % kKept];
        if (one.packet.empty() || now - one.at > 10 * kKeptFor) continue;
        const auto off = [&](const ByteBuffer& b) { return b.size() > bytes ? b.size() - bytes : bytes - b.size(); };
        if (!best || off(one.packet) < off(*best)) best = &one.packet;
    }
    return best;
}

ByteBuffer repeatPayload(ByteView packet) {
    ByteBuffer out;
    const size_t header = rtpHeaderSize(packet);
    if (header == 0) return out;
    out.reserve(2 + packet.size() - header);
    wire::add16(out, wire::get16(packet.data() + 2));
    wire::addBytes(out, packet.subspan(header));
    return out;
}

std::optional<ByteBuffer> unrepeat(const RtpPacket& repeat, uint32_t ssrc, uint8_t payloadType, uint8_t repairedRid,
                                   uint8_t rid) {
    if (repeat.payload.size() < 2) return std::nullopt;
    RtpPacket p = repeat;
    p.sequence = wire::get16(repeat.payload.data());
    p.payload = repeat.payload.subspan(2);
    p.ssrc = ssrc;
    p.payloadType = payloadType;
    for (RtpExtension& e : p.extensions)
        if (repairedRid && e.id == repairedRid) e.id = rid;
    std::erase_if(p.extensions, [](const RtpExtension& e) { return e.id == 0; });
    return p.write();
}

}  // namespace bro::net::rtc
