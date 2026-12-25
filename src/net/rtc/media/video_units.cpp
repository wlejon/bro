#include "net/rtc/media/video_units.h"

#include "net/rtc/media/bits.h"

#include <algorithm>

namespace bro::net::rtc {

using namespace wire;

namespace {

// --- H.264 ---

enum Nal : int { kIdr = 5, kSei = 6, kSps = 7, kPps = 8, kDelimiter = 9, kFiller = 12, kStapA = 24, kFuA = 28 };

int typeOf(uint8_t header) { return header & 31; }

/// What a packet that begins with this unit says of the picture's start.
void beginsWith(int type, ByteView body, VideoDescriptor& d) {
    if (type == kSps || type == kDelimiter) d.start = true;
    else if (type == kSei || type == kPps) d.perhaps = true;
    else if (type >= 1 && type <= kIdr) d.perhaps = !body.empty() && (body[0] & 0x80) != 0;   // from its first macroblock
}

/// Calls `fn` with each unit of a STAP-A. False when it is not well formed.
template <typename Fn>
bool eachAggregated(ByteView payload, Fn&& fn) {
    size_t at = 1;
    while (at < payload.size()) {
        if (at + 2 > payload.size()) return false;
        const size_t size = get16(payload.data() + at);
        at += 2;
        if (size == 0 || size > payload.size() - at) return false;
        fn(payload.subspan(at, size));
        at += size;
    }
    return payload.size() > 1;
}

std::vector<ByteView> unitsOf(ByteView frame) {
    const size_t n = frame.size();
    const auto code = [&](size_t i) {   // of the next 00 00 01, or n
        for (; i + 3 <= n; ++i)
            if (frame[i] == 0 && frame[i + 1] == 0 && frame[i + 2] == 1) return i;
        return n;
    };
    std::vector<ByteView> out;
    for (size_t at = code(0); at < n;) {
        const size_t from = at + 3, next = code(from);
        size_t to = next;
        while (to > from && frame[to - 1] == 0) --to;
        if (to > from) out.push_back(frame.subspan(from, to - from));
        at = next;
    }
    return out;
}

void addUnit(ByteBuffer& to, ByteView unit) {
    add32(to, 1);
    addBytes(to, unit);
}

// --- AV1 ---

enum Obu : int { kSequence = 1, kTemporalDelimiter = 2, kTileList = 8, kPadding = 15 };

/// A LEB128 number at `at`, which goes past it.
std::optional<size_t> takeSize(ByteView b, size_t& at) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        if (at >= b.size()) return std::nullopt;
        const uint8_t byte = b[at++];
        v |= uint64_t{byte & 0x7Fu} << (7 * i);
        if (!(byte & 0x80)) return v <= UINT32_MAX ? std::optional<size_t>(static_cast<size_t>(v)) : std::nullopt;
    }
    return std::nullopt;
}

void addSize(ByteBuffer& b, size_t v) {
    for (; v >= 0x80; v >>= 7) add8(b, static_cast<uint32_t>(v & 0x7F) | 0x80u);
    add8(b, static_cast<uint32_t>(v));
}

}  // namespace

// --- H.264 ---

std::optional<VideoDescriptor> readH264(ByteView p) {
    VideoDescriptor d;
    if (p.empty()) return std::nullopt;
    const int type = typeOf(p[0]);
    if (type == kStapA) {
        bool first = true;
        const bool good = eachAggregated(p, [&](ByteView unit) {
            if (first) beginsWith(typeOf(unit[0]), unit.subspan(1), d);
            first = false;
            d.key = d.key || typeOf(unit[0]) == kIdr;
        });
        if (!good) return std::nullopt;
    } else if (type == kFuA) {
        if (p.size() < 3) return std::nullopt;
        if (p[1] & 0x80) beginsWith(typeOf(p[1]), p.subspan(2), d);
        d.key = typeOf(p[1]) == kIdr;
    } else if (type >= 1 && type < kStapA) {
        beginsWith(type, p.subspan(1), d);
        d.key = type == kIdr;
    } else {
        return std::nullopt;
    }
    return d;
}

std::vector<ByteBuffer> packetizeH264(ByteView frame, size_t most) {
    std::vector<ByteView> units = unitsOf(frame);
    std::erase_if(units, [](ByteView u) { return typeOf(u[0]) == kDelimiter || typeOf(u[0]) == kFiller; });
    most = std::max<size_t>(most, 100);
    std::vector<ByteBuffer> out;
    for (size_t i = 0; i < units.size();) {
        const ByteView unit = units[i];
        if (unit.size() > most) {
            // Of about the same size, so that none is left tiny.
            const ByteView body = unit.subspan(1);
            const size_t count = (body.size() + most - 3) / (most - 2), each = (body.size() + count - 1) / count;
            for (size_t at = 0; at < body.size(); at += each) {
                const ByteView piece = body.subspan(at, std::min(each, body.size() - at));
                ByteBuffer b;
                b.reserve(piece.size() + 2);
                add8(b, (unit[0] & 0xE0u) | kFuA);
                add8(b, (at == 0 ? 0x80u : 0u) | (at + piece.size() == body.size() ? 0x40u : 0u) | (unit[0] & 31u));
                addBytes(b, piece);
                out.push_back(std::move(b));
            }
            ++i;
            continue;
        }
        // As many together as there is room for.
        size_t to = i + 1, size = 1 + 2 + unit.size();
        while (to < units.size() && size + 2 + units[to].size() <= most) size += 2 + units[to++].size();
        ByteBuffer b;
        if (to == i + 1) {
            b.assign(unit.begin(), unit.end());
        } else {
            b.reserve(size);
            uint32_t header = kStapA;
            for (size_t k = i; k < to; ++k) header = (header & 0x9Fu) | std::max(header & 0x60u, units[k][0] & 0x60u) | (units[k][0] & 0x80u);
            add8(b, header);
            for (size_t k = i; k < to; ++k) {
                add16(b, static_cast<uint32_t>(units[k].size()));
                addBytes(b, units[k]);
            }
        }
        out.push_back(std::move(b));
        i = to;
    }
    return out;
}

ByteBuffer joinH264(const std::vector<ByteView>& payloads) {
    ByteBuffer out;
    size_t size = 0;
    for (const ByteView p : payloads) size += p.size() + 8;
    out.reserve(size);
    for (const ByteView p : payloads) {
        if (p.empty()) continue;
        const int type = typeOf(p[0]);
        if (type == kStapA) {
            eachAggregated(p, [&](ByteView unit) { addUnit(out, unit); });
        } else if (type == kFuA) {
            if (p.size() < 3) continue;
            if (p[1] & 0x80) {
                const uint8_t header = static_cast<uint8_t>((p[0] & 0xE0) | (p[1] & 31));
                addUnit(out, ByteView(&header, 1));
            }
            addBytes(out, p.subspan(2));
        } else {
            addUnit(out, p);
        }
    }
    return out;
}

std::optional<std::pair<int, int>> h264Size(ByteView frame) {
    const std::vector<ByteView> units = unitsOf(frame);
    const auto at = std::find_if(units.begin(), units.end(), [](ByteView u) { return typeOf(u[0]) == kSps; });
    if (at == units.end()) return std::nullopt;
    ByteBuffer plain;   // without what keeps start codes out of it
    int zeros = 0;
    for (const uint8_t v : at->subspan(1)) {
        if (zeros >= 2 && v == 3) {
            zeros = 0;
            continue;
        }
        zeros = v == 0 ? zeros + 1 : 0;
        plain.push_back(v);
    }
    Bits b(plain);
    const uint32_t profile = b.take(8);
    b.take(16);
    b.golomb();
    uint32_t chroma = 1;
    for (const uint32_t high : {100u, 110u, 122u, 244u, 44u, 83u, 86u, 118u, 128u, 138u, 139u, 134u, 135u}) {
        if (profile != high) continue;
        chroma = b.golomb();
        if (chroma == 3) b.flag();
        b.golomb();
        b.golomb();
        b.flag();
        if (!b.flag()) continue;
        for (int list = 0; list < (chroma == 3 ? 12 : 8); ++list) {
            if (!b.flag()) continue;
            int last = 8, next = 8;
            for (int i = 0; i < (list < 6 ? 16 : 64) && next != 0; ++i) {
                next = static_cast<int>((int64_t{last} + b.signedGolomb() + 256) % 256);
                if (next != 0) last = next;
            }
        }
    }
    b.golomb();
    const uint32_t order = b.golomb();
    if (order == 0) {
        b.golomb();
    } else if (order == 1) {
        b.flag();
        b.golomb();
        b.golomb();
        for (uint32_t n = std::min(b.golomb(), 255u); n > 0; --n) b.golomb();
    }
    b.golomb();
    b.flag();
    const uint32_t wide = b.golomb() + 1, high = b.golomb() + 1;
    const bool frames = b.flag();
    if (!frames) b.flag();
    b.flag();
    uint32_t crop[4] = {};
    if (b.flag())
        for (uint32_t& c : crop) c = b.golomb();
    if (b.past() || wide > 1024 || high > 1024) return std::nullopt;
    const uint32_t unitX = chroma == 1 || chroma == 2 ? 2 : 1, unitY = (chroma == 1 ? 2 : 1) * (frames ? 1 : 2);
    const int64_t width = int64_t{wide} * 16 - (int64_t{crop[0]} + crop[1]) * unitX;
    const int64_t height = int64_t{high} * 16 * (frames ? 1 : 2) - (int64_t{crop[2]} + crop[3]) * unitY;
    if (width <= 0 || height <= 0) return std::nullopt;
    return std::pair<int, int>(static_cast<int>(width), static_cast<int>(height));
}

// --- AV1 ---

std::optional<VideoDescriptor> readAv1(ByteView p) {
    if (p.size() < 2) return std::nullopt;
    VideoDescriptor d;
    const bool goesOn = (p[0] & 0x80) != 0, begins = (p[0] & 0x08) != 0;   // Z, and N: the first of a sequence
    d.start = begins && !goesOn;
    d.perhaps = !goesOn;
    d.key = begins;
    return d;
}

ByteBuffer joinAv1(const std::vector<ByteView>& payloads) {
    std::vector<ByteBuffer> units;
    bool open = false;   // the last of them goes on in the next packet
    size_t size = 0;
    for (const ByteView p : payloads) {
        size += p.size() + 8;
        if (p.empty()) continue;
        const bool goesOn = (p[0] & 0x80) != 0, more = (p[0] & 0x40) != 0;
        const int count = p[0] >> 4 & 3;
        size_t at = 1;
        for (int i = 1; at < p.size(); ++i) {
            size_t length = p.size() - at;
            if (count == 0 || i < count) {
                const auto said = takeSize(p, at);
                if (!said || *said > p.size() - at) break;
                length = *said;
            }
            if (!(i == 1 && goesOn && open)) units.emplace_back();
            addBytes(units.back(), p.subspan(at, length));
            at += length;
        }
        open = more && !units.empty();
    }
    ByteBuffer out;
    out.reserve(size + 2);
    add16(out, 0x1200);   // a temporal delimiter, which packets go without
    for (const ByteBuffer& u : units) {
        if (u.empty()) continue;
        const int type = u[0] >> 3 & 15;
        if (type == kTemporalDelimiter || type == kTileList || type == kPadding) continue;
        if (u[0] & 0x02) {   // it says its size already
            addBytes(out, u);
            continue;
        }
        const size_t header = (u[0] & 0x04) != 0 ? 2 : 1;
        if (u.size() < header) continue;
        add8(out, u[0] | 0x02u);
        if (header == 2) add8(out, u[1]);
        addSize(out, u.size() - header);
        addBytes(out, ByteView(u).subspan(header));
    }
    return out;
}

std::optional<std::pair<int, int>> av1Size(ByteView frame) {
    size_t at = 0;
    ByteView sequence;
    while (at < frame.size() && sequence.empty()) {
        const uint8_t header = frame[at++];
        if (header & 0x04) ++at;
        if (!(header & 0x02)) return std::nullopt;
        const auto size = takeSize(frame, at);
        if (!size || at > frame.size() || *size > frame.size() - at) return std::nullopt;
        if ((header >> 3 & 15) == kSequence) sequence = frame.subspan(at, *size);
        at += *size;
    }
    if (sequence.empty()) return std::nullopt;
    Bits b(sequence);
    b.take(4);
    if (b.flag()) {   // of a still picture, in short
        b.take(5);
    } else {
        bool model = false;
        int delay = 0;
        if (b.flag()) {
            b.take(32);
            b.take(32);
            if (b.flag()) b.golomb();
            model = b.flag();
            if (model) {
                delay = static_cast<int>(b.take(5)) + 1;
                b.take(32);
                b.take(10);
            }
        }
        const bool display = b.flag();
        for (uint32_t points = b.take(5) + 1; points > 0; --points) {
            b.take(12);
            if (b.take(5) > 7) b.flag();
            if (model && b.flag()) {
                b.take(delay);
                b.take(delay);
                b.flag();
            }
            if (display && b.flag()) b.take(4);
        }
    }
    const int wide = static_cast<int>(b.take(4)) + 1, high = static_cast<int>(b.take(4)) + 1;
    const int width = static_cast<int>(b.take(wide)) + 1, height = static_cast<int>(b.take(high)) + 1;
    if (b.past()) return std::nullopt;
    return std::pair<int, int>(width, height);
}

}  // namespace bro::net::rtc
