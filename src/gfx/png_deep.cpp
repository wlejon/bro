#include "gfx/png_deep.h"

#include "compress/stream.h"

#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>

namespace bro::gfx {

namespace {

namespace cz = brokit::compress;
using Bytes = std::vector<uint8_t>;

void put16(Bytes& b, uint32_t v) { b.push_back(uint8_t(v >> 8)), b.push_back(uint8_t(v)); }
void put32(Bytes& b, uint32_t v) { put16(b, v >> 16), put16(b, v & 0xffff); }
void put(Bytes& b, std::string_view s) { b.insert(b.end(), s.begin(), s.end()); }
void put(Bytes& b, const Bytes& s) { b.insert(b.end(), s.begin(), s.end()); }

void chunk(Bytes& out, std::string_view name, const Bytes& body) {
    put32(out, uint32_t(body.size()));
    const size_t from = out.size();
    put(out, name);
    put(out, body);
    put32(out, cz::crc32(std::span<const uint8_t>(out).subspan(from)));
}

// ST 2084, of light in units of white.
float pq(float c) {
    const float y = std::pow(std::clamp(c * 203 / 10000, 0.0f, 1.0f), 0.1593017578125f);
    return std::pow((0.8359375f + 18.8515625f * y) / (1 + 18.6875f * y), 78.84375f);
}

int nearest(int a, int b, int c) {
    const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

// A row through whichever of the five filters leaves the smallest numbers.
void filterRow(const uint8_t* row, const uint8_t* above, size_t n, size_t pixel, Bytes& tried, Bytes& out) {
    size_t best = SIZE_MAX;
    const size_t at = out.size();
    out.resize(at + n + 1);
    for (uint8_t kind = 0; kind < 5; ++kind) {
        size_t sum = 0;
        for (size_t k = 0; k < n && sum < best; ++k) {
            const int a = k >= pixel ? row[k - pixel] : 0, b = above ? above[k] : 0;
            const int c = above && k >= pixel ? above[k - pixel] : 0;
            const int guess = kind == 0 ? 0 : kind == 1 ? a : kind == 2 ? b : kind == 3 ? (a + b) / 2 : nearest(a, b, c);
            tried[k] = uint8_t(row[k] - guess);
            sum += size_t(std::abs(int(int8_t(tried[k]))));
        }
        if (sum >= best) continue;
        best = sum;
        out[at] = kind;
        std::memcpy(&out[at + 1], tried.data(), n);
    }
}

} // namespace

std::vector<uint8_t> iccProfile(Space space) {
    auto fixed = [](Bytes& b, double v) { put32(b, uint32_t(int32_t(std::lround(v * 65536)))); };
    auto xyz = [&](double x, double y, double z) {
        Bytes b;
        put(b, "XYZ "), put32(b, 0);
        fixed(b, x), fixed(b, y), fixed(b, z);
        return b;
    };
    auto text = [](std::string_view s) {
        Bytes b;
        put(b, "mluc"), put32(b, 0), put32(b, 1), put32(b, 12);
        put(b, "enUS"), put32(b, uint32_t(s.size() * 2)), put32(b, 28);
        for (char c : s) put16(b, uint8_t(c));
        return b;
    };
    Bytes curve;
    put(curve, "para"), put32(curve, 0);
    if (isLinear(space)) {
        put16(curve, 0), put16(curve, 0);
        fixed(curve, 1);
    } else {
        put16(curve, 3), put16(curve, 0);
        for (double v : {2.4, 1 / 1.055, 0.055 / 1.055, 1 / 12.92, 0.04045}) fixed(curve, v);
    }
    // The primaries as D50's white has them, and what brought them there.
    Bytes white;
    put(white, "sf32"), put32(white, 0);
    for (double v : {1.04788, 0.02292, -0.05019, 0.02959, 0.99048, -0.01706, -0.00923, 0.01508, 0.75168}) fixed(white, v);
    static constexpr const char* kNames[] = {"sRGB", "Display P3", "sRGB linear", "Display P3 linear"};
    const bool p3 = isP3(space);
    const struct { const char* name; Bytes body; } tags[] = {
        {"desc", text(kNames[int(space)])},
        {"cprt", text("No copyright, use freely")},
        {"wtpt", xyz(0.9642, 1, 0.8249)},
        {"chad", white},
        {"rXYZ", p3 ? xyz(0.51512, 0.24120, -0.00105) : xyz(0.43607, 0.22249, 0.01392)},
        {"gXYZ", p3 ? xyz(0.29198, 0.69225, 0.04189) : xyz(0.38515, 0.71687, 0.09708)},
        {"bXYZ", p3 ? xyz(0.15710, 0.06657, 0.78407) : xyz(0.14307, 0.06061, 0.71410)},
        {"rTRC", curve},
        {"gTRC", {}},   // the same
        {"bTRC", {}},
    };
    constexpr size_t kTags = std::size(tags);
    Bytes list, data;
    const size_t start = 128 + 4 + 12 * kTags;
    size_t at = 0, size = 0;
    for (const auto& t : tags) {
        if (!t.body.empty()) {
            at = start + data.size();
            size = t.body.size();
            put(data, t.body);
            data.resize((data.size() + 3) & ~size_t{3});
        }
        put(list, t.name), put32(list, uint32_t(at)), put32(list, uint32_t(size));
    }
    Bytes out;
    put32(out, uint32_t(start + data.size()));
    put32(out, 0), put32(out, 0x04300000);
    put(out, "mntrRGB XYZ ");
    for (uint32_t v : {2024, 1, 1, 0, 0, 0}) put16(out, v);
    put(out, "acsp");
    out.resize(68);
    put32(out, 0xF6D6), put32(out, 0x10000), put32(out, 0xD32D);
    out.resize(128);
    put32(out, uint32_t(kTags));
    put(out, list);
    put(out, data);
    return out;
}

std::vector<uint8_t> encodePng(const float* rgba, int width, int height, PngKind kind) {
    if (!rgba || width <= 0 || height <= 0) return {};
    const bool deep = kind.deep || kind.bright;
    const size_t pixel = deep ? 8 : 4, row = size_t(width) * pixel;
    Bytes now(row), before(row), tried(row), rows;
    rows.reserve((row + 1) * size_t(height));
    for (int y = 0; y < height; ++y) {
        const float* from = rgba + size_t(y) * size_t(width) * 4;
        for (size_t k = 0; k < size_t(width) * 4; ++k) {
            float v = from[k];
            if (kind.bright && k % 4 != 3) v = pq(isLinear(kind.space) ? v : decoded(v));
            v = v > 0 ? std::min(v, 1.0f) : 0;   // (one that is no number is 0)
            if (deep) {
                const uint32_t n = uint32_t(v * 65535 + 0.5f);
                now[k * 2] = uint8_t(n >> 8), now[k * 2 + 1] = uint8_t(n);
            } else {
                now[k] = uint8_t(v * 255 + 0.5f);
            }
        }
        filterRow(now.data(), y ? before.data() : nullptr, row, pixel, tried, rows);
        std::swap(now, before);
    }
    Bytes packed;
    if (!cz::compress(cz::Format::Zlib, rows, packed)) return {};

    Bytes out{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    Bytes head;
    put32(head, uint32_t(width)), put32(head, uint32_t(height));
    head.insert(head.end(), {uint8_t(deep ? 16 : 8), 6, 0, 0, 0});
    chunk(out, "IHDR", head);
    if (kind.space == Space::Srgb && !kind.bright) {
        chunk(out, "sRGB", {0});
    } else {
        // The primaries and the curve by their numbers (H.273), and for what
        // does not know those, a profile.
        const uint8_t primaries = isP3(kind.space) ? 12 : 1, transfer = kind.bright ? 16 : isLinear(kind.space) ? 8 : 13;
        chunk(out, "cICP", {primaries, transfer, 0, 1});
        Bytes profile, body;
        if (!kind.bright && cz::compress(cz::Format::Zlib, iccProfile(kind.space), profile)) {
            put(body, "ICC");
            body.push_back(0), body.push_back(0);
            put(body, profile);
            chunk(out, "iCCP", body);
        }
    }
    chunk(out, "IDAT", packed);
    chunk(out, "IEND", {});
    return out;
}

} // namespace bro::gfx
