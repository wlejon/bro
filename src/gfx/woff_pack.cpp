// Writes WOFF2 files (www.w3.org/TR/WOFF2).
#include "gfx/woff.h"

#include "gfx/woff_format.h"

#include "compress/stream.h"

#include <climits>
#include <cstdlib>
#include <optional>

namespace bro::gfx {

namespace {

using namespace woff;
namespace cz = brokit::compress;

struct Table {
    uint32_t tag = 0;
    std::span<const uint8_t> bytes;
    std::vector<uint8_t> transformed;
    bool isTransformed = false;
};

uint32_t at16(std::span<const uint8_t> b, size_t at) { return uint32_t(b[at]) << 8 | b[at + 1]; }

// 5.2, the triplet encoding.
void writeStep(const Step& s, Writer& flags, Writer& data) {
    const uint32_t x = uint32_t(std::abs(s.dx)), y = uint32_t(std::abs(s.dy));
    const uint32_t off = s.on ? 0 : 128, xs = s.dx < 0 ? 0 : 1, ys = s.dy < 0 ? 0 : 1, both = xs + 2 * ys;
    if (!x && y < 1280) {
        flags.u8(off + ((y & 0xF00) >> 7) + ys);
        data.u8(y);
    } else if (!y && x < 1280) {
        flags.u8(off + 10 + ((x & 0xF00) >> 7) + xs);
        data.u8(x);
    } else if (x && y && x < 65 && y < 65) {
        flags.u8(off + 20 + ((x - 1) & 0x30) + (((y - 1) & 0x30) >> 2) + both);
        data.u8(((x - 1) & 15) << 4 | ((y - 1) & 15));
    } else if (x && y && x < 769 && y < 769) {
        flags.u8(off + 84 + 12 * ((x - 1) >> 8) + (((y - 1) >> 8) << 2) + both);
        data.u8(x - 1);
        data.u8(y - 1);
    } else if (x < 4096 && y < 4096) {
        flags.u8(off + 120 + both);
        data.u8(x >> 4);
        data.u8((x & 15) << 4 | y >> 8);
        data.u8(y);
    } else {
        flags.u8(off + 124 + both);
        data.u16(x);
        data.u16(y);
    }
}

// A simple glyph's steps from glyf's flags and coordinates.
void readPoints(Reader& r, size_t count, std::vector<Step>& steps, bool& overlap) {
    std::vector<uint8_t> flags;
    while (flags.size() < count) {
        const uint8_t f = r.u8();
        size_t n = f & 8 ? size_t{r.u8()} + 1 : 1;
        if (n > count - flags.size()) throw Bad{"a glyph has too many flags"};
        flags.insert(flags.end(), n, f);
    }
    steps.assign(count, {});
    const auto axis = [&r](uint8_t f, uint32_t isShort, uint32_t same) -> int {
        if (f & isShort) return f & same ? r.u8() : -int(r.u8());
        return f & same ? 0 : r.i16();
    };
    for (size_t k = 0; k < count; ++k) {
        steps[k].on = flags[k] & 1;
        steps[k].dx = axis(flags[k], 2, 16);
    }
    for (size_t k = 0; k < count; ++k) steps[k].dy = axis(flags[k], 4, 32);
    overlap = count && flags[0] & 0x40;
}

// glyf and loca as one transformed table, and each glyph's left edge.
std::vector<uint8_t> transformGlyphs(std::span<const uint8_t> glyf, std::span<const uint8_t> loca, bool longOffsets,
                                     uint32_t count, std::vector<int16_t>& xMin) {
    if (loca.size() < (size_t{count} + 1) * (longOffsets ? 4 : 2)) throw Bad{"its glyph offsets are cut short"};
    const auto offset = [&](size_t g) {
        return longOffsets ? size_t{at16(loca, g * 4)} << 16 | at16(loca, g * 4 + 2) : size_t{at16(loca, g * 2)} * 2;
    };
    Writer contours, points, flags, data, composites, boxes, instructions;
    std::vector<uint8_t> hasBox(size_t{(count + 31) >> 5} * 4), overlaps((count + 7) >> 3);
    bool anyOverlap = false;
    std::vector<Step> steps;
    xMin.assign(count, 0);
    for (uint32_t g = 0; g < count; ++g) {
        const size_t from = offset(g), to = offset(g + 1);
        if (from > to || to > glyf.size()) throw Bad{"a glyph is not where it says"};
        if (from == to) {
            contours.u16(0);
            continue;
        }
        Reader r(glyf.subspan(from, to - from));
        const uint32_t n = r.u16();
        const auto box = r.take(8);
        if (!n) {
            contours.u16(0);
            continue;
        }
        xMin[g] = int16_t(at16(box, 0));
        contours.u16(n);
        const auto putBox = [&] {
            hasBox[g >> 3] |= uint8_t(0x80 >> (g & 7));
            boxes.put(box);
        };
        if (n >= 0x8000) {
            if (n != 0xFFFF) throw Bad{"a glyph has a number of contours it cannot have"};
            bool instructed = false;
            composites.put(components(r, instructed));
            putBox();
            if (instructed) {
                const uint32_t size = r.u16();
                data.short255(size);
                instructions.put(r.take(size));
            }
            continue;
        }
        size_t total = 0;
        for (uint32_t c = 0; c < n; ++c) {
            const size_t end = size_t{r.u16()} + 1;
            if (end < total || end > 0xFFFF) throw Bad{"a glyph's contours are out of order"};
            points.short255(uint32_t(end - total));
            total = end;
        }
        const uint32_t size = r.u16();
        const auto code = r.take(size);
        bool overlap = false;
        readPoints(r, total, steps, overlap);
        int x = 0, y = 0, x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;
        for (const Step& s : steps) {
            writeStep(s, flags, data);
            x += s.dx;
            y += s.dy;
            if (x < -32768 || x > 32767 || y < -32768 || y > 32767) throw Bad{"a point is too far out"};
            x0 = std::min(x0, x);
            y0 = std::min(y0, y);
            x1 = std::max(x1, x);
            y1 = std::max(y1, y);
        }
        data.short255(size);
        instructions.put(code);
        if (overlap) {
            anyOverlap = true;
            overlaps[g >> 3] |= uint8_t(0x80 >> (g & 7));
        }
        if (int16_t(at16(box, 0)) != x0 || int16_t(at16(box, 2)) != y0 || int16_t(at16(box, 4)) != x1 ||
            int16_t(at16(box, 6)) != y1) {
            putBox();
        }
    }
    Writer w;
    w.u16(0);
    w.u16(anyOverlap);
    w.u16(count);
    w.u16(longOffsets);
    w.u32(uint32_t(contours.bytes.size()));
    w.u32(uint32_t(points.bytes.size()));
    w.u32(uint32_t(flags.bytes.size()));
    w.u32(uint32_t(data.bytes.size()));
    w.u32(uint32_t(composites.bytes.size()));
    w.u32(uint32_t(hasBox.size() + boxes.bytes.size()));
    w.u32(uint32_t(instructions.bytes.size()));
    for (const Writer* s : {&contours, &points, &flags, &data, &composites}) w.put(s->bytes);
    w.put(hasBox);
    w.put(boxes.bytes);
    w.put(instructions.bytes);
    if (anyOverlap) w.put(overlaps);
    return std::move(w.bytes);
}

// The metrics without the side bearings that are left edges; nothing when they are not.
std::optional<std::vector<uint8_t>> transformMetrics(std::span<const uint8_t> hmtx, std::span<const int16_t> xMin,
                                                     size_t whole) {
    const size_t count = xMin.size();
    if (!whole || whole > count || hmtx.size() != whole * 4 + (count - whole) * 2) return std::nullopt;
    bool first = true, rest = true;
    for (size_t g = 0; g < whole; ++g) first &= int16_t(at16(hmtx, g * 4 + 2)) == xMin[g];
    for (size_t g = whole; g < count; ++g) rest &= int16_t(at16(hmtx, whole * 4 + (g - whole) * 2)) == xMin[g];
    if (!first && !rest) return std::nullopt;
    Writer w;
    w.u8((first ? 1 : 0) | (rest ? 2 : 0));
    for (size_t g = 0; g < whole; ++g) w.put(hmtx.subspan(g * 4, 2));
    if (!first) for (size_t g = 0; g < whole; ++g) w.put(hmtx.subspan(g * 4 + 2, 2));
    if (!rest) w.put(hmtx.subspan(whole * 4));
    return std::move(w.bytes);
}

std::vector<uint8_t> pack(std::span<const uint8_t> font, int quality) {
    Reader r(font);
    const uint32_t flavor = r.u32();
    if (flavor != 0x00010000 && flavor != tag("OTTO") && flavor != tag("true")) throw Bad{"it is not one font"};
    const uint32_t count = r.u16();
    r.take(6);
    std::vector<Table> tables;
    size_t whole = 12;
    for (uint32_t k = 0; k < count; ++k) {
        Table t;
        t.tag = r.u32();
        r.take(4);
        const size_t offset = r.u32(), size = r.u32();
        if (offset > font.size() || size > font.size() - offset) throw Bad{"it is cut short"};
        t.bytes = font.subspan(offset, size);
        if (t.tag == tag("DSIG")) continue;   // a signature of the file as it was
        whole += 16 + ((size + 3) & ~size_t{3});
        tables.push_back(std::move(t));
    }
    if (tables.empty()) throw Bad{"it has no tables"};
    // In order, but loca straight after glyf.
    const auto order = [](uint32_t t) { return t == tag("loca") ? uint64_t{tag("glyf")} * 2 + 1 : uint64_t{t} * 2; };
    std::sort(tables.begin(), tables.end(), [&](const Table& a, const Table& b) { return order(a.tag) < order(b.tag); });

    const auto find = [&](uint32_t name) -> Table* {
        for (Table& t : tables) if (t.tag == name) return &t;
        return nullptr;
    };
    Table *head = find(tag("head")), *maxp = find(tag("maxp")), *glyf = find(tag("glyf")), *loca = find(tag("loca"));
    Table *hhea = find(tag("hhea")), *hmtx = find(tag("hmtx"));
    if (!glyf != !loca) throw Bad{"it has glyphs without offsets"};
    std::vector<uint8_t> newHead;
    if (head && head->bytes.size() >= 54) {
        // Bit 11: the font was changed and nothing was lost.
        newHead.assign(head->bytes.begin(), head->bytes.end());
        newHead[16] |= 0x08;
        head->bytes = newHead;
        if (glyf && maxp && maxp->bytes.size() >= 6) {
            try {
                std::vector<int16_t> xMin;
                glyf->transformed = transformGlyphs(glyf->bytes, loca->bytes, at16(newHead, 50) != 0,
                                                    at16(maxp->bytes, 4), xMin);
                glyf->isTransformed = loca->isTransformed = true;
                if (hhea && hmtx && hhea->bytes.size() >= 36) {
                    if (auto m = transformMetrics(hmtx->bytes, xMin, at16(hhea->bytes, 34))) {
                        hmtx->transformed = std::move(*m);
                        hmtx->isTransformed = true;
                    }
                }
            } catch (const Bad&) {
                // Glyphs the transform cannot say go as they are.
            }
        }
    }

    Writer directory, data;
    for (const Table& t : tables) {
        const bool outlines = t.tag == tag("glyf") || t.tag == tag("loca");
        const uint32_t version = outlines ? (t.isTransformed ? 0 : 3) : (t.isTransformed ? 1 : 0);
        const auto known = std::find(kTags.begin(), kTags.end(), t.tag);
        directory.u8(version << 6 | uint32_t(known - kTags.begin()));   // (63 for one that is not)
        if (known == kTags.end()) directory.u32(t.tag);
        directory.base128(uint32_t(t.bytes.size()));
        if (t.isTransformed) directory.base128(uint32_t(t.transformed.size()));
        data.put(t.isTransformed ? std::span<const uint8_t>(t.transformed) : t.bytes);
    }
    cz::EncoderOptions o;
    o.level = quality;
    o.mode = cz::BrotliMode::Font;
    std::vector<uint8_t> packed;
    if (!cz::compress(cz::Format::Brotli, data.bytes, packed, o)) throw Bad{"it cannot be compressed"};

    Writer w;
    w.u32(kWoff2);
    w.u32(flavor);
    w.u32(uint32_t((48 + directory.bytes.size() + packed.size() + 3) & ~size_t{3}));
    w.u16(uint32_t(tables.size()));
    w.u16(0);
    w.u32(uint32_t(whole));
    w.u32(uint32_t(packed.size()));
    w.u32(0x00010000);                       // the file's own version
    for (int k = 0; k < 5; ++k) w.u32(0);    // no metadata, no private data
    w.put(directory.bytes);
    w.put(packed);
    w.pad4();
    return std::move(w.bytes);
}

} // namespace

std::vector<uint8_t> packWoff2(std::span<const uint8_t> font, int quality, std::string& error) {
    try {
        return pack(font, quality);
    } catch (const Bad& b) {
        error = b.why;
        return {};
    }
}

} // namespace bro::gfx
