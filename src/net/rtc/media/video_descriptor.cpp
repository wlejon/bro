#include "net/rtc/media/video_descriptor.h"

#include "net/rtc/media/video_units.h"

#include <algorithm>

namespace bro::net::rtc {

using namespace wire;

namespace {

/// Reads on, and knows when it went past the end.
struct Reader {
    ByteView p;
    size_t at = 0;
    bool good = true;
    uint8_t take() {
        if (at >= p.size()) {
            good = false;
            return 0;
        }
        return p[at++];
    }
    void skip(size_t n) {
        if (n > p.size() - std::min(at, p.size())) good = false;
        else at += n;
    }
};

void readPicture(Reader& r, VideoDescriptor& d) {
    const uint8_t first = r.take();
    if (first & 0x80) {
        d.picture = static_cast<uint16_t>((first & 0x7F) << 8 | r.take());
        d.pictureBits = 15;
    } else {
        d.picture = first;
        d.pictureBits = 7;
    }
}

std::optional<VideoDescriptor> readVp8(ByteView p) {
    Reader r{p};
    VideoDescriptor d;
    const uint8_t first = r.take();
    if (first & 0x80) {
        const uint8_t more = r.take();
        if (more & 0x80) readPicture(r, d);
        if (more & 0x40) d.base = r.take();
        if (more & 0x30) {
            const uint8_t layer = r.take();
            if (more & 0x20) {
                d.temporal = static_cast<uint8_t>(layer >> 6);
                d.sync = (layer & 0x20) != 0;
            }
        }
    }
    if (!r.good || r.at >= p.size()) return std::nullopt;
    d.size = r.at;
    d.start = (first & 0x10) != 0 && (first & 0x07) == 0;
    d.key = d.start && (p[r.at] & 1) == 0;
    return d;
}

std::optional<VideoDescriptor> readVp9(ByteView p) {
    Reader r{p};
    VideoDescriptor d;
    const uint8_t first = r.take();
    const bool predicted = first & 0x40, layers = first & 0x20, flexible = first & 0x10;
    if (first & 0x80) readPicture(r, d);
    if (layers) {
        const uint8_t layer = r.take();
        d.temporal = static_cast<uint8_t>(layer >> 5);
        // (Its switching point says what later pictures need, not this one.)
        d.spatial = static_cast<uint8_t>(layer >> 1 & 7);
        d.onLower = (layer & 1) != 0;
        if (!flexible) d.base = r.take();
    }
    if (flexible && predicted) {
        for (int i = 0; i < 3; ++i) {
            const uint8_t back = r.take();
            d.back.push_back(static_cast<uint8_t>(back >> 1));
            if (!(back & 1)) break;
        }
    }
    if (first & 0x02) {
        const uint8_t s = r.take();
        if (s & 0x10) r.skip(static_cast<size_t>((s >> 5) + 1) * 4);
        if (s & 0x08)
            for (int n = r.take(); n > 0 && r.good; --n) r.skip(static_cast<size_t>(r.take() >> 2 & 3));
    }
    if (!r.good || r.at >= p.size()) return std::nullopt;
    d.size = r.at;
    d.start = (first & 0x08) != 0;
    d.end = (first & 0x04) != 0;
    d.key = !predicted && !d.onLower;
    return d;
}

/// VP9's scalability structure: the sizes of the layers, and which picture of
/// the pattern (libvpx's 0101 and 0212) needs which.
void addStructure(ByteBuffer& b, const FrameLayers& l) {
    struct Place {
        uint8_t temporal;
        bool sync;
        uint8_t back;
    };
    static constexpr Place kOne[] = {{0, false, 1}};
    static constexpr Place kTwo[] = {{0, false, 2}, {1, true, 1}};
    static constexpr Place kThree[] = {{0, false, 4}, {2, true, 1}, {1, true, 2}, {2, true, 1}};
    const uint32_t many = std::clamp<uint32_t>(l.spatialCount, 1, 5);
    add8(b, (many - 1) << 5 | 0x18);
    for (uint32_t i = 0; i < many; ++i) {
        add16(b, l.widths[i]);
        add16(b, l.heights[i]);
    }
    const auto pattern = [&](const Place* places, uint32_t count) {
        add8(b, count);
        for (uint32_t i = 0; i < count; ++i) {
            add8(b, static_cast<uint32_t>(places[i].temporal) << 5 | (places[i].sync ? 0x10u : 0u) | 1u << 2);
            add8(b, places[i].back);
        }
    };
    if (l.temporalCount >= 3) pattern(kThree, 4);
    else if (l.temporalCount == 2) pattern(kTwo, 2);
    else pattern(kOne, 1);
}

}  // namespace

std::optional<VideoDescriptor> VideoDescriptor::read(VideoPayload kind, ByteView payload) {
    if (payload.empty()) return std::nullopt;
    switch (kind) {
        case VideoPayload::Vp8: return readVp8(payload);
        case VideoPayload::Vp9: return readVp9(payload);
        case VideoPayload::H264: return readH264(payload);
        case VideoPayload::Av1: return readAv1(payload);
    }
    return std::nullopt;
}

VideoPayload videoPayloadOf(const RtpCodec& codec) {
    return codec.isNamed("VP9")    ? VideoPayload::Vp9
           : codec.isNamed("H264") ? VideoPayload::H264
           : codec.isNamed("AV1")  ? VideoPayload::Av1
                                   : VideoPayload::Vp8;
}

const char* payloadName(VideoPayload kind) {
    switch (kind) {
        case VideoPayload::Vp8: break;
        case VideoPayload::Vp9: return "VP9";
        case VideoPayload::H264: return "H264";
        case VideoPayload::Av1: return "AV1";
    }
    return "VP8";
}

ByteBuffer joinFrame(VideoPayload kind, const std::vector<ByteView>& pieces) {
    if (kind == VideoPayload::H264) return joinH264(pieces);
    if (kind == VideoPayload::Av1) return joinAv1(pieces);
    ByteBuffer out;
    size_t size = 0;
    for (const ByteView p : pieces) size += p.size();
    out.reserve(size);
    for (const ByteView p : pieces) addBytes(out, p);
    return out;
}

std::vector<ByteBuffer> packetizeFrame(VideoPayload kind, ByteView frame, bool key, const FrameLayers& layers,
                                       const PictureNumbers& numbers, size_t most) {
    std::vector<ByteBuffer> out;
    if (kind == VideoPayload::H264) return packetizeH264(frame, most);
    if (frame.empty() || kind == VideoPayload::Av1) return out;
    const bool layered = layers.temporalCount > 1 || layers.spatialCount > 1;
    const bool structure = kind == VideoPayload::Vp9 && key && layers.spatial == 0 && layers.widths[0] != 0;
    const size_t header = (kind == VideoPayload::Vp8 ? 4 : 3) + (layered ? 2 : 0);
    const size_t extra = structure ? 10 + size_t{std::max<uint8_t>(layers.spatialCount, 1)} * 4 : 0;
    const size_t room = std::max(most, header + extra + 100) - header - extra;
    // Of about the same size, so that none is left tiny.
    const size_t count = (frame.size() + room - 1) / room;
    const size_t each = (frame.size() + count - 1) / count;
    for (size_t at = 0; at < frame.size(); at += each) {
        const ByteView piece = frame.subspan(at, std::min(each, frame.size() - at));
        const bool first = at == 0, last = at + piece.size() == frame.size();
        ByteBuffer b;
        b.reserve(header + extra + piece.size());
        if (kind == VideoPayload::Vp8) {
            add8(b, 0x80u | (layers.temporal ? 0x20u : 0u) | (first ? 0x10u : 0u));  // X, N, S
            add8(b, 0x80u | (layered ? 0x60u : 0u));                                // I, L, T
        } else {
            const bool predicted = !key;
            add8(b, 0x80u | (predicted ? 0x40u : 0u) | (layered ? 0x20u : 0u) | (first ? 0x08u : 0u) | (last ? 0x04u : 0u) |
                        (structure && first ? 0x02u : 0u));  // I, P, L, B, E, V
        }
        add16(b, 0x8000u | (numbers.picture & 0x7FFFu));
        if (layered && kind == VideoPayload::Vp8) {
            add8(b, numbers.base);
            add8(b, static_cast<uint32_t>(layers.temporal) << 6 | (layers.sync ? 0x20u : 0u));
        } else if (layered) {
            add8(b, static_cast<uint32_t>(layers.temporal) << 5 | (layers.sync ? 0x10u : 0u) |
                        static_cast<uint32_t>(layers.spatial) << 1 | (layers.onLower ? 1u : 0u));
            add8(b, numbers.base);
        }
        if (structure && first) addStructure(b, layers);
        addBytes(b, piece);
        out.push_back(std::move(b));
    }
    return out;
}

}  // namespace bro::net::rtc
