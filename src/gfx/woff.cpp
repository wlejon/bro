// Reads WOFF (www.w3.org/TR/WOFF) and WOFF2 (www.w3.org/TR/WOFF2) files.
#include "gfx/woff.h"

#include "gfx/woff_format.h"

#include "compress/stream.h"

#include <climits>
#include <map>

namespace bro::gfx {

namespace {

using namespace woff;
namespace cz = brokit::compress;

constexpr size_t kMostBytes = 256u << 20;   // a font unpacked
constexpr size_t kMostTables = 256;         // of one font

struct Table {
    uint32_t tag = 0;
    std::vector<uint8_t> bytes;
};

struct Font {
    uint32_t flavor = 0;
    std::vector<size_t> tables;   // by their numbers in the file
};

// The directory and tables of one font or, for a collection, of each of them
// with the tables they share written once.
std::vector<uint8_t> assemble(std::vector<Table>& tables, std::vector<Font>& fonts, bool collection) {
    Writer w;
    std::vector<size_t> directories;
    size_t at = 0;
    if (collection) {
        w.u32(kCollection);
        w.u32(0x00010000);
        w.u32(uint32_t(fonts.size()));
        at = w.bytes.size() + 4 * fonts.size();
    }
    for (const Font& f : fonts) {
        directories.push_back(at);
        if (collection) w.u32(uint32_t(at));
        at += 12 + 16 * f.tables.size();
    }
    std::vector<size_t> offsets(tables.size());
    std::vector<uint32_t> sums(tables.size());
    size_t total = at;
    for (size_t k = 0; k < tables.size(); ++k) {
        if (tables[k].tag == tag("head") && tables[k].bytes.size() >= 12) set32(tables[k].bytes, 8, 0);
        offsets[k] = total;
        sums[k] = checksum(tables[k].bytes);
        total += (tables[k].bytes.size() + 3) & ~size_t{3};
        if (total > kMostBytes * 2) throw Bad{"it is too large"};
    }
    w.bytes.reserve(total);
    for (Font& f : fonts) {
        std::sort(f.tables.begin(), f.tables.end(), [&](size_t a, size_t b) { return tables[a].tag < tables[b].tag; });
        const uint32_t n = uint32_t(f.tables.size());
        uint32_t log = 0;
        while (2u << log <= n) ++log;
        w.u32(f.flavor);
        w.u16(n);
        w.u16(16u << log);
        w.u16(log);
        w.u16(16 * n - (16u << log));
        for (const size_t t : f.tables) {
            w.u32(tables[t].tag);
            w.u32(sums[t]);
            w.u32(uint32_t(offsets[t]));
            w.u32(uint32_t(tables[t].bytes.size()));
        }
    }
    for (const Table& t : tables) {
        w.put(t.bytes);
        w.pad4();
    }
    if (!collection) {
        for (const size_t t : fonts[0].tables) {
            if (tables[t].tag == tag("head") && tables[t].bytes.size() >= 12) {
                set32(w.bytes, offsets[t] + 8, 0xB1B0AFBA - checksum(w.bytes));
            }
        }
    }
    return std::move(w.bytes);
}

std::vector<uint8_t> unpack1(std::span<const uint8_t> file) {
    Reader r(file);
    r.take(4);
    Font font;
    font.flavor = r.u32();
    r.take(4);
    const uint32_t count = r.u16();
    r.take(30);
    if (!count || count > kMostTables) throw Bad{"it has a number of tables it cannot have"};
    std::vector<Table> tables;
    size_t total = 0;
    for (uint32_t k = 0; k < count; ++k) {
        Table t;
        t.tag = r.u32();
        const size_t offset = r.u32(), packed = r.u32(), size = r.u32();
        r.take(4);
        if (offset > file.size() || packed > file.size() - offset) throw Bad{"it is cut short"};
        if (packed > size || (total += size) > kMostBytes) throw Bad{"a table has a size it cannot have"};
        const auto bytes = file.subspan(offset, packed);
        if (packed == size) {
            t.bytes.assign(bytes.begin(), bytes.end());
        } else if (!cz::decompress(cz::Format::Zlib, bytes, t.bytes, size) || t.bytes.size() != size) {
            throw Bad{"a table is damaged"};
        }
        for (const Table& other : tables) if (other.tag == t.tag) throw Bad{"it has a table twice"};
        font.tables.push_back(tables.size());
        tables.push_back(std::move(t));
    }
    std::vector<Font> fonts{std::move(font)};
    return assemble(tables, fonts, false);
}

// ---- WOFF2's transforms ------------------------------------------------------------------

struct Glyphs {
    std::vector<uint8_t> glyf, loca;
    std::vector<int16_t> xMin;
    bool longOffsets = false;
};

int withSign(uint32_t flag, uint32_t v) { return flag & 1 ? int(v) : -int(v); }

// 5.2, the triplet encoding.
Step readStep(uint8_t flag, Reader& r) {
    Step s;
    s.on = !(flag & 128);
    const uint32_t f = flag & 127;
    if (f < 10) {
        s.dy = withSign(f, ((f & 14) << 7) + r.u8());
    } else if (f < 20) {
        s.dx = withSign(f, (((f - 10) & 14) << 7) + r.u8());
    } else if (f < 84) {
        const uint32_t a = f - 20, b = r.u8();
        s.dx = withSign(f, 1 + (a & 0x30) + (b >> 4));
        s.dy = withSign(f >> 1, 1 + ((a & 0x0C) << 2) + (b & 15));
    } else if (f < 120) {
        const uint32_t a = f - 84, x = r.u8(), y = r.u8();
        s.dx = withSign(f, 1 + ((a / 12) << 8) + x);
        s.dy = withSign(f >> 1, 1 + (((a % 12) >> 2) << 8) + y);
    } else if (f < 124) {
        const uint32_t a = r.u8(), b = r.u8(), c = r.u8();
        s.dx = withSign(f, (a << 4) + (b >> 4));
        s.dy = withSign(f >> 1, ((b & 15) << 8) + c);
    } else {
        s.dx = withSign(f, r.u16());
        s.dy = withSign(f >> 1, r.u16());
    }
    return s;
}

// The points as glyf has them: a flag each, where the same one repeats
// counted, and the steps, nothing for none.
void writePoints(Writer& w, std::span<const Step> steps, bool overlap) {
    uint32_t last = 256, repeat = 0;
    Writer xs, ys;
    for (size_t k = 0; k < steps.size(); ++k) {
        const Step& s = steps[k];
        uint32_t flag = s.on ? 1 : 0;
        if (overlap && !k) flag |= 0x40;
        const auto axis = [&flag](int d, uint32_t isShort, uint32_t same, Writer& to) {
            if (!d) {
                flag |= same;
            } else if (d > -256 && d < 256) {
                flag |= isShort | (d > 0 ? same : 0);
                to.u8(uint32_t(d < 0 ? -d : d));
            } else {
                to.u16(uint32_t(d));
            }
        };
        axis(s.dx, 2, 16, xs);
        axis(s.dy, 4, 32, ys);
        if (flag == last && repeat < 255) {
            if (!repeat++) {
                w.bytes.back() |= 8;
                w.u8(1);
            } else {
                w.bytes.back() = uint8_t(repeat);
            }
        } else {
            w.u8(flag);
            repeat = 0;
        }
        last = flag;
    }
    w.put(xs.bytes);
    w.put(ys.bytes);
}

Glyphs readGlyphs(std::span<const uint8_t> transformed) {
    Reader r(transformed);
    r.take(2);
    const uint32_t options = r.u16(), count = r.u16(), format = r.u16();
    uint32_t sizes[7];
    for (uint32_t& s : sizes) s = r.u32();
    const auto stream = [&](int k) { return Reader(r.take(sizes[k])); };
    Reader contours = stream(0), points = stream(1), flags = stream(2), data = stream(3), composites = stream(4);
    Reader boxes = stream(5), instructions = stream(6);
    const auto hasBox = boxes.take(size_t{(count + 31) >> 5} * 4);
    const auto overlaps = options & 1 ? r.take((count + 7) >> 3) : std::span<const uint8_t>{};
    const auto bit = [](std::span<const uint8_t> bits, uint32_t k) { return (bits[k >> 3] & (0x80 >> (k & 7))) != 0; };

    Glyphs out;
    Writer w;
    std::vector<size_t> offsets;
    std::vector<uint32_t> ends;
    std::vector<Step> steps;
    out.xMin.assign(count, 0);
    for (uint32_t g = 0; g < count; ++g) {
        offsets.push_back(w.bytes.size());
        const uint32_t n = contours.u16();
        const bool boxed = bit(hasBox, g);
        if (!n) {
            if (boxed) throw Bad{"an empty glyph has a box"};
            continue;
        }
        w.u16(n);
        const size_t box = w.bytes.size();
        if (boxed) {
            w.put(boxes.take(8));
        } else {
            w.u32(0);
            w.u32(0);
        }
        if (n == 0xFFFF) {
            if (!boxed) throw Bad{"a composite glyph has no box"};
            bool instructed = false;
            w.put(components(composites, instructed));
            if (instructed) {
                const uint32_t size = data.short255();
                w.u16(size);
                w.put(instructions.take(size));
            }
        } else {
            ends.clear();
            uint32_t total = 0;
            for (uint32_t c = 0; c < n; ++c) {
                total += points.short255();
                if (!total || total > 0xFFFF) throw Bad{"a glyph has a number of points it cannot have"};
                ends.push_back(total - 1);
            }
            steps.clear();
            int x = 0, y = 0, x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;
            for (uint32_t k = 0; k < total; ++k) {
                const Step s = readStep(flags.u8(), data);
                x += s.dx;
                y += s.dy;
                if (x < -32768 || x > 32767 || y < -32768 || y > 32767) throw Bad{"a point is too far out"};
                x0 = std::min(x0, x);
                y0 = std::min(y0, y);
                x1 = std::max(x1, x);
                y1 = std::max(y1, y);
                // (glyf has steps of 16 bits, which wrap.)
                steps.push_back({int16_t(s.dx), int16_t(s.dy), s.on});
            }
            if (!boxed) {
                set16(w.bytes, box, uint32_t(x0));
                set16(w.bytes, box + 2, uint32_t(y0));
                set16(w.bytes, box + 4, uint32_t(x1));
                set16(w.bytes, box + 6, uint32_t(y1));
            }
            for (const uint32_t e : ends) w.u16(e);
            const uint32_t size = data.short255();
            w.u16(size);
            w.put(instructions.take(size));
            writePoints(w, steps, options & 1 && bit(overlaps, g));
        }
        out.xMin[g] = int16_t(w.bytes[box] << 8 | w.bytes[box + 1]);
        w.pad4();
        if (w.bytes.size() > kMostBytes) throw Bad{"it is too large"};
    }
    offsets.push_back(w.bytes.size());
    out.longOffsets = format != 0 || w.bytes.size() / 2 > 0xFFFF;
    Writer l;
    for (const size_t o : offsets) out.longOffsets ? l.u32(uint32_t(o)) : l.u16(uint32_t(o / 2));
    out.glyf = std::move(w.bytes);
    out.loca = std::move(l.bytes);
    return out;
}

// 5.4: the side bearings that are the glyphs' left edges are left out.
std::vector<uint8_t> readMetrics(std::span<const uint8_t> transformed, std::span<const int16_t> xMin, size_t whole) {
    Reader r(transformed);
    const uint32_t flags = r.u8();
    if (!flags || flags & ~3u) throw Bad{"its metrics are transformed in a way that does not exist"};
    if (!whole || whole > xMin.size()) throw Bad{"it has a number of metrics it cannot have"};
    const auto advances = r.take(whole * 2);
    const auto bearing = [&](size_t g, bool left) { return left ? uint16_t(xMin[g]) : r.u16(); };
    Writer w;
    for (size_t g = 0; g < whole; ++g) {
        w.put(advances.subspan(g * 2, 2));
        w.u16(bearing(g, flags & 1));
    }
    for (size_t g = whole; g < xMin.size(); ++g) w.u16(bearing(g, flags & 2));
    return std::move(w.bytes);
}

std::vector<uint8_t> unpack2(std::span<const uint8_t> file) {
    Reader r(file);
    r.take(4);
    const uint32_t flavor = r.u32();
    r.take(4);
    const uint32_t count = r.u16();
    r.take(6);
    const uint32_t packed = r.u32();
    r.take(24);
    if (!count) throw Bad{"it has no tables"};

    struct Entry {
        size_t size;
        bool transformed;
    };
    std::vector<Entry> entries;
    std::vector<Table> tables;
    size_t total = 0;
    for (uint32_t k = 0; k < count; ++k) {
        const uint8_t flags = r.u8();
        const uint32_t name = (flags & 63) == 63 ? r.u32() : kTags[flags & 63], version = flags >> 6;
        const bool outlines = name == tag("glyf") || name == tag("loca");
        Entry e{r.base128(), outlines ? version != 3 : version != 0};
        if (e.transformed) {
            if (version != (outlines ? 0 : 1) || (!outlines && name != tag("hmtx"))) {
                throw Bad{"a table is transformed in a way that does not exist"};
            }
            e.size = r.base128();
            if (name == tag("loca") && e.size) throw Bad{"its glyph offsets are not empty"};
        }
        if ((total += e.size) > kMostBytes) throw Bad{"it is too large"};
        entries.push_back(e);
        tables.push_back({name, {}});
    }

    std::vector<Font> fonts;
    if (flavor == kCollection) {
        r.take(4);
        const uint32_t n = r.short255();
        if (!n) throw Bad{"it is a collection of nothing"};
        for (uint32_t k = 0; k < n; ++k) {
            Font f;
            const uint32_t own = r.short255();
            f.flavor = r.u32();
            for (uint32_t t = 0; t < own; ++t) {
                const uint32_t index = r.short255();
                if (index >= count) throw Bad{"a font names a table there is not"};
                f.tables.push_back(index);
            }
            fonts.push_back(std::move(f));
        }
    } else {
        Font f;
        f.flavor = flavor;
        for (uint32_t t = 0; t < count; ++t) f.tables.push_back(t);
        fonts.push_back(std::move(f));
    }

    std::vector<uint8_t> all;
    std::string error;
    if (!cz::decompress(cz::Format::Brotli, r.take(packed), all, total, {}, &error)) {
        if (!cz::hasBrotliDictionary()) throw Bad{"this build has no Brotli dictionary"};
        throw Bad{"its compressed data is damaged"};
    }
    if (all.size() != total) throw Bad{"its tables are not as long as they say"};
    Reader data(all);
    std::vector<std::span<const uint8_t>> parts;
    for (size_t k = 0; k < count; ++k) {
        parts.push_back(data.take(entries[k].size));
        if (!entries[k].transformed) tables[k].bytes.assign(parts[k].begin(), parts[k].end());
    }

    // Fonts of a collection may share these, and are then to agree on them.
    std::map<size_t, Glyphs> made;   // by the number of the glyf
    std::vector<uint8_t> done(count);
    for (const Font& f : fonts) {
        if (f.tables.empty() || f.tables.size() > kMostTables) throw Bad{"it has a number of tables it cannot have"};
        const auto find = [&](uint32_t name) {
            for (const size_t t : f.tables) if (tables[t].tag == name) return t;
            return size_t(count);
        };
        for (size_t k = 0; k < f.tables.size(); ++k) {
            for (size_t j = 0; j < k; ++j) {
                if (tables[f.tables[j]].tag == tables[f.tables[k]].tag) throw Bad{"it has a table twice"};
            }
        }
        const size_t glyf = find(tag("glyf")), loca = find(tag("loca")), hmtx = find(tag("hmtx"));
        if ((glyf == count) != (loca == count)) throw Bad{"it has glyphs without offsets"};
        if (glyf != count) {
            if (entries[glyf].transformed != entries[loca].transformed) throw Bad{"only half its glyphs are transformed"};
            if (entries[glyf].transformed) {
                const auto [it, fresh] = made.try_emplace(glyf);
                if (fresh) {
                    it->second = readGlyphs(parts[glyf]);
                    tables[glyf].bytes = std::move(it->second.glyf);
                }
                if (!done[loca]) {
                    done[loca] = 1;
                    tables[loca].bytes = it->second.loca;
                    const size_t head = find(tag("head"));
                    if (head == count || tables[head].bytes.size() < 54) throw Bad{"it has no head"};
                    set16(tables[head].bytes, 50, it->second.longOffsets);
                }
            }
        }
        if (hmtx != count && entries[hmtx].transformed && !done[hmtx]) {
            const auto it = made.find(glyf);
            const size_t hhea = find(tag("hhea"));
            if (it == made.end() || hhea == count || tables[hhea].bytes.size() < 36) {
                throw Bad{"its metrics are transformed and its glyphs are not"};
            }
            done[hmtx] = 1;
            const auto& h = tables[hhea].bytes;
            tables[hmtx].bytes = readMetrics(parts[hmtx], it->second.xMin, size_t(h[34] << 8 | h[35]));
        }
    }
    return assemble(tables, fonts, flavor == kCollection);
}

} // namespace

bool isWoff(std::span<const uint8_t> file) {
    if (file.size() < 4) return false;
    const uint32_t magic = Reader(file).u32();
    return magic == kWoff || magic == kWoff2;
}

std::vector<uint8_t> unpackWoff(std::span<const uint8_t> file, std::string& error) {
    try {
        const uint32_t magic = Reader(file).u32();
        if (magic == kWoff) return unpack1(file);
        if (magic == kWoff2) return unpack2(file);
        error = "it is not a WOFF file";
    } catch (const Bad& b) {
        error = b.why;
    }
    return {};
}

} // namespace bro::gfx
