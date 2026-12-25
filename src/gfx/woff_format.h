#pragma once

// What woff.cpp (which reads) and woff_pack.cpp (which writes) share.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace bro::gfx::woff {

constexpr uint32_t tag(const char (&s)[5]) {
    return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 | uint8_t(s[3]);
}

inline constexpr uint32_t kWoff = tag("wOFF"), kWoff2 = tag("wOF2"), kCollection = tag("ttcf");

// WOFF2's directory names these by number.
inline constexpr std::array<uint32_t, 63> kTags{
    tag("cmap"), tag("head"), tag("hhea"), tag("hmtx"), tag("maxp"), tag("name"), tag("OS/2"), tag("post"), tag("cvt "),
    tag("fpgm"), tag("glyf"), tag("loca"), tag("prep"), tag("CFF "), tag("VORG"), tag("EBDT"), tag("EBLC"), tag("gasp"),
    tag("hdmx"), tag("kern"), tag("LTSH"), tag("PCLT"), tag("VDMX"), tag("vhea"), tag("vmtx"), tag("BASE"), tag("GDEF"),
    tag("GPOS"), tag("GSUB"), tag("EBSC"), tag("JSTF"), tag("MATH"), tag("CBDT"), tag("CBLC"), tag("COLR"), tag("CPAL"),
    tag("SVG "), tag("sbix"), tag("acnt"), tag("avar"), tag("bdat"), tag("bloc"), tag("bsln"), tag("cvar"), tag("fdsc"),
    tag("feat"), tag("fmtx"), tag("fvar"), tag("gvar"), tag("hsty"), tag("just"), tag("lcar"), tag("mort"), tag("morx"),
    tag("opbd"), tag("prop"), tag("trak"), tag("Zapf"), tag("Silf"), tag("Glat"), tag("Gloc"), tag("Feat"), tag("Sill")};

// Thrown by Reader and by both files for what cannot be read, and caught there.
struct Bad {
    const char* why;
};

class Reader {
public:
    Reader() = default;
    explicit Reader(std::span<const uint8_t> bytes) : bytes_(bytes) {}
    size_t at() const { return at_; }
    size_t left() const { return bytes_.size() - at_; }
    std::span<const uint8_t> take(size_t n) {
        if (n > left()) throw Bad{"it is cut short"};
        const auto s = bytes_.subspan(at_, n);
        at_ += n;
        return s;
    }
    uint8_t u8() { return take(1)[0]; }
    uint16_t u16() {
        const auto b = take(2);
        return uint16_t(b[0] << 8 | b[1]);
    }
    int16_t i16() { return int16_t(u16()); }
    uint32_t u32() {
        const uint32_t high = u16();
        return high << 16 | u16();
    }
    // UIntBase128.
    uint32_t base128() {
        uint32_t v = 0;
        for (int k = 0; k < 5; ++k) {
            const uint8_t b = u8();
            if ((k == 0 && b == 0x80) || v & 0xFE000000) throw Bad{"a number is malformed"};
            v = v << 7 | (b & 127);
            if (!(b & 128)) return v;
        }
        throw Bad{"a number is malformed"};
    }
    // 255UInt16.
    uint32_t short255() {
        const uint8_t b = u8();
        if (b == 253) return u16();
        if (b == 254) return u8() + 506u;
        if (b == 255) return u8() + 253u;
        return b;
    }

private:
    std::span<const uint8_t> bytes_;
    size_t at_ = 0;
};

struct Writer {
    std::vector<uint8_t> bytes;
    void u8(uint32_t v) { bytes.push_back(uint8_t(v)); }
    void u16(uint32_t v) {
        u8(v >> 8);
        u8(v);
    }
    void u32(uint32_t v) {
        u16(v >> 16);
        u16(v);
    }
    void put(std::span<const uint8_t> b) { bytes.insert(bytes.end(), b.begin(), b.end()); }
    void pad4() { bytes.resize((bytes.size() + 3) & ~size_t{3}); }
    void base128(uint32_t v) {
        int shift = 28;
        while (shift && !(v >> shift)) shift -= 7;
        for (; shift; shift -= 7) u8(128 | ((v >> shift) & 127));
        u8(v & 127);
    }
    void short255(uint32_t v) {
        if (v < 253) {
            u8(v);
        } else if (v < 506) {
            u8(255);
            u8(v - 253);
        } else if (v < 762) {
            u8(254);
            u8(v - 506);
        } else {
            u8(253);
            u16(v);
        }
    }
};

inline void set16(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    b[at] = uint8_t(v >> 8);
    b[at + 1] = uint8_t(v);
}
inline void set32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    set16(b, at, v >> 16);
    set16(b, at + 2, v & 0xFFFF);
}

inline uint32_t checksum(std::span<const uint8_t> b) {
    uint32_t sum = 0;
    for (size_t k = 0; k < b.size(); ++k) sum += uint32_t(b[k]) << (24 - 8 * (k & 3));
    return sum;
}

// A simple glyph's point, from the one before it.
struct Step {
    int dx = 0, dy = 0;
    bool on = false;
};

// A composite glyph's components, up to and with the last.
inline std::span<const uint8_t> components(Reader& r, bool& instructions) {
    Reader ahead = r;
    const size_t from = r.at();
    instructions = false;
    for (uint16_t flags = 0x20; flags & 0x20;) {
        flags = ahead.u16();
        instructions |= (flags & 0x100) != 0;
        ahead.take(2 + (flags & 1 ? 4 : 2) + (flags & 8 ? 2 : flags & 0x40 ? 4 : flags & 0x80 ? 8 : 0));
    }
    return r.take(ahead.at() - from);
}

} // namespace bro::gfx::woff
