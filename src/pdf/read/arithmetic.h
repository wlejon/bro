#pragma once

// The adaptive binary arithmetic decoder that JBIG2 (Annex E) and JPEG 2000
// (Annex C) have in common.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace bro::pdf::read {

struct Qe {
    uint16_t qe;
    uint8_t mps, lps, turn;
};
inline constexpr Qe kQe[47] = {
    {0x5601, 1, 1, 1},    {0x3401, 2, 6, 0},    {0x1801, 3, 9, 0},    {0x0AC1, 4, 12, 0},   {0x0521, 5, 29, 0},   {0x0221, 38, 33, 0},
    {0x5601, 7, 6, 1},    {0x5401, 8, 14, 0},   {0x4801, 9, 14, 0},   {0x3801, 10, 14, 0},  {0x3001, 11, 17, 0},  {0x2401, 12, 18, 0},
    {0x1C01, 13, 20, 0},  {0x1601, 29, 21, 0},  {0x5601, 15, 14, 1},  {0x5401, 16, 14, 0},  {0x5101, 17, 15, 0},  {0x4801, 18, 16, 0},
    {0x3801, 19, 17, 0},  {0x3401, 20, 18, 0},  {0x3001, 21, 19, 0},  {0x2801, 22, 19, 0},  {0x2401, 23, 20, 0},  {0x2201, 24, 21, 0},
    {0x1C01, 25, 22, 0},  {0x1801, 26, 23, 0},  {0x1601, 27, 24, 0},  {0x1401, 28, 25, 0},  {0x1201, 29, 26, 0},  {0x1101, 30, 27, 0},
    {0x0AC1, 31, 28, 0},  {0x09C1, 32, 29, 0},  {0x08A1, 33, 30, 0},  {0x0521, 34, 31, 0},  {0x0441, 35, 32, 0},  {0x02A1, 36, 33, 0},
    {0x0221, 37, 34, 0},  {0x0141, 38, 35, 0},  {0x0111, 39, 36, 0},  {0x0085, 40, 37, 0},  {0x0049, 41, 38, 0},  {0x0025, 42, 39, 0},
    {0x0015, 43, 40, 0},  {0x0009, 44, 41, 0},  {0x0005, 45, 42, 0},  {0x0001, 45, 43, 0},  {0x5601, 46, 46, 0}};

using Contexts = std::vector<uint8_t>;   // the state's index << 1 | the likelier bit

class Arithmetic {
public:
    Arithmetic(const uint8_t* p, size_t n) : p_(p), n_(n) {
        c_ = byte(0) << 16;
        fill();
        c_ <<= 7;
        left_ -= 7;
        a_ = 0x8000;
    }
    int bit(uint8_t& cx) {
        const Qe& q = kQe[cx >> 1];
        int d = cx & 1;
        a_ -= q.qe;
        if ((c_ >> 16) < q.qe) {
            if (a_ < q.qe) {
                cx = static_cast<uint8_t>(q.mps << 1 | d);
            } else {
                const int likely = d;
                d ^= 1;
                cx = static_cast<uint8_t>(q.lps << 1 | (q.turn ? d : likely));
            }
            a_ = q.qe;
        } else {
            c_ -= static_cast<uint32_t>(q.qe) << 16;
            if (a_ & 0x8000) return d;
            if (a_ < q.qe) {
                const int likely = d;
                d ^= 1;
                cx = static_cast<uint8_t>(q.lps << 1 | (q.turn ? d : likely));
            } else {
                cx = static_cast<uint8_t>(q.mps << 1 | d);
            }
        }
        do {
            if (!left_) fill();
            a_ <<= 1;
            c_ <<= 1;
            --left_;
        } while (!(a_ & 0x8000));
        return d;
    }
    /// Far beyond its data: what comes is only made up.
    bool dry() const { return beyond_ > 1 << 16; }

private:
    uint32_t byte(size_t i) const { return i < n_ ? p_[i] : 0xFFu; }
    void fill() {
        if (at_ >= n_) ++beyond_;
        if (byte(at_) == 0xFF) {
            if (byte(at_ + 1) > 0x8F) {
                c_ += 0xFF00;
                left_ = 8;
            } else {
                ++at_;
                c_ += byte(at_) << 9;
                left_ = 7;
            }
        } else {
            ++at_;
            c_ += byte(at_) << 8;
            left_ = 8;
        }
    }
    const uint8_t* p_;
    size_t n_, at_ = 0, beyond_ = 0;
    uint32_t c_ = 0, a_ = 0;
    int left_ = 0;
};

} // namespace bro::pdf::read
