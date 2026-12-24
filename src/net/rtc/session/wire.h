#pragma once
// Reading and writing big-endian fields. A reader that is asked for more than
// there is gives zeros from then on and says so in ok(), so a parser may read a
// whole structure and look once.

#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace bro::net::rtc {

using ByteSpan = std::span<const uint8_t>;
using Buffer = std::vector<uint8_t>;

class ByteReader {
public:
    explicit ByteReader(ByteSpan bytes) : rest_(bytes) {}

    bool ok() const { return ok_; }
    size_t left() const { return rest_.size(); }
    ByteSpan rest() const { return rest_; }

    ByteSpan bytes(size_t n) {
        if (!ok_ || n > rest_.size()) {
            ok_ = false;
            rest_ = {};
            return {};
        }
        const ByteSpan got = rest_.first(n);
        rest_ = rest_.subspan(n);
        return got;
    }
    uint8_t u8() {
        const ByteSpan b = bytes(1);
        return b.empty() ? uint8_t{0} : b[0];
    }
    uint16_t u16() {
        const ByteSpan b = bytes(2);
        return b.empty() ? uint16_t{0} : static_cast<uint16_t>((b[0] << 8) | b[1]);
    }
    uint32_t u32() {
        const ByteSpan b = bytes(4);
        if (b.empty()) return 0;
        return (static_cast<uint32_t>(b[0]) << 24) | (static_cast<uint32_t>(b[1]) << 16) |
               (static_cast<uint32_t>(b[2]) << 8) | static_cast<uint32_t>(b[3]);
    }

private:
    ByteSpan rest_;
    bool ok_ = true;
};

class ByteWriter {
public:
    size_t size() const { return out_.size(); }
    void u8(uint8_t v) { out_.push_back(v); }
    void u16(uint16_t v) {
        out_.push_back(static_cast<uint8_t>(v >> 8));
        out_.push_back(static_cast<uint8_t>(v));
    }
    void u32(uint32_t v) {
        u16(static_cast<uint16_t>(v >> 16));
        u16(static_cast<uint16_t>(v));
    }
    void bytes(ByteSpan b) { out_.insert(out_.end(), b.begin(), b.end()); }
    void pad4() {
        while (out_.size() % 4 != 0) out_.push_back(0);
    }
    void setU8(size_t at, uint8_t v) { out_[at] = v; }
    void setU16(size_t at, uint16_t v) {
        out_[at] = static_cast<uint8_t>(v >> 8);
        out_[at + 1] = static_cast<uint8_t>(v);
    }
    const Buffer& buffer() const { return out_; }
    Buffer take() { return std::move(out_); }

private:
    Buffer out_;
};

}  // namespace bro::net::rtc
