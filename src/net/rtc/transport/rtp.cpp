#include "net/rtc/transport/rtp.h"

#include <algorithm>
#include <type_traits>

namespace bro::net::rtc {

using namespace wire;

namespace {

constexpr size_t kFixedHeader = 12;
constexpr uint16_t kOneByte = 0xBEDE;
constexpr uint16_t kTwoByte = 0x1000;

constexpr uint8_t kSenderReport = 200;
constexpr uint8_t kReceiverReport = 201;
constexpr uint8_t kSourceDescription = 202;
constexpr uint8_t kGoodbye = 203;
constexpr uint8_t kTransportFeedback = 205;
constexpr uint8_t kPayloadFeedback = 206;
constexpr uint8_t kExtendedReport = 207;
constexpr uint8_t kTimeBlock = 4, kTimeAnswerBlock = 5;  // of an extended report

constexpr size_t kMostItems = 64;
constexpr size_t kMostNacked = 1024;

void readExtensions(uint16_t profile, ByteView d, std::vector<RtpExtension>& out) {
    const bool two = (profile & 0xFFF0) == kTwoByte;
    if (!two && profile != kOneByte) return;
    size_t at = 0;
    while (at < d.size()) {
        if (d[at] == 0) {  // padding
            ++at;
            continue;
        }
        uint8_t id;
        size_t size;
        if (two) {
            if (d.size() - at < 2) return;
            id = d[at];
            size = d[at + 1];
            at += 2;
        } else {
            id = d[at] >> 4;
            size = size_t{d[at] & 0x0Fu} + 1;
            at += 1;
            if (id == 15) return;
        }
        if (size > d.size() - at) return;
        if (id != 0) out.push_back({id, d.subspan(at, size)});
        at += size;
    }
}

ReportBlock readBlock(const uint8_t* p) {
    ReportBlock b;
    b.ssrc = get32(p);
    b.fractionLost = p[4];
    const uint32_t lost = get24(p + 5);
    b.lost = lost & 0x800000 ? static_cast<int32_t>(lost) - 0x1000000 : static_cast<int32_t>(lost);
    b.highest = get32(p + 8);
    b.jitter = get32(p + 12);
    b.lastReport = get32(p + 16);
    b.sinceReport = get32(p + 20);
    return b;
}

void writeBlocks(ByteBuffer& out, const std::vector<ReportBlock>& blocks) {
    for (size_t i = 0; i < std::min<size_t>(blocks.size(), 31); ++i) {
        const ReportBlock& b = blocks[i];
        add32(out, b.ssrc);
        add8(out, b.fractionLost);
        add24(out, static_cast<uint32_t>(std::clamp(b.lost, -0x800000, 0x7FFFFF)) & 0xFFFFFF);
        add32(out, b.highest);
        add32(out, b.jitter);
        add32(out, b.lastReport);
        add32(out, b.sinceReport);
    }
}

size_t begin(ByteBuffer& out, size_t count, uint8_t type) {
    const size_t at = out.size();
    add8(out, 0x80 | static_cast<uint32_t>(count));
    add8(out, type);
    add16(out, 0);
    return at;
}

void end(ByteBuffer& out, size_t at) {
    while ((out.size() - at) % 4 != 0) out.push_back(0);
    put16(out.data() + at + 2, static_cast<uint32_t>((out.size() - at) / 4 - 1));
}

}  // namespace

// --- RTP ---

size_t rtpHeaderSize(ByteView p) {
    if (p.size() < kFixedHeader || p[0] >> 6 != 2) return 0;
    size_t size = kFixedHeader + size_t{p[0] & 0x0Fu} * 4;
    if (p[0] & 0x10) {
        if (p.size() < size + 4) return 0;
        size += 4 + size_t{get16(p.data() + size + 2)} * 4;
    }
    return size <= p.size() ? size : 0;
}

bool looksLikeRtcp(ByteView p) { return p.size() >= 8 && p[0] >> 6 == 2 && p[1] >= 192 && p[1] <= 223; }

std::optional<RtpPacket> RtpPacket::parse(ByteView p) {
    const size_t header = rtpHeaderSize(p);
    if (header == 0) return std::nullopt;
    size_t padding = 0;
    if (p[0] & 0x20) {
        padding = p.back();
        if (padding == 0 || padding > p.size() - header) return std::nullopt;
    }
    RtpPacket r;
    r.marker = p[1] >> 7;
    r.payloadType = p[1] & 0x7F;
    r.sequence = get16(p.data() + 2);
    r.timestamp = get32(p.data() + 4);
    r.ssrc = get32(p.data() + 8);
    const size_t csrcs = p[0] & 0x0F;
    for (size_t i = 0; i < csrcs; ++i) r.csrcs.push_back(get32(p.data() + kFixedHeader + 4 * i));
    if (p[0] & 0x10) {
        const size_t at = kFixedHeader + 4 * csrcs;
        readExtensions(get16(p.data() + at), p.subspan(at + 4, header - at - 4), r.extensions);
    }
    r.payload = p.subspan(header, p.size() - header - padding);
    return r;
}

ByteBuffer RtpPacket::write() const {
    ByteBuffer out;
    out.reserve(kFixedHeader + payload.size() + 64);
    const size_t sources = std::min<size_t>(csrcs.size(), 15);
    add8(out, 0x80 | (extensions.empty() ? 0 : 0x10) | static_cast<uint32_t>(sources));
    add8(out, (marker ? 0x80u : 0u) | (payloadType & 0x7Fu));
    add16(out, sequence);
    add32(out, timestamp);
    add32(out, ssrc);
    for (size_t i = 0; i < sources; ++i) add32(out, csrcs[i]);
    if (!extensions.empty()) {
        const bool two = std::any_of(extensions.begin(), extensions.end(), [](const RtpExtension& e) {
            return e.id > 14 || e.data.empty() || e.data.size() > 16;
        });
        const size_t at = out.size();
        add16(out, two ? kTwoByte : kOneByte);
        add16(out, 0);
        for (const RtpExtension& e : extensions) {
            if (e.id == 0 || e.data.size() > 255) continue;
            if (two) {
                add8(out, e.id);
                add8(out, static_cast<uint32_t>(e.data.size()));
            } else {
                add8(out, static_cast<uint32_t>(e.id << 4) | static_cast<uint32_t>(e.data.size() - 1));
            }
            addBytes(out, e.data);
        }
        while (out.size() % 4 != 0) out.push_back(0);
        put16(out.data() + at + 2, static_cast<uint32_t>((out.size() - at - 4) / 4));
    }
    addBytes(out, payload);
    return out;
}

std::optional<ByteView> RtpPacket::extension(uint8_t id) const {
    for (const RtpExtension& e : extensions)
        if (e.id == id) return e.data;
    return std::nullopt;
}

// --- RTCP ---

namespace {

bool readReport(ByteView body, size_t count, size_t blocksAt, std::vector<ReportBlock>& blocks) {
    if (body.size() < blocksAt + count * 24) return false;
    for (size_t i = 0; i < count; ++i) blocks.push_back(readBlock(body.data() + blocksAt + i * 24));
    return true;
}

bool readDescription(ByteView body, size_t count, std::vector<RtcpItem>& items) {
    size_t at = 0;
    for (size_t i = 0; i < count; ++i) {
        if (body.size() - at < 4) return false;
        const size_t chunk = at;
        SourceDescription d;
        d.ssrc = get32(body.data() + at);
        at += 4;
        for (;;) {
            if (at >= body.size()) return false;
            const uint8_t kind = body[at++];
            if (kind == 0) break;
            if (at >= body.size()) return false;
            const size_t size = body[at++];
            if (size > body.size() - at) return false;
            if (kind == 1) d.cname.assign(body.begin() + static_cast<std::ptrdiff_t>(at),
                                          body.begin() + static_cast<std::ptrdiff_t>(at + size));
            at += size;
        }
        at = std::min(chunk + ((at - chunk + 3) & ~size_t{3}), body.size());
        items.push_back(std::move(d));
    }
    return true;
}

bool readFeedback(uint8_t type, size_t format, ByteView body, std::vector<RtcpItem>& items) {
    if (body.size() < 8) return false;
    const uint32_t sender = get32(body.data()), media = get32(body.data() + 4);
    const ByteView rest = body.subspan(8);
    if (type == kTransportFeedback && format == 1) {
        Nack n{sender, media, {}};
        for (size_t at = 0; at + 4 <= rest.size() && n.sequences.size() < kMostNacked; at += 4) {
            const uint16_t first = get16(rest.data() + at), after = get16(rest.data() + at + 2);
            n.sequences.push_back(first);
            for (int bit = 0; bit < 16; ++bit)
                if (after >> bit & 1) n.sequences.push_back(static_cast<uint16_t>(first + 1 + bit));
        }
        items.push_back(std::move(n));
    } else if (type == kPayloadFeedback && format == 1) {
        items.push_back(KeyFrameRequest{sender, media});
    } else if (type == kPayloadFeedback && format == 4) {
        // FIR names its sources in its entries, of 8 bytes.
        for (size_t at = 0; at + 8 <= rest.size() && items.size() < kMostItems; at += 8)
            items.push_back(KeyFrameRequest{sender, get32(rest.data() + at)});
    }
    return true;
}

bool readExtended(ByteView body, std::vector<RtcpItem>& items) {
    if (body.size() < 4) return false;
    const uint32_t from = get32(body.data());
    for (size_t at = 4; at + 4 <= body.size() && items.size() < kMostItems;) {
        const uint8_t kind = body[at];
        const size_t size = size_t{get16(body.data() + at + 2)} * 4;
        at += 4;
        if (size > body.size() - at) return false;
        const uint8_t* const p = body.data() + at;
        if (kind == kTimeBlock && size >= 8) items.push_back(ReceiverTime{from, get64(p)});
        if (kind == kTimeAnswerBlock)
            for (size_t i = 0; i + 12 <= size && items.size() < kMostItems; i += 12)
                items.push_back(ReceiverTimeAnswer{from, get32(p + i), get32(p + i + 4), get32(p + i + 8)});
        at += size;
    }
    return true;
}

}  // namespace

std::optional<std::vector<RtcpItem>> parseRtcp(ByteView p) {
    std::vector<RtcpItem> items;
    if (p.empty()) return std::nullopt;
    while (!p.empty()) {
        if (p.size() < 4 || p[0] >> 6 != 2 || items.size() >= kMostItems) return std::nullopt;
        const size_t size = (size_t{get16(p.data() + 2)} + 1) * 4;
        if (size > p.size()) return std::nullopt;
        const size_t count = p[0] & 0x1F;
        const uint8_t type = p[1];
        ByteView body = p.subspan(4, size - 4);
        if (p[0] & 0x20) {
            if (body.empty() || body.back() == 0 || body.back() > body.size()) return std::nullopt;
            body = body.first(body.size() - body.back());
        }
        p = p.subspan(size);
        bool good = true;
        switch (type) {
            case kSenderReport: {
                SenderReport r;
                good = body.size() >= 24 && readReport(body, count, 24, r.blocks);
                if (!good) break;
                r.ssrc = get32(body.data());
                r.ntp = get64(body.data() + 4);
                r.timestamp = get32(body.data() + 12);
                r.packets = get32(body.data() + 16);
                r.octets = get32(body.data() + 20);
                items.push_back(std::move(r));
                break;
            }
            case kReceiverReport: {
                ReceiverReport r;
                good = body.size() >= 4 && readReport(body, count, 4, r.blocks);
                if (!good) break;
                r.ssrc = get32(body.data());
                items.push_back(std::move(r));
                break;
            }
            case kSourceDescription: good = readDescription(body, count, items); break;
            case kGoodbye: {
                Goodbye g;
                good = body.size() >= count * 4;
                if (!good) break;
                for (size_t i = 0; i < count; ++i) g.ssrcs.push_back(get32(body.data() + 4 * i));
                items.push_back(std::move(g));
                break;
            }
            case kTransportFeedback:
            case kPayloadFeedback: good = readFeedback(type, count, body, items); break;
            case kExtendedReport: good = readExtended(body, items); break;
            default: break;
        }
        if (!good) return std::nullopt;
    }
    return items;
}

ByteBuffer writeRtcp(const std::vector<RtcpItem>& items) {
    ByteBuffer out;
    for (const RtcpItem& item : items) {
        std::visit(
            [&out](const auto& r) {
                using T = std::decay_t<decltype(r)>;
                size_t at = 0;
                if constexpr (std::is_same_v<T, SenderReport>) {
                    at = begin(out, std::min<size_t>(r.blocks.size(), 31), kSenderReport);
                    add32(out, r.ssrc);
                    add64(out, r.ntp);
                    add32(out, r.timestamp);
                    add32(out, r.packets);
                    add32(out, r.octets);
                    writeBlocks(out, r.blocks);
                } else if constexpr (std::is_same_v<T, ReceiverReport>) {
                    at = begin(out, std::min<size_t>(r.blocks.size(), 31), kReceiverReport);
                    add32(out, r.ssrc);
                    writeBlocks(out, r.blocks);
                } else if constexpr (std::is_same_v<T, SourceDescription>) {
                    const std::string_view name = std::string_view(r.cname).substr(0, 255);
                    at = begin(out, 1, kSourceDescription);
                    add32(out, r.ssrc);
                    add8(out, 1);
                    add8(out, static_cast<uint32_t>(name.size()));
                    addBytes(out, view(name));
                    add8(out, 0);
                } else if constexpr (std::is_same_v<T, Goodbye>) {
                    const size_t count = std::min<size_t>(r.ssrcs.size(), 31);
                    at = begin(out, count, kGoodbye);
                    for (size_t i = 0; i < count; ++i) add32(out, r.ssrcs[i]);
                } else if constexpr (std::is_same_v<T, Nack>) {
                    at = begin(out, 1, kTransportFeedback);
                    add32(out, r.sender);
                    add32(out, r.media);
                    for (size_t i = 0; i < r.sequences.size();) {
                        const uint16_t first = r.sequences[i++];
                        uint32_t after = 0;
                        while (i < r.sequences.size()) {
                            const uint16_t step = static_cast<uint16_t>(r.sequences[i] - first);
                            if (step == 0 || step > 16) break;
                            after |= 1u << (step - 1);
                            ++i;
                        }
                        add16(out, first);
                        add16(out, after);
                    }
                } else if constexpr (std::is_same_v<T, ReceiverTime>) {
                    at = begin(out, 0, kExtendedReport);
                    add32(out, r.ssrc);
                    add8(out, kTimeBlock);
                    add8(out, 0);
                    add16(out, 2);
                    add64(out, r.ntp);
                } else if constexpr (std::is_same_v<T, ReceiverTimeAnswer>) {
                    at = begin(out, 0, kExtendedReport);
                    add32(out, r.ssrc);
                    add8(out, kTimeAnswerBlock);
                    add8(out, 0);
                    add16(out, 3);
                    add32(out, r.to);
                    add32(out, r.last);
                    add32(out, r.since);
                } else {
                    at = begin(out, 1, kPayloadFeedback);
                    add32(out, r.sender);
                    add32(out, r.media);
                }
                end(out, at);
            },
            item);
    }
    return out;
}

}  // namespace bro::net::rtc
