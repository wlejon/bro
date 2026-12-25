#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace bro::video {

constexpr uint32_t fourcc(const char (&s)[5]) {
    return uint32_t(uint8_t(s[0])) << 24 | uint32_t(uint8_t(s[1])) << 16 | uint32_t(uint8_t(s[2])) << 8 | uint8_t(s[3]);
}

/// Bytes of an MP4 box, read from the front. Past the end it reads nothing but
/// zeros and is no longer `ok`.
class Mp4Boxes {
public:
    Mp4Boxes() = default;
    Mp4Boxes(const uint8_t* p, size_t n) : p_(p), end_(p + n) {}

    size_t left() const { return static_cast<size_t>(end_ - p_); }
    bool ok() const { return ok_; }
    const uint8_t* data() const { return p_; }
    std::vector<uint8_t> rest() const { return {p_, end_}; }

    uint64_t bits(int bytes) {
        if (left() < static_cast<size_t>(bytes)) {
            ok_ = false;
            p_ = end_;
            return 0;
        }
        uint64_t v = 0;
        for (int i = 0; i < bytes; ++i) v = v << 8 | *p_++;
        return v;
    }
    uint8_t u8() { return static_cast<uint8_t>(bits(1)); }
    uint16_t u16() { return static_cast<uint16_t>(bits(2)); }
    uint32_t u32() { return static_cast<uint32_t>(bits(4)); }
    int32_t i32() { return static_cast<int32_t>(bits(4)); }
    uint64_t u64() { return bits(8); }
    void skip(size_t n) {
        if (left() < n) {
            ok_ = false;
            p_ = end_;
        } else {
            p_ += n;
        }
    }
    Mp4Boxes take(size_t n) {
        const uint8_t* at = p_;
        skip(n);
        return ok_ ? Mp4Boxes(at, n) : Mp4Boxes();
    }

    /// The next box within these bytes. A size past the end is cut to it.
    bool next(uint32_t& type, Mp4Boxes& body) {
        if (left() < 8) return false;
        const uint8_t* start = p_;
        const size_t have = left();
        uint64_t size = u32();
        type = u32();
        if (size == 1) size = u64();
        else if (size == 0) size = have;
        const size_t head = static_cast<size_t>(p_ - start);
        if (!ok_ || size < head) return false;
        body = take(static_cast<size_t>(std::min<uint64_t>(size, have)) - head);
        return true;
    }
    /// The first box of that type.
    Mp4Boxes find(uint32_t wanted) const {
        Mp4Boxes in = *this, body;
        uint32_t type = 0;
        while (in.next(type, body))
            if (type == wanted) return body;
        return {};
    }

private:
    const uint8_t* p_ = nullptr;
    const uint8_t* end_ = nullptr;
    bool ok_ = true;
};

/// Units of `scale` a second as ns, without passing 64 bits on the way.
inline int64_t mp4Ns(int64_t v, uint32_t scale) {
    if (scale == 0) return 0;
    const int64_t s = v / scale, rest = v % scale;
    constexpr int64_t kMost = std::numeric_limits<int64_t>::max() / 1'000'000'000 - 1;
    return std::clamp(s, -kMost, kMost) * 1'000'000'000 + rest * 1'000'000'000 / scale;
}

} // namespace bro::video
