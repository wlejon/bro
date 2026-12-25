// CCITT fax (ITU-T T.4 and T.6): Group 3 in one or two dimensions, and Group 4.

#include "pdf/read/filters.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string_view>

namespace bro::pdf::read {

namespace {

// Runs of 0 to 63, then of 64 to 1728 by 64.
constexpr std::string_view kWhite =
    "00110101 000111 0111 1000 1011 1100 1110 1111 10011 10100 00111 01000 001000 000011 110100 110101 101010 101011 "
    "0100111 0001100 0001000 0010111 0000011 0000100 0101000 0101011 0010011 0100100 0011000 00000010 00000011 00011010 "
    "00011011 00010010 00010011 00010100 00010101 00010110 00010111 00101000 00101001 00101010 00101011 00101100 00101101 "
    "00000100 00000101 00001010 00001011 01010010 01010011 01010100 01010101 00100100 00100101 01011000 01011001 01011010 "
    "01011011 01001010 01001011 00110010 00110011 00110100 "
    "11011 10010 010111 0110111 00110110 00110111 01100100 01100101 01101000 01100111 011001100 011001101 011010010 "
    "011010011 011010100 011010101 011010110 011010111 011011000 011011001 011011010 011011011 010011000 010011001 "
    "010011010 011000 010011011 ";
constexpr std::string_view kBlack =
    "0000110111 010 11 10 011 0011 0010 00011 000101 000100 0000100 0000101 0000111 00000100 00000111 000011000 0000010111 "
    "0000011000 0000001000 00001100111 00001101000 00001101100 00000110111 00000101000 00000010111 00000011000 000011001010 "
    "000011001011 000011001100 000011001101 000001101000 000001101001 000001101010 000001101011 000011010010 000011010011 "
    "000011010100 000011010101 000011010110 000011010111 000001101100 000001101101 000011011010 000011011011 000001010100 "
    "000001010101 000001010110 000001010111 000001100100 000001100101 000001010010 000001010011 000000100100 000000110111 "
    "000000111000 000000100111 000000101000 000001011000 000001011001 000000101011 000000101100 000001011010 000001100110 "
    "000001100111 "
    "0000001111 000011001000 000011001001 000001011011 000000110011 000000110100 000000110101 0000001101100 0000001101101 "
    "0000001001010 0000001001011 0000001001100 0000001001101 0000001110010 0000001110011 0000001110100 0000001110101 "
    "0000001110110 0000001110111 0000001010010 0000001010011 0000001010100 0000001010101 0000001011010 0000001011011 "
    "0000001100100 0000001100101 ";
// Of either colour: 1792 to 2560.
constexpr std::string_view kLong =
    "00000001000 00000001100 00000001101 000000010010 000000010011 000000010100 000000010101 000000010110 000000010111 "
    "000000011100 000000011101 000000011110 000000011111 ";

struct Code {
    int16_t run = -1;
    uint8_t bits = 0;
};
using Table = std::array<Code, 1 << 13>;

void addCodes(Table& t, std::string_view codes, int run) {
    uint32_t v = 0;
    int bits = 0;
    for (const char c : codes) {
        if (c != ' ') {
            v = v << 1 | (c == '1' ? 1u : 0u);
            ++bits;
            continue;
        }
        const uint32_t from = v << (13 - bits);
        for (uint32_t i = 0; i < 1u << (13 - bits); ++i) t[from + i] = {static_cast<int16_t>(run), static_cast<uint8_t>(bits)};
        run += run >= 63 ? run == 63 ? 1 : 64 : 1;
        v = 0;
        bits = 0;
    }
}

const Table& table(bool black) {
    static const auto tables = [] {
        auto t = std::make_unique<std::array<Table, 2>>();
        addCodes((*t)[0], kWhite, 0);
        addCodes((*t)[1], kBlack, 0);
        addCodes((*t)[0], kLong, 1792);
        addCodes((*t)[1], kLong, 1792);
        return t;
    }();
    return (*tables)[black ? 1 : 0];
}

class Bits {
public:
    Bits(const uint8_t* p, size_t n) : p_(p), bits_(static_cast<uint64_t>(n) * 8) {}
    /// The next `n` bits, zeros behind the end.
    uint32_t peek(int n) const {
        uint32_t v = 0;
        const uint64_t byte = at >> 3;
        for (uint64_t i = 0; i < 4; ++i) v = v << 8 | (byte + i < bits_ / 8 ? p_[byte + i] : 0u);
        v <<= at & 7;
        return v >> (32 - n);   // n is no more than 24
    }
    void drop(int n) { at += static_cast<uint64_t>(n); }
    bool done() const { return at >= bits_; }
    void align() { at = (at + 7) & ~uint64_t{7}; }
    uint64_t at = 0;

private:
    const uint8_t* p_;
    uint64_t bits_;
};

/// A whole run: make-up codes, then the one that ends it. -1 for no code.
int readRun(Bits& in, bool black) {
    const Table& t = table(black);
    int run = 0;
    for (;;) {
        const Code c = t[in.peek(13)];
        if (c.run < 0) return -1;
        in.drop(c.bits);
        run += c.run;
        if (c.run < 64 || run > 1 << 26) return run;
    }
}

} // namespace

void faxDecode(const uint8_t* data, size_t size, const FaxParams& p, size_t cap, Bytes& out, size_t* used) {
    out.clear();
    const int w = std::clamp(p.columns, 1, 1 << 20);
    const size_t stride = (static_cast<size_t>(w) + 7) / 8;
    Bits in(data, size);
    // Where the colour changes along a row, white first; the width ends it thrice.
    std::vector<int> above{w, w, w}, row;
    const auto endOfLine = [&] {   // passes one, with the zeros that fill up to it
        Bits look = in;
        int zeros = 0;
        while (!look.done() && look.peek(1) == 0 && zeros < 1 << 16) look.drop(1), ++zeros;
        if (look.done() || zeros < 11) return false;
        look.drop(1);
        in = look;
        return true;
    };
    for (int y = 0; (p.rows <= 0 || y < p.rows) && out.size() + stride <= cap; ++y) {
        if (p.byteAlign) in.align();
        bool two = p.k < 0;
        if (p.k < 0) {
            if (in.peek(24) == 0x001001) {   // the end of the block
                in.drop(24);
                break;
            }
        } else {
            int ends = 0;
            while (endOfLine()) {
                ++ends;
                if (p.k > 0) {
                    two = in.peek(1) == 0;
                    in.drop(1);
                }
                if (ends >= 2 && in.peek(12) != 1) break;
                if (in.peek(12) != 1) break;
            }
            if (ends >= 2 && p.endOfBlock) break;
        }
        if (in.done()) break;

        row.clear();
        int a0 = 0;
        bool black = false, good = true;
        size_t b = 0;   // in `above`
        if (two) {
            bool first = true;
            while (a0 < w) {
                // b1: the first change above beyond a0, to the other colour.
                while (b > 0 && above[b - 1] > a0) --b;
                while (above[b] < w && (above[b] < a0 || (above[b] == a0 && !first) || (b & 1) != (black ? 1u : 0u))) ++b;
                const int b1 = above[b], b2 = b1 >= w ? w : above[b + 1];
                const uint32_t v = in.peek(7);
                int shift = 0, bits = 0;
                if (v & 64) bits = 1;
                else if (v >> 4 == 3) shift = 1, bits = 3;
                else if (v >> 4 == 2) shift = -1, bits = 3;
                else if (v >> 4 == 1) {
                    in.drop(3);
                    const int r1 = readRun(in, black), r2 = r1 < 0 ? -1 : readRun(in, !black);
                    if (r2 < 0) { good = false; break; }
                    a0 = std::min(w, a0 + r1);
                    row.push_back(a0);
                    a0 = std::min(w, a0 + r2);
                    row.push_back(a0);
                    first = false;
                    continue;
                } else if (v >> 3 == 1) {
                    in.drop(4);
                    a0 = b2;
                    first = false;
                    continue;
                } else if (v >> 1 == 3) shift = 2, bits = 6;
                else if (v >> 1 == 2) shift = -2, bits = 6;
                else if (v == 3) shift = 3, bits = 7;
                else if (v == 2) shift = -3, bits = 7;
                else { good = false; break; }
                in.drop(bits);
                a0 = std::clamp(b1 + shift, a0, w);
                row.push_back(a0);
                black = !black;
                first = false;
            }
        } else {
            while (a0 < w) {
                const int r = readRun(in, black);
                if (r < 0) { good = false; break; }
                a0 = std::min(w, a0 + r);
                row.push_back(a0);
                black = !black;
            }
        }
        if (!good && p.k < 0) {
            if (row.empty()) break;
        }
        // A row that broke off keeps what it had; Group 3 finds the next line's start.
        if (row.size() & 1 && row.back() < w && !good) row.push_back(w);
        const size_t from = out.size();
        out.resize(from + stride, 0);
        for (size_t i = 0; i < row.size(); i += 2) {
            const int x0 = row[i], x1 = i + 1 < row.size() ? row[i + 1] : w;
            for (int x = x0; x < x1;) {
                if ((x & 7) == 0 && x1 - x >= 8) {
                    out[from + static_cast<size_t>(x >> 3)] = 0xFF;
                    x += 8;
                } else {
                    out[from + static_cast<size_t>(x >> 3)] |= static_cast<uint8_t>(0x80 >> (x & 7));
                    ++x;
                }
            }
        }
        row.insert(row.end(), 3, w);
        above.swap(row);
        if (!good) {
            if (p.k < 0) break;
            while (!in.done() && in.peek(12) != 1) in.drop(1);
        }
    }
    if (used) *used = std::min(size, static_cast<size_t>((in.at + 7) / 8));
    if (p.rows > 0) {   // rows never sent are white
        const size_t all = static_cast<size_t>(p.rows) * stride;
        if (out.size() < all && all <= cap) out.resize(all, 0);
    }
    if (!p.blackIs1) for (uint8_t& v : out) v = static_cast<uint8_t>(~v);
}

} // namespace bro::pdf::read
