#include "pdf/read/jbig2_huffman.h"

#include <algorithm>

namespace bro::pdf::read::jbig2 {

HuffmanTable::HuffmanTable(const std::vector<HuffmanLine>& lines) {
    for (const HuffmanLine& l : lines) if (l.prefix && l.prefix <= 32) ++counts_[l.prefix];
    std::array<size_t, 34> at{};
    for (size_t n = 1; n <= 32; ++n) at[n + 1] = at[n] + counts_[n];
    lines_.resize(at[33]);
    for (const HuffmanLine& l : lines) if (l.prefix && l.prefix <= 32) lines_[at[l.prefix]++] = l;
}

bool HuffmanTable::read(HuffmanBits& in, int& v) const {
    uint64_t code = 0, first = 0;
    size_t before = 0;
    for (size_t n = 1; n <= 32; ++n) {
        code = code << 1 | in.bit();
        const uint64_t count = counts_[n];
        if (code >= first && code - first < count) {
            const HuffmanLine& l = lines_[before + static_cast<size_t>(code - first)];
            if (l.kind == HuffmanLine::None) return false;
            const int64_t more = in.take(l.range);
            v = static_cast<int>(std::clamp<int64_t>(l.kind == HuffmanLine::Lower ? l.low - more : l.low + more, -(int64_t{1} << 30), int64_t{1} << 30));
            return true;
        }
        before += static_cast<size_t>(count);
        first = (first + count) << 1;
    }
    throw Failed{"a code that is none"};
}

int HuffmanTable::must(HuffmanBits& in) const {
    int v = 0;
    if (!read(in, v)) throw Failed{"a number is missing"};
    return v;
}

const HuffmanTable& standardTable(int number) {
    constexpr auto Lower = HuffmanLine::Lower, Upper = HuffmanLine::Upper, None = HuffmanLine::None;
    static const std::array<HuffmanTable, 15> tables = {
        HuffmanTable({{0, 1, 4}, {16, 2, 8}, {272, 3, 16}, {65808, 3, 32, Upper}}),
        HuffmanTable({{0, 1, 0}, {1, 2, 0}, {2, 3, 0}, {3, 4, 3}, {11, 5, 6}, {75, 6, 32, Upper}, {0, 6, 0, None}}),
        HuffmanTable({{-256, 8, 8}, {0, 1, 0}, {1, 2, 0}, {2, 3, 0}, {3, 4, 3}, {11, 5, 6}, {-257, 8, 32, Lower}, {75, 7, 32, Upper}, {0, 6, 0, None}}),
        HuffmanTable({{1, 1, 0}, {2, 2, 0}, {3, 3, 0}, {4, 4, 3}, {12, 5, 6}, {76, 5, 32, Upper}}),
        HuffmanTable({{-255, 7, 8}, {1, 1, 0}, {2, 2, 0}, {3, 3, 0}, {4, 4, 3}, {12, 5, 6}, {-256, 7, 32, Lower}, {76, 6, 32, Upper}}),
        HuffmanTable({{-2048, 5, 10}, {-1024, 4, 9}, {-512, 4, 8}, {-256, 4, 7}, {-128, 5, 6}, {-64, 5, 5}, {-32, 4, 5}, {0, 2, 7}, {128, 3, 7}, {256, 3, 8},
                      {512, 4, 9}, {1024, 4, 10}, {-2049, 6, 32, Lower}, {2048, 6, 32, Upper}}),
        HuffmanTable({{-1024, 4, 9}, {-512, 3, 8}, {-256, 4, 7}, {-128, 5, 6}, {-64, 5, 5}, {-32, 4, 5}, {0, 4, 5}, {32, 5, 5}, {64, 5, 6}, {128, 4, 7},
                      {256, 3, 8}, {512, 3, 9}, {1024, 3, 10}, {-1025, 5, 32, Lower}, {2048, 5, 32, Upper}}),
        HuffmanTable({{-15, 8, 3}, {-7, 9, 1}, {-5, 8, 1}, {-3, 9, 0}, {-2, 7, 0}, {-1, 4, 0}, {0, 2, 1}, {2, 5, 0}, {3, 6, 0}, {4, 3, 4}, {20, 6, 1},
                      {22, 4, 4}, {38, 4, 5}, {70, 5, 6}, {134, 5, 7}, {262, 6, 7}, {390, 7, 8}, {646, 6, 10}, {-16, 9, 32, Lower}, {1670, 9, 32, Upper},
                      {0, 2, 0, None}}),
        HuffmanTable({{-31, 8, 4}, {-15, 9, 2}, {-11, 8, 2}, {-7, 9, 1}, {-5, 7, 1}, {-3, 4, 1}, {-1, 3, 1}, {1, 3, 1}, {3, 5, 1}, {5, 6, 1}, {7, 3, 5},
                      {39, 6, 2}, {43, 4, 5}, {75, 4, 6}, {139, 5, 7}, {267, 5, 8}, {523, 6, 8}, {779, 7, 9}, {1291, 6, 11}, {-32, 9, 32, Lower},
                      {3339, 9, 32, Upper}, {0, 2, 0, None}}),
        HuffmanTable({{-21, 7, 4}, {-5, 8, 0}, {-4, 7, 0}, {-3, 5, 0}, {-2, 2, 2}, {2, 5, 0}, {3, 6, 0}, {4, 7, 0}, {5, 8, 0}, {6, 2, 6}, {70, 5, 5},
                      {102, 6, 5}, {134, 6, 6}, {198, 6, 7}, {326, 6, 8}, {582, 6, 9}, {1094, 6, 10}, {2118, 7, 11}, {-22, 8, 32, Lower},
                      {4166, 8, 32, Upper}, {0, 2, 0, None}}),
        HuffmanTable({{1, 1, 0}, {2, 2, 1}, {4, 4, 0}, {5, 4, 1}, {7, 5, 1}, {9, 5, 2}, {13, 6, 2}, {17, 7, 2}, {21, 7, 3}, {29, 7, 4}, {45, 7, 5},
                      {77, 7, 6}, {141, 7, 32, Upper}}),
        HuffmanTable({{1, 1, 0}, {2, 2, 0}, {3, 3, 1}, {5, 5, 0}, {6, 5, 1}, {8, 6, 1}, {10, 7, 0}, {11, 7, 1}, {13, 7, 2}, {17, 7, 3}, {25, 7, 4},
                      {41, 8, 5}, {73, 8, 32, Upper}}),
        HuffmanTable({{1, 1, 0}, {2, 3, 0}, {3, 4, 0}, {4, 5, 0}, {5, 4, 1}, {7, 3, 3}, {15, 6, 1}, {17, 6, 2}, {21, 6, 3}, {29, 6, 4}, {45, 6, 5},
                      {77, 7, 6}, {141, 7, 32, Upper}}),
        HuffmanTable({{-2, 3, 0}, {-1, 3, 0}, {0, 1, 0}, {1, 3, 0}, {2, 3, 0}}),
        HuffmanTable({{-24, 7, 4}, {-8, 6, 2}, {-4, 5, 1}, {-2, 4, 0}, {-1, 3, 0}, {0, 1, 0}, {1, 3, 0}, {2, 4, 0}, {3, 5, 1}, {5, 6, 2}, {9, 7, 4},
                      {-25, 7, 32, Lower}, {25, 7, 32, Upper}})};
    return tables[static_cast<size_t>(std::clamp(number, 1, 15) - 1)];
}

HuffmanTable readTable(const uint8_t* data, size_t size) {
    HuffmanBits in(data, size);
    const uint32_t flags = in.take(8);
    const int prefixBits = static_cast<int>(flags >> 1 & 7) + 1, rangeBits = static_cast<int>(flags >> 4 & 7) + 1;
    const int64_t low = static_cast<int32_t>(in.take(32)), high = static_cast<int32_t>(in.take(32));
    std::vector<HuffmanLine> lines;
    const auto add = [&](int64_t from, uint32_t prefix, uint32_t range, HuffmanLine::Kind kind) {
        if (prefix > 32 || range > 32) throw Failed{"a table that is none"};
        lines.push_back({static_cast<int>(std::clamp<int64_t>(from, INT32_MIN, INT32_MAX)), static_cast<uint8_t>(prefix), static_cast<uint8_t>(range), kind});
    };
    int64_t at = low;
    while (at < high) {
        const uint32_t prefix = in.take(prefixBits), range = in.take(rangeBits);
        add(at, prefix, range, HuffmanLine::Plain);
        at += int64_t{1} << range;
    }
    add(low - 1, in.take(prefixBits), 32, HuffmanLine::Lower);
    add(at, in.take(prefixBits), 32, HuffmanLine::Upper);
    if (flags & 1) add(0, in.take(prefixBits), 0, HuffmanLine::None);
    return HuffmanTable(lines);
}

} // namespace bro::pdf::read::jbig2
