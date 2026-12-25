#include "pdf/read/filters.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

namespace bro::pdf::read {

// ---- Deflate (RFC 1951) ----------------------------------------------------

namespace {

class BitsLow {   // least significant bit first
public:
    BitsLow(const uint8_t* p, size_t n) : p_(p), end_(p + n) {}
    uint32_t peek(int n) {
        while (have_ < n && p_ < end_) {
            hold_ |= static_cast<uint64_t>(*p_++) << have_;
            have_ += 8;
        }
        return static_cast<uint32_t>(hold_ & ((uint64_t{1} << n) - 1));
    }
    bool drop(int n) {
        if (n > have_) {
            have_ = 0;
            hold_ = 0;
            return false;
        }
        hold_ >>= n;
        have_ -= n;
        return true;
    }
    bool take(int n, uint32_t& v) {
        v = peek(n);
        return drop(n);
    }
    void align() { drop(have_ & 7); }

private:
    const uint8_t *p_, *end_;
    uint64_t hold_ = 0;
    int have_ = 0;
};

struct Huffman {
    static constexpr int kFast = 10;
    std::array<uint16_t, 1 << kFast> fast{};   // length << 12 | symbol does not fit: length in the low 4 bits
    std::array<uint16_t, 16> count{};
    std::array<uint16_t, 288> symbol{};

    bool make(const uint8_t* lengths, int n) {
        count.fill(0);
        fast.fill(0);
        for (int i = 0; i < n; ++i) ++count[lengths[i]];
        count[0] = 0;
        int left = 1;
        std::array<uint16_t, 16> at{}, code{};
        uint32_t c = 0;
        for (int l = 1; l < 16; ++l) {
            left = left * 2 - count[static_cast<size_t>(l)];
            if (left < 0) return false;
            at[static_cast<size_t>(l)] = static_cast<uint16_t>(at[static_cast<size_t>(l) - 1] + count[static_cast<size_t>(l) - 1]);
            c = (c + count[static_cast<size_t>(l) - 1]) << 1;
            code[static_cast<size_t>(l)] = static_cast<uint16_t>(c);
        }
        for (int i = 0; i < n; ++i) {
            const int l = lengths[i];
            if (!l) continue;
            symbol[at[static_cast<size_t>(l)]++] = static_cast<uint16_t>(i);
            const uint32_t v = code[static_cast<size_t>(l)]++;
            if (l > kFast) continue;
            uint32_t turned = 0;
            for (int b = 0; b < l; ++b) turned |= (v >> b & 1) << (l - 1 - b);
            for (uint32_t k = turned; k < fast.size(); k += 1u << l) fast[k] = static_cast<uint16_t>(i << 4 | l);
        }
        return true;
    }
    int read(BitsLow& in) const {
        const uint32_t bits = in.peek(15);
        if (const uint16_t f = fast[bits & ((1 << kFast) - 1)]) return in.drop(f & 15) ? f >> 4 : -1;
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; ++l) {
            code |= static_cast<int>(bits >> (l - 1) & 1);
            const int n = count[static_cast<size_t>(l)];
            if (code - n < first) return in.drop(l) ? symbol[static_cast<size_t>(index + code - first)] : -1;
            index += n;
            first = (first + n) << 1;
            code <<= 1;
        }
        return -1;
    }
};

bool inflateRaw(const uint8_t* data, size_t size, size_t cap, Bytes& out) {
    static constexpr uint16_t kLength[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                           31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr uint8_t kLengthBits[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr uint16_t kDistance[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                             193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr uint8_t kDistanceBits[] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                                6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    BitsLow in(data, size);
    auto codes = std::make_unique<std::array<Huffman, 2>>();
    Huffman &literal = (*codes)[0], &distance = (*codes)[1];
    for (;;) {
        uint32_t last = 0, kind = 0;
        if (!in.take(1, last) || !in.take(2, kind)) return false;
        if (kind == 0) {
            in.align();
            uint32_t n = 0, not_n = 0;
            if (!in.take(16, n) || !in.take(16, not_n) || (n ^ not_n) != 0xFFFF) return false;
            for (; n; --n) {
                uint32_t b = 0;
                if (out.size() >= cap || !in.take(8, b)) return false;
                out.push_back(static_cast<uint8_t>(b));
            }
        } else if (kind == 3) {
            return false;
        } else {
            std::array<uint8_t, 320> lengths{};
            if (kind == 1) {
                for (size_t i = 0; i < 288; ++i) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                literal.make(lengths.data(), 288);
                lengths.fill(5);
                distance.make(lengths.data(), 30);
            } else {
                static constexpr uint8_t kOrder[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
                uint32_t nl = 0, nd = 0, nc = 0;
                if (!in.take(5, nl) || !in.take(5, nd) || !in.take(4, nc)) return false;
                nl += 257;
                nd += 1;
                nc += 4;
                if (nl > 286) return false;
                for (uint32_t i = 0; i < nc; ++i) {
                    uint32_t v = 0;
                    if (!in.take(3, v)) return false;
                    lengths[kOrder[i]] = static_cast<uint8_t>(v);
                }
                if (!literal.make(lengths.data(), 19)) return false;
                lengths.fill(0);
                for (uint32_t i = 0; i < nl + nd;) {
                    const int s = literal.read(in);
                    if (s < 0) return false;
                    if (s < 16) {
                        lengths[i++] = static_cast<uint8_t>(s);
                        continue;
                    }
                    uint32_t more = 0;
                    if (s == 16 && !i) return false;
                    const uint8_t v = s == 16 ? lengths[i - 1] : uint8_t{0};
                    if (!in.take(s == 16 ? 2 : s == 17 ? 3 : 7, more)) return false;
                    more += s == 18 ? 11 : 3;
                    if (i + more > nl + nd) return false;
                    while (more--) lengths[i++] = v;
                }
                std::array<uint8_t, 32> far{};
                std::copy_n(lengths.begin() + nl, std::min<uint32_t>(nd, 32), far.begin());
                if (!literal.make(lengths.data(), static_cast<int>(nl)) || !distance.make(far.data(), static_cast<int>(std::min<uint32_t>(nd, 30))))
                    return false;
            }
            for (;;) {
                const int s = literal.read(in);
                if (s < 0) return false;
                if (s == 256) break;
                if (out.size() >= cap) return false;
                if (s < 256) {
                    out.push_back(static_cast<uint8_t>(s));
                    continue;
                }
                if (s > 285) return false;
                uint32_t extra = 0;
                if (!in.take(kLengthBits[s - 257], extra)) return false;
                size_t n = kLength[s - 257] + extra;
                const int d = distance.read(in);
                if (d < 0 || d > 29 || !in.take(kDistanceBits[d], extra)) return false;
                const size_t back = kDistance[d] + extra;
                if (back > out.size()) return false;
                n = std::min(n, cap - out.size());
                const size_t from = out.size() - back;
                for (size_t i = 0; i < n; ++i) out.push_back(out[from + i]);
            }
        }
        if (last) return true;
    }
}

} // namespace

bool inflate(const uint8_t* data, size_t size, size_t cap, Bytes& out) {
    while (size && (*data == '\r' || *data == '\n')) ++data, --size;   // a line end too many behind "stream"
    out.clear();
    out.reserve(std::min(cap, size * 3 + 64));
    const bool wrapped = size >= 2 && (data[0] & 15) == 8 && (data[0] * 256 + data[1]) % 31 == 0;
    if (wrapped && inflateRaw(data + 2, size - 2, cap, out)) return true;
    if (!out.empty()) return false;
    // A header gone wrong does not mean that what follows is.
    if (!wrapped && size > 2) {
        if (inflateRaw(data + 2, size - 2, cap, out)) return true;
        if (out.size() > 64) return false;
        out.clear();
        return inflateRaw(data, size, cap, out);
    }
    return false;
}

// ---- LZW -------------------------------------------------------------------

void lzwDecode(const uint8_t* data, size_t size, bool early, size_t cap, Bytes& out) {
    out.clear();
    struct Entry {
        uint16_t before;
        uint8_t last, first;
        uint16_t length;
    };
    std::vector<Entry> table(4096);
    for (int i = 0; i < 256; ++i) table[static_cast<size_t>(i)] = {0, static_cast<uint8_t>(i), static_cast<uint8_t>(i), 1};
    int next = 258, bits = 9, previous = -1, have = 0;
    uint32_t hold = 0;
    size_t at = 0;
    while (out.size() < cap) {
        while (have < bits) {
            if (at >= size) return;
            hold = hold << 8 | data[at++];
            have += 8;
        }
        const int code = static_cast<int>(hold >> (have - bits) & ((1u << bits) - 1));
        have -= bits;
        if (code == 257) return;
        if (code == 256) {
            next = 258;
            bits = 9;
            previous = -1;
            continue;
        }
        if (previous < 0) {
            if (code > 255) return;
        } else {
            if (code > next || (code >= 256 && code < 258)) return;
            if (next < 4096) {
                const Entry& p = table[static_cast<size_t>(previous)];
                const uint8_t first = code == next ? p.first : table[static_cast<size_t>(code)].first;
                table[static_cast<size_t>(next++)] = {static_cast<uint16_t>(previous), first, p.first, static_cast<uint16_t>(p.length + 1)};
            } else if (code >= next) {
                return;
            }
        }
        const size_t n = table[static_cast<size_t>(code)].length, from = out.size();
        out.resize(from + n);
        int c = code;
        for (size_t i = n; i--;) {
            out[from + i] = table[static_cast<size_t>(c)].last;
            c = table[static_cast<size_t>(c)].before;
        }
        previous = code;
        const int ahead = next + (early ? 1 : 0);
        bits = ahead >= 2048 ? 12 : ahead >= 1024 ? 11 : ahead >= 512 ? 10 : 9;
    }
}

// ---- ASCII and run lengths -------------------------------------------------

void ascii85Decode(const uint8_t* data, size_t size, size_t cap, Bytes& out) {
    out.clear();
    uint32_t v = 0;
    int n = 0;
    const auto put = [&](int bytes) {
        for (int i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(v >> (24 - 8 * i)));
    };
    size_t i = 0;
    if (size >= 2 && data[0] == '<' && data[1] == '~') i = 2;
    for (; i < size && out.size() + 4 <= cap; ++i) {
        const int c = data[i];
        if (c == '~') break;
        if (c == 'z' && n == 0) {
            out.insert(out.end(), 4, uint8_t{0});
            continue;
        }
        if (c < '!' || c > 'u') continue;
        v = v * 85 + static_cast<uint32_t>(c - '!');
        if (++n == 5) {
            put(4);
            v = 0;
            n = 0;
        }
    }
    if (n > 1) {
        for (int k = n; k < 5; ++k) v = v * 85 + 84;
        put(n - 1);
    }
}

void asciiHexDecode(const uint8_t* data, size_t size, size_t cap, Bytes& out) {
    out.clear();
    int high = -1;
    for (size_t i = 0; i < size && out.size() < cap && data[i] != '>'; ++i) {
        const int c = data[i];
        const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) continue;
        if (high < 0) high = d;
        else {
            out.push_back(static_cast<uint8_t>(high << 4 | d));
            high = -1;
        }
    }
    if (high >= 0 && out.size() < cap) out.push_back(static_cast<uint8_t>(high << 4));
}

void runLengthDecode(const uint8_t* data, size_t size, size_t cap, Bytes& out) {
    out.clear();
    for (size_t i = 0; i < size && data[i] != 128;) {
        const size_t c = data[i++];
        if (c < 128) {
            const size_t n = std::min({c + 1, size - i, cap - out.size()});
            out.insert(out.end(), data + i, data + i + n);
            i += c + 1;
        } else {
            if (i >= size) return;
            out.insert(out.end(), std::min(257 - c, cap - out.size()), data[i++]);
        }
        if (out.size() >= cap) return;
    }
}

// ---- Predictors ------------------------------------------------------------

void unpredict(Bytes& data, int predictor, int colors, int bits, int columns) {
    if (predictor <= 1) return;
    colors = std::clamp(colors, 1, 32);
    if (bits != 1 && bits != 2 && bits != 4 && bits != 16) bits = 8;
    columns = std::clamp(columns, 1, 1 << 24);
    const size_t row = (static_cast<size_t>(columns) * static_cast<size_t>(colors) * static_cast<size_t>(bits) + 7) / 8;
    const size_t bpp = std::max<size_t>(1, static_cast<size_t>(colors * bits + 7) / 8);
    if (predictor == 2) {
        for (size_t at = 0; at < data.size(); at += row) {
            uint8_t* p = data.data() + at;
            const size_t n = std::min(row, data.size() - at);
            if (bits == 8) {
                for (size_t i = bpp; i < n; ++i) p[i] = static_cast<uint8_t>(p[i] + p[i - bpp]);
            } else if (bits == 16) {
                for (size_t i = bpp; i + 1 < n; i += 2) {
                    const int v = (p[i] << 8 | p[i + 1]) + (p[i - bpp] << 8 | p[i - bpp + 1]);
                    p[i] = static_cast<uint8_t>(v >> 8);
                    p[i + 1] = static_cast<uint8_t>(v);
                }
            } else {
                const int mask = (1 << bits) - 1;
                std::array<int, 32> last{};
                const size_t samples = n * 8 / static_cast<size_t>(bits);
                for (size_t i = 0; i < samples; ++i) {
                    const size_t bit = i * static_cast<size_t>(bits);
                    const int shift = 8 - bits - static_cast<int>(bit & 7);
                    int& l = last[i % static_cast<size_t>(colors)];
                    l = (l + (p[bit >> 3] >> shift)) & mask;
                    p[bit >> 3] = static_cast<uint8_t>((p[bit >> 3] & ~(mask << shift)) | l << shift);
                }
            }
        }
        return;
    }
    // PNG's: a byte before each row says which.
    const Bytes none(row, 0);
    const uint8_t* up = none.data();
    size_t to = 0;
    for (size_t at = 0; at < data.size(); at += row + 1) {
        const int kind = data[at];
        const size_t n = std::min(row, data.size() - at - 1);
        if (!n) break;
        uint8_t* p = data.data() + to;
        std::memmove(p, data.data() + at + 1, n);
        switch (kind) {
        case 1:
            for (size_t i = bpp; i < n; ++i) p[i] = static_cast<uint8_t>(p[i] + p[i - bpp]);
            break;
        case 2:
            for (size_t i = 0; i < n; ++i) p[i] = static_cast<uint8_t>(p[i] + up[i]);
            break;
        case 3:
            for (size_t i = 0; i < n; ++i) p[i] = static_cast<uint8_t>(p[i] + ((i >= bpp ? p[i - bpp] : 0) + up[i]) / 2);
            break;
        case 4:
            for (size_t i = 0; i < n; ++i) {
                const int a = i >= bpp ? p[i - bpp] : 0, b = up[i], c = i >= bpp ? up[i - bpp] : 0;
                const int pa = std::abs(b - c), pb = std::abs(a - c), pc = std::abs(a + b - 2 * c);
                p[i] = static_cast<uint8_t>(p[i] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c));
            }
            break;
        default: break;
        }
        up = p;
        to += n;
    }
    data.resize(to);
}

} // namespace bro::pdf::read
