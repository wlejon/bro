// bro_woff_test [font.ttf]...: each font (Inter, given none) packed as WOFF2 and unpacked again is
// the same font, table by table and glyph by glyph, and a damaged file is
// refused or read, never worse.
#include "gfx/font.h"
#include "gfx/woff.h"
#include "gfx/woff_format.h"

#include "compress/stream.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>

using namespace bro::gfx;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
}

std::map<uint32_t, std::span<const uint8_t>> tablesOf(std::span<const uint8_t> font, bool sums) {
    std::map<uint32_t, std::span<const uint8_t>> out;
    woff::Reader r(font);
    r.take(4);
    const uint32_t n = r.u16();
    r.take(6);
    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t tag = r.u32(), sum = r.u32(), at = r.u32(), size = r.u32();
        out[tag] = font.subspan(at, size);
        if (sums && tag != woff::tag("head")) check(woff::checksum(out[tag]) == sum, "a table's checksum");
    }
    return out;
}

FaceRef faceOf(const std::vector<uint8_t>& bytes) {
    auto keep = std::make_shared<std::vector<uint8_t>>(bytes);
    const void* at = keep->data();
    return loadFace(keep, at, bytes.size());
}

bool samePath(const Path& a, const Path& b) {
    return std::equal(a.verbs().begin(), a.verbs().end(), b.verbs().begin(), b.verbs().end()) &&
           std::equal(a.points().begin(), a.points().end(), b.points().begin(), b.points().end(),
                      [](Point p, Point q) { return p.x == q.x && p.y == q.y; });
}

void roundTrip(const std::string& name, const std::vector<uint8_t>& font) {
    const auto before = tablesOf(font, false);
    std::vector<uint8_t> packed;
    for (const int quality : {1, 5, 11}) {
        std::string error;
        packed = packWoff2(font, quality, error);
        check(!packed.empty(), name + ": packed (" + error + ")");
        if (packed.empty()) return;
        std::printf("%s: %zu bytes, %zu at quality %d\n", name.c_str(), font.size(), packed.size(), quality);
        const std::vector<uint8_t> back = unpackWoff(packed, error);
        check(!back.empty(), name + ": unpacked (" + error + ")");
        if (back.empty()) return;
        const auto after = tablesOf(back, true);
        check(woff::checksum(back) == 0xB1B0AFBA, name + ": the whole file's checksum");
        for (const auto& [tag, bytes] : before) {
            if (tag == woff::tag("DSIG")) continue;
            const std::string which = name + ": table " + std::string{char(tag >> 24), char(tag >> 16), char(tag >> 8), char(tag)};
            const auto it = after.find(tag);
            check(it != after.end(), which + " is there");
            // (These three are written anew, and read below.)
            if (it == after.end() || tag == woff::tag("glyf") || tag == woff::tag("loca") || tag == woff::tag("head")) continue;
            check(std::equal(bytes.begin(), bytes.end(), it->second.begin(), it->second.end()), which + " is the same");
        }
        const FaceRef a = faceOf(font), b = faceOf(back);
        check(a && b, name + ": the system reads it");
        if (!a || !b) return;
        check(a->unitsPerEm() == b->unitsPerEm() && a->family() == b->family(), name + ": its name and size");
        const auto maxp = before.find(woff::tag("maxp"));
        const uint32_t glyphs = maxp == before.end() ? 0 : uint32_t(maxp->second[4] << 8 | maxp->second[5]);
        uint32_t different = 0;
        for (uint32_t g = 0; g < glyphs; g += glyphs > 4000 ? 7 : 1) {
            const uint16_t id = uint16_t(g);
            if (a->advance(id, 100, Hint::None) != b->advance(id, 100, Hint::None) ||
                !samePath(a->outline(id, 100, Hint::None), b->outline(id, 100, Hint::None))) {
                ++different;
            }
        }
        check(!different, name + ": " + std::to_string(different) + " glyphs differ");
    }

    // Cut short, it is refused; with bytes changed, it is whatever it is.
    std::string error;
    for (size_t n = 0; n + 4 < packed.size(); n += packed.size() / 40 + 1) {
        check(unpackWoff(std::span<const uint8_t>(packed).first(n), error).empty(), name + ": cut at " + std::to_string(n));
    }
    uint32_t random = 1;
    const auto next = [&random] {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        return random;
    };
    for (int k = 0; k < 60; ++k) {
        std::vector<uint8_t> damaged = packed;
        const size_t range = k % 2 ? damaged.size() : std::min<size_t>(damaged.size(), 200);
        for (int n = 0; n < 3; ++n) damaged[next() % range] ^= uint8_t(1 + next() % 255);
        unpackWoff(damaged, error);
    }

    // The transformed tables themselves damaged, under a Brotli stream that is whole.
    woff::Reader r(packed);
    r.take(12);
    const uint32_t count = r.u16();
    r.take(6);
    const uint32_t size = r.u32();
    r.take(24);
    for (uint32_t k = 0; k < count; ++k) {
        const uint8_t flags = r.u8();
        const uint32_t tag = (flags & 63) == 63 ? r.u32() : woff::kTags[flags & 63];
        const bool outlines = tag == woff::tag("glyf") || tag == woff::tag("loca");
        r.base128();
        if ((flags >> 6) == (outlines ? 0 : 1)) r.base128();
    }
    const std::span<const uint8_t> directory = std::span<const uint8_t>(packed).first(r.at());
    std::vector<uint8_t> tables;
    check(brokit::compress::decompress(brokit::compress::Format::Brotli, r.take(size), tables), name + ": its tables");
    for (int k = 0; k < 40 && !tables.empty(); ++k) {
        std::vector<uint8_t> damaged = tables;
        for (int n = 0; n < 1 + k; ++n) damaged[next() % damaged.size()] = uint8_t(next());
        std::vector<uint8_t> stream, file(directory.begin(), directory.end());
        brokit::compress::EncoderOptions o;
        o.level = 0;
        brokit::compress::compress(brokit::compress::Format::Brotli, damaged, stream, o);
        woff::set32(file, 20, uint32_t(stream.size()));
        file.insert(file.end(), stream.begin(), stream.end());
        unpackWoff(file, error);
    }
    std::printf("%s: done\n", name.c_str());
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> names(argv + 1, argv + argc);
    if (names.empty()) names.push_back(BRO_WOFF_TEST_FONT);
    for (const std::string& name : names) {
        std::ifstream file(name, std::ios::binary);
        const std::vector<uint8_t> font((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        check(!font.empty(), name + " can be read");
        if (!font.empty()) roundTrip(name, font);
    }
    std::printf("%d failed\n", failures);
    return failures ? 1 : 0;
}
