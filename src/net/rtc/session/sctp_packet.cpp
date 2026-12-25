#include "net/rtc/session/sctp_packet.h"

#include <algorithm>
#include <array>

namespace bro::net::rtc::sctp {

namespace {

constexpr std::array<uint32_t, 256> makeCrcTable() {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int bit = 0; bit < 8; ++bit) c = (c & 1u) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
        table[i] = c;
    }
    return table;
}
constexpr std::array<uint32_t, 256> kCrcTable = makeCrcTable();

uint32_t crcStep(uint32_t crc, ByteSpan bytes) {
    for (const uint8_t b : bytes) crc = (crc >> 8) ^ kCrcTable[(crc ^ b) & 0xFFu];
    return crc;
}

size_t padded(size_t n) { return (n + 3) & ~size_t{3}; }

}  // namespace

uint32_t crc32c(ByteSpan bytes) { return ~crcStep(0xFFFFFFFFu, bytes); }

bool readHeader(ByteSpan packet, Header& out) {
    if (packet.size() < kHeaderSize) return false;
    ByteReader r(packet);
    out.sourcePort = r.u16();
    out.destinationPort = r.u16();
    out.tag = r.u32();
    // The checksum goes lowest byte first, over the packet with zeros in its place.
    const uint32_t given = static_cast<uint32_t>(packet[8]) | (static_cast<uint32_t>(packet[9]) << 8) |
                           (static_cast<uint32_t>(packet[10]) << 16) | (static_cast<uint32_t>(packet[11]) << 24);
    constexpr std::array<uint8_t, 4> zeros{};
    uint32_t crc = crcStep(0xFFFFFFFFu, packet.first(8));
    crc = crcStep(crc, zeros);
    crc = crcStep(crc, packet.subspan(kHeaderSize));
    return ~crc == given;
}

void writeHeader(ByteWriter& w, const Header& h) {
    w.u16(h.sourcePort);
    w.u16(h.destinationPort);
    w.u32(h.tag);
    w.u32(0);
}

Buffer finishPacket(ByteWriter& w) {
    const uint32_t crc = crc32c(w.buffer());
    for (size_t i = 0; i < 4; ++i) w.setU8(8 + i, static_cast<uint8_t>(crc >> (8 * i)));
    return w.take();
}

bool ChunkReader::next(Chunk& out) {
    if (rest_.size() < 4) {
        rest_ = {};
        return false;
    }
    const size_t length = (static_cast<size_t>(rest_[2]) << 8) | rest_[3];
    if (length < 4 || length > rest_.size()) {
        rest_ = {};
        return false;
    }
    out.type = rest_[0];
    out.flags = rest_[1];
    out.whole = rest_.first(length);
    out.body = out.whole.subspan(4);
    rest_ = rest_.subspan(std::min(padded(length), rest_.size()));
    return true;
}

bool ParamReader::next(Param& out) {
    if (rest_.empty()) return false;
    const size_t length = rest_.size() < 4 ? 0 : (static_cast<size_t>(rest_[2]) << 8) | rest_[3];
    if (length < 4 || length > rest_.size()) {
        bad_ = true;
        rest_ = {};
        return false;
    }
    out.type = static_cast<uint16_t>((rest_[0] << 8) | rest_[1]);
    out.whole = rest_.first(length);
    out.value = out.whole.subspan(4);
    rest_ = rest_.subspan(std::min(padded(length), rest_.size()));
    return true;
}

size_t beginChunk(ByteWriter& w, uint8_t type, uint8_t flags) {
    const size_t start = w.size();
    w.u8(type);
    w.u8(flags);
    w.u16(0);
    return start;
}

size_t beginParam(ByteWriter& w, uint16_t type) {
    w.pad4();
    const size_t start = w.size();
    w.u16(type);
    w.u16(0);
    return start;
}

void endParam(ByteWriter& w, size_t start) { w.setU16(start + 2, static_cast<uint16_t>(w.size() - start)); }

void endBlock(ByteWriter& w, size_t start) {
    endParam(w, start);
    w.pad4();
}

bool parseInit(ByteSpan body, Init& out) {
    ByteReader r(body);
    out.tag = r.u32();
    out.window = r.u32();
    out.outStreams = r.u16();
    out.inStreams = r.u16();
    out.firstTsn = r.u32();
    if (!r.ok() || out.tag == 0 || out.outStreams == 0 || out.inStreams == 0) return false;

    bool iData = false;
    bool iForward = false;
    ParamReader params(r.rest());
    Param p;
    while (params.next(p)) {
        switch (p.type) {
            case kParamStateCookie:
                out.cookie.assign(p.value.begin(), p.value.end());
                break;
            case kParamForwardTsn:
                out.forwardTsn = true;
                break;
            case kParamSupportedExtensions:
                for (const uint8_t type : p.value) {
                    if (type == kReconfig) out.reconfig = true;
                    if (type == kForwardTsn) out.forwardTsn = true;
                    if (type == kIData) iData = true;
                    if (type == kIForwardTsn) iForward = true;
                }
                break;
            case kParamIpv4:
            case kParamIpv6:
            case kParamUnrecognized:
            case kParamCookiePreservative:
            case kParamAddressTypes:
                break;
            default:
                // The top two bits say whether to go on, and whether to tell.
                if ((p.type & 0x4000) != 0 && out.unrecognized.size() + p.whole.size() <= 256) {
                    out.unrecognized.insert(out.unrecognized.end(), p.whole.begin(), p.whole.end());
                    out.unrecognized.resize(padded(out.unrecognized.size()));
                }
                if ((p.type & 0x8000) == 0) {
                    out.interleaving = iData && iForward;
                    return true;
                }
                break;
        }
    }
    out.interleaving = iData && iForward;
    return !params.bad();
}

void writeInit(ByteWriter& w, uint8_t type, const Init& init) {
    const size_t start = beginChunk(w, type);
    w.u32(init.tag);
    w.u32(init.window);
    w.u16(init.outStreams);
    w.u16(init.inStreams);
    w.u32(init.firstTsn);
    if (!init.cookie.empty()) {
        const size_t p = beginParam(w, kParamStateCookie);
        w.bytes(init.cookie);
        endParam(w, p);
    }
    if (init.forwardTsn) endParam(w, beginParam(w, kParamForwardTsn));
    const size_t extensions = beginParam(w, kParamSupportedExtensions);
    if (init.reconfig) w.u8(kReconfig);
    if (init.forwardTsn) w.u8(kForwardTsn);
    if (init.interleaving) {
        w.u8(kIData);
        w.u8(kIForwardTsn);
    }
    endParam(w, extensions);
    ParamReader unknown(init.unrecognized);
    Param p;
    while (unknown.next(p)) {
        const size_t at = beginParam(w, kParamUnrecognized);
        w.bytes(p.whole);
        endParam(w, at);
    }
    endBlock(w, start);
}

bool parseData(const Chunk& chunk, Data& out) {
    ByteReader r(chunk.body);
    out.flags = chunk.flags;
    out.tsn = r.u32();
    out.stream = r.u16();
    if (chunk.type == kIData) {
        r.u16();
        out.mid = r.u32();
        const uint32_t either = r.u32();
        const bool first = (chunk.flags & kFlagFirst) != 0;
        out.ppid = first ? either : 0;
        out.fsn = first ? 0 : either;
    } else {
        out.mid = r.u16();
        out.fsn = 0;
        out.ppid = r.u32();
    }
    out.payload = r.rest();
    return r.ok() && !out.payload.empty();
}

void writeData(ByteWriter& w, bool interleaved, const Data& data) {
    const size_t start = beginChunk(w, interleaved ? kIData : kData, data.flags);
    w.u32(data.tsn);
    w.u16(data.stream);
    if (interleaved) {
        w.u16(0);
        w.u32(data.mid);
        w.u32((data.flags & kFlagFirst) != 0 ? data.ppid : data.fsn);
    } else {
        w.u16(static_cast<uint16_t>(data.mid));
        w.u32(data.ppid);
    }
    w.bytes(data.payload);
    endBlock(w, start);
}

bool parseSack(ByteSpan body, Sack& out) {
    ByteReader r(body);
    out.cumulative = r.u32();
    out.window = r.u32();
    const size_t gaps = r.u16();
    const size_t duplicates = r.u16();
    if (!r.ok() || r.left() < 4 * (gaps + duplicates)) return false;
    out.gaps.reserve(gaps);
    for (size_t i = 0; i < gaps; ++i) {
        Sack::Gap gap;
        gap.first = r.u16();
        gap.last = r.u16();
        out.gaps.push_back(gap);
    }
    out.duplicates.reserve(duplicates);
    for (size_t i = 0; i < duplicates; ++i) out.duplicates.push_back(r.u32());
    return true;
}

void writeSack(ByteWriter& w, const Sack& sack) {
    const size_t start = beginChunk(w, kSack);
    w.u32(sack.cumulative);
    w.u32(sack.window);
    w.u16(static_cast<uint16_t>(sack.gaps.size()));
    w.u16(static_cast<uint16_t>(sack.duplicates.size()));
    for (const Sack::Gap& gap : sack.gaps) {
        w.u16(gap.first);
        w.u16(gap.last);
    }
    for (const uint32_t tsn : sack.duplicates) w.u32(tsn);
    endBlock(w, start);
}

bool parseForward(const Chunk& chunk, Forward& out) {
    ByteReader r(chunk.body);
    out.cumulative = r.u32();
    if (!r.ok()) return false;
    const bool interleaved = chunk.type == kIForwardTsn;
    const size_t each = interleaved ? 8 : 4;
    if (r.left() % each != 0) return false;
    out.skipped.reserve(r.left() / each);
    while (r.left() > 0) {
        Forward::Skipped skipped;
        skipped.stream = r.u16();
        if (interleaved) {
            skipped.unordered = (r.u16() & 1) != 0;
            skipped.mid = r.u32();
        } else {
            skipped.mid = r.u16();
        }
        out.skipped.push_back(skipped);
    }
    return true;
}

void writeForward(ByteWriter& w, bool interleaved, const Forward& forward) {
    const size_t start = beginChunk(w, interleaved ? kIForwardTsn : kForwardTsn);
    w.u32(forward.cumulative);
    for (const Forward::Skipped& skipped : forward.skipped) {
        w.u16(skipped.stream);
        if (interleaved) {
            w.u16(skipped.unordered ? 1 : 0);
            w.u32(skipped.mid);
        } else {
            w.u16(static_cast<uint16_t>(skipped.mid));
        }
    }
    endBlock(w, start);
}

}  // namespace bro::net::rtc::sctp
