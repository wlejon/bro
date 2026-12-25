#pragma once

// The Huffman codes of JBIG2 (Annex B): its standard tables, those a file
// brings, and the bits they are read from.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace bro::pdf::read::jbig2 {

struct Failed {
    const char* why;
};

/// Bits, the highest of each byte first.
class HuffmanBits {
public:
    HuffmanBits(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    uint32_t bit() {
        if (at_ >= n_) throw Failed{"it ends early"};
        const uint32_t b = p_[at_] >> (7 - used_) & 1;
        if (++used_ == 8) {
            used_ = 0;
            ++at_;
        }
        return b;
    }
    uint32_t take(int n) {
        uint32_t v = 0;
        while (n-- > 0) v = v << 1 | bit();
        return v;
    }
    /// On to the next whole byte.
    void align() {
        if (used_) ++at_;
        used_ = 0;
    }
    const uint8_t* here() const { return p_ + at_; }
    size_t left() const { return n_ - at_; }
    void skip(size_t n) { at_ += n < left() ? n : left(); }

private:
    const uint8_t* p_;
    size_t n_, at_ = 0;
    int used_ = 0;
};

struct HuffmanLine {
    enum Kind : uint8_t { Plain, Lower, Upper, None };   // None: "out of band"
    int low = 0;
    uint8_t prefix = 0, range = 0;                       // how many bits; a prefix of none is of no code
    Kind kind = Plain;
};

class HuffmanTable {
public:
    explicit HuffmanTable(const std::vector<HuffmanLine>& lines);
    /// False for "out of band".
    bool read(HuffmanBits& in, int& v) const;
    int must(HuffmanBits& in) const;

private:
    std::vector<HuffmanLine> lines_;       // by the length of their codes
    std::array<uint32_t, 33> counts_{};    // of each length
};

/// Table B.`number`, from 1 to 15.
const HuffmanTable& standardTable(int number);

/// What a table segment (B.2) holds.
HuffmanTable readTable(const uint8_t* data, size_t size);

} // namespace bro::pdf::read::jbig2
