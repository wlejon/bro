#pragma once
// Bytes in network order, and the keyed hash that STUN and SRTP share.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace bro::net::rtc {

using ByteView = std::span<const uint8_t>;
using ByteBuffer = std::vector<uint8_t>;

namespace wire {

inline uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
inline uint32_t get24(const uint8_t* p) { return uint32_t{p[0]} << 16 | uint32_t{p[1]} << 8 | p[2]; }
inline uint32_t get32(const uint8_t* p) { return uint32_t{p[0]} << 24 | get24(p + 1); }
inline uint64_t get64(const uint8_t* p) { return uint64_t{get32(p)} << 32 | get32(p + 4); }

inline void put16(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}
inline void put32(uint8_t* p, uint32_t v) {
    put16(p, v >> 16);
    put16(p + 2, v & 0xFFFF);
}
inline void put64(uint8_t* p, uint64_t v) {
    put32(p, static_cast<uint32_t>(v >> 32));
    put32(p + 4, static_cast<uint32_t>(v));
}

inline void add8(ByteBuffer& b, uint32_t v) { b.push_back(static_cast<uint8_t>(v)); }
inline void add16(ByteBuffer& b, uint32_t v) {
    add8(b, v >> 8);
    add8(b, v);
}
inline void add24(ByteBuffer& b, uint32_t v) {
    add8(b, v >> 16);
    add16(b, v & 0xFFFF);
}
inline void add32(ByteBuffer& b, uint32_t v) {
    add16(b, v >> 16);
    add16(b, v & 0xFFFF);
}
inline void add64(ByteBuffer& b, uint64_t v) {
    add32(b, static_cast<uint32_t>(v >> 32));
    add32(b, static_cast<uint32_t>(v));
}
inline void addBytes(ByteBuffer& b, ByteView v) { b.insert(b.end(), v.begin(), v.end()); }

inline ByteView view(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

using Sha1Tag = std::array<uint8_t, 20>;
Sha1Tag hmacSha1(ByteView key, ByteView data);

/// Counts on where a 16- or 32-bit counter starts again from 0.
template <typename T>
class Unwrapper {
public:
    /// The whole number whose low bits are `v`, nearest to the highest so far.
    int64_t peek(T v) const {
        if (!any_) return v;
        const T step = static_cast<T>(v - static_cast<T>(highest_));
        constexpr T kHalf = static_cast<T>(T{1} << (sizeof(T) * 8 - 1));
        return step < kHalf ? highest_ + int64_t{step}
                            : highest_ - static_cast<int64_t>(static_cast<T>(T{0} - step));
    }
    int64_t take(T v) {
        const int64_t whole = peek(v);
        if (!any_ || whole > highest_) highest_ = whole;
        any_ = true;
        return whole;
    }
    void reset() { any_ = false; }

private:
    int64_t highest_ = 0;
    bool any_ = false;
};

}  // namespace wire
}  // namespace bro::net::rtc
