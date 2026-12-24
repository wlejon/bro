#pragma once

// H.264 and H.265 bitstreams: NAL units and the bits in them.

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace bro::video {

/// A NAL unit's payload with its emulation prevention bytes taken out.

inline std::vector<uint8_t> unescapeNal(std::span<const uint8_t> nal, size_t atMost = SIZE_MAX) {
    std::vector<uint8_t> out;
    out.reserve(nal.size() < atMost ? nal.size() : atMost);
    int zeros = 0;
    for (const uint8_t b : nal) {
        if (out.size() >= atMost) break;
        if (zeros >= 2 && b == 3) {
            zeros = 0;
            continue;
        }
        zeros = b == 0 ? zeros + 1 : 0;
        out.push_back(b);
    }
    return out;
}

/// Reads bits, most significant first. Past the end it reads zeros and ok() is false.
class BitReader {
public:
    explicit BitReader(std::span<const uint8_t> bytes) : bytes_(bytes) {}

    uint32_t bit() {
        const size_t i = at_ >> 3;
        if (i >= bytes_.size()) {
            ok_ = false;
            return 0;
        }
        const uint32_t b = (bytes_[i] >> (7 - (at_ & 7))) & 1;
        ++at_;
        return b;
    }
    bool flag() { return bit() != 0; }
    uint32_t u(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) v = v << 1 | bit();
        return v;
    }
    uint32_t ue() {
        int zeros = 0;
        while (ok_ && !bit()) {
            if (++zeros > 32) {
                ok_ = false;
                return 0;
            }
        }
        if (zeros == 0) return 0;
        const uint64_t v = (uint64_t(1) << zeros) - 1 + u(zeros);
        return v > UINT32_MAX ? UINT32_MAX : uint32_t(v);
    }
    int32_t se() {
        const uint32_t v = ue();
        return v & 1 ? int32_t((uint64_t(v) + 1) / 2) : -int32_t(v / 2);
    }
    void skip(size_t n) {
        while (n-- && ok_) bit();
    }
    /// Whether anything but the trailing bits is left.
    bool moreData() const {
        size_t last = bytes_.size();
        while (last > 0 && bytes_[last - 1] == 0) --last;
        if (last == 0) return false;
        int low = 0;
        while (!((bytes_[last - 1] >> low) & 1)) ++low;
        return at_ < last * 8 - 1 - size_t(low);
    }
    size_t position() const { return at_; }
    bool ok() const { return ok_; }

private:
    std::span<const uint8_t> bytes_;
    size_t at_ = 0;
    bool ok_ = true;
};

/// Calls `fn` with each NAL unit of a run of them with start codes before them.
template <class Fn>
void eachNalAnnexB(std::span<const uint8_t> d, Fn&& fn) {
    const size_t n = d.size();
    auto startCode = [&](size_t i) {   // of the next 00 00 01 from i on, or n
        for (; i + 3 <= n; ++i)
            if (d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1) return i;
        return n;
    };
    for (size_t at = startCode(0); at < n;) {
        const size_t from = at + 3, next = startCode(from);
        size_t to = next;
        while (to > from && d[to - 1] == 0) --to;
        if (to > from) fn(d.subspan(from, to - from));
        at = next;
    }
}

/// The same for units with their lengths before them, `size` bytes each (MP4's).
template <class Fn>
void eachNalSized(std::span<const uint8_t> d, int size, Fn&& fn) {
    size_t at = 0;
    while (at + size_t(size) <= d.size()) {
        size_t len = 0;
        for (int i = 0; i < size; ++i) len = len << 8 | d[at++];
        if (len > d.size() - at) return;
        if (len) fn(d.subspan(at, len));
        at += len;
    }
}

} // namespace bro::video
