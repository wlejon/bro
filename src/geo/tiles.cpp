// Mapbox vector tiles, and the header and directories of PMTiles archives.

#include "geo/box_clip.h"
#include "geo/formats.h"
#include "geo/index.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace bro::geo {

namespace {

// Protocol Buffers, as much as tiles use.
struct Pb {
    View b;
    size_t at = 0;

    bool more() const { return at < b.size(); }
    uint64_t varint() {
        uint64_t v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (at >= b.size()) break;
            const uint8_t c = b[at++];
            v |= uint64_t{c & 0x7Fu} << shift;
            if (!(c & 0x80)) return v;
        }
        fail("the tile is damaged or cut short");
    }
    View bytes() {
        const uint64_t n = varint();
        if (n > b.size() - at) fail("the tile is damaged or cut short");
        const View v = b.subspan(at, static_cast<size_t>(n));
        at += static_cast<size_t>(n);
        return v;
    }
    std::string text() {
        const View v = bytes();
        return std::string(reinterpret_cast<const char*>(v.data()), v.size());
    }
    template <class T>
    T fixed() {
        if (b.size() - at < sizeof(T)) fail("the tile is damaged or cut short");
        T v;
        std::memcpy(&v, b.data() + at, sizeof v);
        at += sizeof v;
        return v;
    }
    void skip(uint32_t wire) {
        if (wire == 0) varint();
        else if (wire == 1) fixed<uint64_t>();
        else if (wire == 2) bytes();
        else if (wire == 5) fixed<uint32_t>();
        else fail("the tile is damaged");
    }
};
int64_t unzig(uint64_t v) { return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1); }

struct TileFeature {
    uint64_t id = 0;
    bool hasId = false;
    uint32_t type = 0;
    View tags, geometry;
};

void tileGeometry(Layer& l, const TileFeature& f, double scale) {
    Pb g{f.geometry};
    int64_t x = 0, y = 0;
    double outer = 0;
    bool outline = false;
    std::vector<Pt> ring;
    const Part kind = f.type == 1 ? Part::Points : Part::Line;
    const auto flush = [&] {
        if (f.type == 2) l.closePart(Part::Line);
        else if (f.type == 3 && !ring.empty()) {
            // The first ring's direction is an outline's; the others are holes.
            const double a = ringArea(ring);
            if (outer == 0) outer = a;
            if (a != 0) {
                if (a * outer > 0) l.points(ring), outline = l.closePart(Part::Outer);
                else if (outline) l.add(Part::Hole, ring);
            }
            ring.clear();
        }
    };
    while (g.more()) {
        const uint64_t c = g.varint();
        const uint32_t what = c & 7;
        if (what == 7) continue;
        if (what != 1 && what != 2) fail("the tile's geometry is damaged");
        for (uint64_t n = c >> 3; n > 0; --n) {
            x += unzig(g.varint());
            y += unzig(g.varint());
            if (what == 1 && kind != Part::Points) flush();
            const Pt p{static_cast<double>(x) * scale, static_cast<double>(y) * scale};
            if (f.type == 3) ring.push_back(p);
            else l.point(p);
        }
    }
    flush();
    if (kind == Part::Points && l.pts.size() > l.partAt.back()) l.closePart(Part::Points);
}

Layer tileLayer(View bytes) {
    Pb p{bytes};
    Layer l;
    l.epsg = 0;
    std::vector<TileFeature> features;
    std::vector<std::string> keys;
    std::vector<Cell> values;
    double extent = 4096;
    while (p.more()) {
        const uint64_t tag = p.varint();
        switch (tag) {
            case 10: l.name = p.text(); break;
            case 18: {
                Pb f{p.bytes()};
                TileFeature t;
                while (f.more()) {
                    const uint64_t k = f.varint();
                    if (k == 8) t.id = f.varint(), t.hasId = true;
                    else if (k == 18) t.tags = f.bytes();
                    else if (k == 24) t.type = static_cast<uint32_t>(f.varint());
                    else if (k == 34) t.geometry = f.bytes();
                    else f.skip(k & 7);
                }
                features.push_back(t);
                break;
            }
            case 26: keys.push_back(p.text()); break;
            case 34: {
                Pb v{p.bytes()};
                Cell c;
                while (v.more()) {
                    const uint64_t k = v.varint();
                    if (k == 10) c = Cell::string(v.text());
                    else if (k == 21) c = Cell::number(v.fixed<float>());
                    else if (k == 25) c = Cell::number(v.fixed<double>());
                    else if (k == 32) c = Cell::number(static_cast<double>(static_cast<int64_t>(v.varint())));
                    else if (k == 40) c = Cell::number(static_cast<double>(v.varint()));
                    else if (k == 48) c = Cell::number(static_cast<double>(unzig(v.varint())));
                    else if (k == 56) c = Cell::boolean(v.varint() != 0);
                    else v.skip(k & 7);
                }
                values.push_back(std::move(c));
                break;
            }
            case 40: extent = static_cast<double>(std::max<uint64_t>(p.varint(), 1)); break;
            default: p.skip(tag & 7);
        }
    }
    for (const TileFeature& f : features) {
        tileGeometry(l, f, 1 / extent);
        for (Pb t{f.tags}; t.more();) {
            const uint64_t k = t.varint(), v = t.varint();
            if (k >= keys.size() || v >= values.size()) fail("the tile's properties are damaged");
            l.cell(keys[k], values[v]);
        }
        if (f.hasId && !l.hasCell("id")) l.cell("id", Cell::number(static_cast<double>(f.id)));
        l.closeFeature();
    }
    return l;
}

}  // namespace

std::vector<Layer> readTile(View bytes) {
    std::vector<Layer> out;
    for (Pb p{bytes}; p.more();) {
        const uint64_t tag = p.varint();
        if (tag == 26) out.push_back(tileLayer(p.bytes()));
        else p.skip(tag & 7);
    }
    return out;
}

void placeTile(Layer& l, int z, uint32_t x, uint32_t y) {
    const double n = std::ldexp(1.0, z);
    for (Pt& p : l.pts) p = {(x + p.x) / n * 360 - 180, std::atan(std::sinh(kPi * (1 - 2 * (y + p.y) / n))) * kDeg};
    l.epsg = 4326;
}

namespace {

void varint(Bytes& o, uint64_t v) {
    for (; v >= 0x80; v >>= 7) o.push_back(static_cast<uint8_t>(v | 0x80));
    o.push_back(static_cast<uint8_t>(v));
}
void field(Bytes& o, uint32_t tag, View v) {
    varint(o, tag);
    varint(o, v.size());
    o.insert(o.end(), v.begin(), v.end());
}
void field(Bytes& o, uint32_t tag, const std::string& s) { field(o, tag, View(reinterpret_cast<const uint8_t*>(s.data()), s.size())); }

struct TileGeometry {
    Bytes out;
    int64_t x = 0, y = 0;

    void step(int64_t nx, int64_t ny) {
        for (const int64_t d : {nx - x, ny - y}) varint(out, (static_cast<uint64_t>(d) << 1) ^ static_cast<uint64_t>(d >> 63));
        x = nx, y = ny;
    }
    void run(std::span<const Pt> pts, bool ring) {
        std::vector<std::pair<int64_t, int64_t>> q;
        for (const Pt& p : pts) {
            const std::pair<int64_t, int64_t> at{std::llround(p.x), std::llround(p.y)};
            if (q.empty() || q.back() != at) q.push_back(at);
        }
        if (ring) while (q.size() > 1 && q.back() == q.front()) q.pop_back();
        if (q.size() < (ring ? 3u : 2u)) return;
        varint(out, 1 | 1 << 3);
        step(q[0].first, q[0].second);
        varint(out, 2 | (q.size() - 1) << 3);
        for (size_t i = 1; i < q.size(); ++i) step(q[i].first, q[i].second);
        if (ring) varint(out, 7 | 1 << 3);
    }
};

}  // namespace

Bytes writeTile(std::span<const Layer* const> layers, int z, uint32_t x, uint32_t y, int extent, double margin) {
    const double n = std::ldexp(1.0, z), e = extent, edge = margin * e;
    const Box within{-edge, -edge, e + edge, e + edge};
    const auto place = [&](Pt p) {
        const double s = std::sin(std::clamp(p.y, -89.9, 89.9) * kRad);
        return Pt{((p.x + 180) / 360 * n - x) * e, ((0.5 - std::atanh(s) / (2 * kPi)) * n - y) * e};
    };
    Bytes tile;
    for (const Layer* l : layers) {
        Bytes features, keyBytes, valueBytes;
        std::unordered_map<std::string, uint64_t> values;
        std::vector<int64_t> key(l->cols.size(), -1);
        uint64_t keys = 0;
        for (size_t f = 0; f < l->size(); ++f) {
            const Box b = l->box(f);
            if (b.empty()) continue;
            const Pt a = place({b.x0, b.y1}), c = place({b.x1, b.y0});
            if (!Box{a.x, a.y, c.x, c.y}.meets(within)) continue;
            // One feature of a tile has one kind: the most telling this one has.
            uint32_t type = 1;
            for (size_t p = l->firstPart(f); p < l->endPart(f); ++p)
                type = std::max(type, l->kinds[p] == Part::Points ? 1u : l->kinds[p] == Part::Line ? 2u : 3u);
            TileGeometry g;
            std::vector<std::pair<int64_t, int64_t>> points;
            std::vector<Pt> run;
            for (size_t p = l->firstPart(f); p < l->endPart(f); ++p) {
                run.clear();
                for (const Pt& q : l->part(p)) run.push_back(place(q));
                if (type == 1) {
                    for (const Pt& q : run)
                        if (within.holds(q)) points.emplace_back(std::llround(q.x), std::llround(q.y));
                } else if (type == 2) {
                    if (l->kinds[p] == Part::Line) clipLine(run, within, [&](const std::vector<Pt>& r) { g.run(r, false); });
                } else if (l->kinds[p] >= Part::Outer) {
                    clipRing(run, within);
                    if ((ringArea(run) > 0) != (l->kinds[p] == Part::Outer)) std::reverse(run.begin(), run.end());
                    g.run(run, true);
                }
            }
            if (!points.empty()) {
                varint(g.out, 1 | points.size() << 3);
                for (const auto& [px, py] : points) g.step(px, py);
            }
            if (g.out.empty()) continue;
            Bytes tags, feature;
            for (size_t i = 0; i < l->cols.size(); ++i) {
                const Cell c = l->cols[i].at(f);
                if (c.kind == Cell::Null) continue;
                if (key[i] < 0) {
                    key[i] = static_cast<int64_t>(keys++);
                    field(keyBytes, 26, l->cols[i].name);
                }
                Bytes v;
                if (c.kind == Cell::Number) {
                    if (c.num == std::floor(c.num) && std::fabs(c.num) < 9e15) {
                        const auto w = static_cast<int64_t>(c.num);
                        varint(v, 48);
                        varint(v, (static_cast<uint64_t>(w) << 1) ^ static_cast<uint64_t>(w >> 63));
                    } else {
                        varint(v, 25);
                        const auto bits = std::bit_cast<uint64_t>(c.num);
                        for (int k = 0; k < 64; k += 8) v.push_back(static_cast<uint8_t>(bits >> k));
                    }
                } else if (c.kind == Cell::Bool) varint(v, 56), varint(v, c.num != 0);
                else field(v, 10, c.text);
                const auto [it, added] = values.try_emplace(std::string(v.begin(), v.end()), values.size());
                if (added) field(valueBytes, 34, View(v));
                varint(tags, static_cast<uint64_t>(key[i]));
                varint(tags, it->second);
            }
            if (!tags.empty()) field(feature, 18, View(tags));
            varint(feature, 24);
            varint(feature, type);
            field(feature, 34, View(g.out));
            field(features, 18, View(feature));
        }
        if (features.empty()) continue;
        Bytes layer;
        varint(layer, 120);  // version 2
        varint(layer, 2);
        field(layer, 10, l->name.empty() ? std::string("layer") : l->name);
        layer.insert(layer.end(), features.begin(), features.end());
        layer.insert(layer.end(), keyBytes.begin(), keyBytes.end());
        layer.insert(layer.end(), valueBytes.begin(), valueBytes.end());
        varint(layer, 40);
        varint(layer, static_cast<uint64_t>(extent));
        field(tile, 26, View(layer));
    }
    return tile;
}

// ---- PMTiles -------------------------------------------------------------------------

PmHeader readPmHeader(View b) {
    if (b.size() < 127 || std::memcmp(b.data(), "PMTiles", 7) != 0) fail("it is not a PMTiles archive");
    if (b[7] != 3) fail("the PMTiles archive is of version " + std::to_string(b[7]) + "; 3 is read");
    const auto u64 = [&](size_t at) { return Pb{b, at}.fixed<uint64_t>(); };
    const auto degrees = [&](size_t at) { return Pb{b, at}.fixed<int32_t>() / 1e7; };
    PmHeader h;
    h.rootAt = u64(8), h.rootBytes = u64(16), h.metaAt = u64(24), h.metaBytes = u64(32);
    h.leafAt = u64(40), h.leafBytes = u64(48), h.dataAt = u64(56), h.dataBytes = u64(64);
    h.inner = b[97], h.tiles = b[98], h.type = b[99], h.minZoom = b[100], h.maxZoom = b[101], h.centerZoom = b[118];
    for (size_t i = 0; i < 4; ++i) h.box[i] = degrees(102 + i * 4);
    h.center[0] = degrees(119), h.center[1] = degrees(123);
    return h;
}

std::vector<PmEntry> readPmDirectory(View plain) {
    Pb p{plain};
    const uint64_t n = p.varint();
    if (n > plain.size()) fail("the PMTiles directory is damaged");
    std::vector<PmEntry> out(static_cast<size_t>(n));
    uint64_t id = 0;
    for (PmEntry& e : out) e.id = id += p.varint();
    for (PmEntry& e : out) e.run = static_cast<uint32_t>(p.varint());
    for (PmEntry& e : out) e.bytes = static_cast<uint32_t>(p.varint());
    for (size_t i = 0; i < out.size(); ++i) {
        const uint64_t v = p.varint();
        out[i].at = v ? v - 1 : i ? out[i - 1].at + out[i - 1].bytes : 0;
    }
    return out;
}

uint64_t pmTileId(int z, uint32_t x, uint32_t y) {
    uint64_t before = 0;
    for (int i = 0; i < z; ++i) before = before * 4 + 1;
    return before + hilbert(static_cast<uint32_t>(z), x, y);
}

const PmEntry* findPmEntry(const std::vector<PmEntry>& dir, uint64_t id) {
    auto it = std::upper_bound(dir.begin(), dir.end(), id, [](uint64_t v, const PmEntry& e) { return v < e.id; });
    if (it == dir.begin()) return nullptr;
    --it;
    return it->run == 0 || id - it->id < it->run ? &*it : nullptr;
}

}  // namespace bro::geo
