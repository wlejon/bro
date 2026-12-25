// Layers cut into vector tiles for every zoom, and the PMTiles archive they go in.

#include "geo/box_clip.h"
#include "geo/globe.h"
#include "geo/topology.h"
#include "office/archive.h"
#include "util/parallel.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace bro::geo {

namespace {

void varint(Bytes& o, uint64_t v) {
    for (; v >= 0x80; v >>= 7) o.push_back(static_cast<uint8_t>(v | 0x80));
    o.push_back(static_cast<uint8_t>(v));
}
void fixed(Bytes& o, uint64_t v, int n) {
    for (int i = 0; i < n; ++i) o.push_back(static_cast<uint8_t>(v >> 8 * i));
}

Bytes zipped(const Bytes& b) { return office::gzipBytes(b.data(), b.size(), 6); }

Bytes directoryOf(std::span<const PmEntry> e) {
    Bytes o;
    varint(o, e.size());
    uint64_t last = 0;
    for (const PmEntry& x : e) varint(o, x.id - last), last = x.id;
    for (const PmEntry& x : e) varint(o, x.run);
    for (const PmEntry& x : e) varint(o, x.bytes);
    for (size_t i = 0; i < e.size(); ++i) varint(o, i && e[i].at == e[i - 1].at + e[i - 1].bytes ? 0 : e[i].at + 1);
    return zipped(o);
}

Pt mercator(Pt p) { return {(p.x + 180) / 360, 0.5 - std::atanh(std::sin(std::clamp(p.y, -89.9, 89.9) * kRad)) / (2 * kPi)}; }
double latitudeOf(double y) { return std::atan(std::sinh(kPi * (1 - 2 * y))) * kDeg; }

// A layer's features within a box, cut to it.
Layer cutTo(const Layer& l, const Box& b) {
    Layer out = l.shell();
    std::vector<Pt> ring;
    for (size_t f = 0; f < l.size(); ++f) {
        const Box x = l.box(f);
        if (x.empty() || !x.meets(b)) continue;
        if (x.x0 >= b.x0 && x.x1 <= b.x1 && x.y0 >= b.y0 && x.y1 <= b.y1) {
            out.copyFeature(l, f);
            continue;
        }
        bool outline = false;
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
            const auto part = l.part(p);
            if (l.kinds[p] == Part::Points) {
                for (const Pt& q : part)
                    if (b.holds(q)) out.point(q);
                out.closePart(Part::Points);
            } else if (l.kinds[p] == Part::Line) clipLine(part, b, [&](const std::vector<Pt>& r) { out.add(Part::Line, r); });
            else {
                if (l.kinds[p] == Part::Hole && !outline) continue;
                ring.assign(part.begin(), part.end());
                clipRing(ring, b);
                out.points(ring);
                const bool kept = out.closePart(l.kinds[p]);
                if (l.kinds[p] == Part::Outer) outline = kept;
            }
        }
        if (out.kinds.size() == out.featAt.back()) continue;
        out.copyCells(l, f);
        out.closeFeature();
    }
    return out;
}

struct Cut {
    uint32_t x = 0, y = 0;
    std::vector<Layer> layers;
};

}  // namespace

Bytes packPmTiles(std::vector<TileBytes> tiles, PmHeader h, const std::string& metadata) {
    std::sort(tiles.begin(), tiles.end(), [](const TileBytes& a, const TileBytes& b) { return a.id < b.id; });
    // Equal tiles, such as those of open sea, are kept once.
    std::vector<PmEntry> entries;
    Bytes data;
    std::unordered_multimap<uint64_t, std::pair<uint64_t, uint32_t>> seen;
    uint64_t contents = 0;
    for (const TileBytes& t : tiles) {
        uint64_t hash = 0xCBF29CE484222325ull;
        for (const uint8_t b : t.bytes) hash = (hash ^ b) * 0x100000001B3ull;
        uint64_t at = ~0ull;
        const auto size = static_cast<uint32_t>(t.bytes.size());
        const auto [from, to] = seen.equal_range(hash);
        for (auto it = from; it != to; ++it)
            if (it->second.second == size && std::memcmp(data.data() + it->second.first, t.bytes.data(), size) == 0) at = it->second.first;
        if (at == ~0ull) {
            at = data.size();
            data.insert(data.end(), t.bytes.begin(), t.bytes.end());
            seen.emplace(hash, std::pair{at, size});
            ++contents;
        }
        if (!entries.empty() && entries.back().at == at && entries.back().bytes == size && entries.back().id + entries.back().run == t.id) ++entries.back().run;
        else entries.push_back({t.id, at, size, 1});
    }
    // The header and the root are to be within the first 16 KB.
    Bytes root = directoryOf(entries), leaves;
    if (root.size() > 16384 - 127) {
        for (size_t fan = 4096;; fan *= 2) {
            leaves.clear();
            std::vector<PmEntry> top;
            for (size_t i = 0; i < entries.size(); i += fan) {
                const Bytes leaf = directoryOf(std::span<const PmEntry>(entries).subspan(i, std::min(fan, entries.size() - i)));
                top.push_back({entries[i].id, leaves.size(), static_cast<uint32_t>(leaf.size()), 0});
                leaves.insert(leaves.end(), leaf.begin(), leaf.end());
            }
            root = directoryOf(top);
            if (root.size() <= 16384 - 127) break;
        }
    }
    const Bytes meta = zipped(Bytes(metadata.begin(), metadata.end()));
    Bytes out{'P', 'M', 'T', 'i', 'l', 'e', 's', 3};
    const uint64_t rootAt = 127, metaAt = rootAt + root.size(), leafAt = metaAt + meta.size(), dataAt = leafAt + leaves.size();
    for (const uint64_t v : {rootAt, uint64_t{root.size()}, metaAt, uint64_t{meta.size()}, leafAt, uint64_t{leaves.size()}, dataAt, uint64_t{data.size()},
                             uint64_t{tiles.size()}, uint64_t{entries.size()}, contents})
        fixed(out, v, 8);
    for (const uint8_t v : {uint8_t{1}, uint8_t{2}, h.tiles, h.type, h.minZoom, h.maxZoom}) out.push_back(v);
    const auto degrees = [&](double v) { fixed(out, static_cast<uint32_t>(static_cast<int32_t>(std::lround(std::clamp(v, -180.0, 180.0) * 1e7))), 4); };
    for (const double v : h.box) degrees(v);
    out.push_back(h.centerZoom);
    for (const double v : h.center) degrees(v);
    for (const Bytes* b : std::initializer_list<const Bytes*>{&root, &meta, &leaves, &data}) out.insert(out.end(), b->begin(), b->end());
    return out;
}

Bytes writePmTiles(std::span<const Layer* const> layers, const TilesetOptions& o, const std::function<void(double)>& told) {
    if (o.minZoom < 0 || o.maxZoom > 22 || o.minZoom > o.maxZoom) fail("the zooms of a tileset are from 0 to 22");
    if (layers.empty()) fail("a tileset needs a layer");
    Box all;
    for (const Layer* l : layers) {
        if (!l->geographic()) fail("a tileset is made of layers in longitude and latitude (bro.geo.transform(layer, 4326))");
        all.add(l->box());
    }
    if (all.empty()) fail("the layers have no geometry");
    std::vector<TileBytes> tiles;
    std::mutex lock;
    std::string wrong;
    double done = 0;
    const double work = std::ldexp(1.0, 2 * (o.maxZoom - o.minZoom + 1)) - 1;
    for (int z = o.minZoom; z <= o.maxZoom; ++z) {
        const double n = std::ldexp(1.0, z);
        // Simplified once for the zoom, so that neighbouring tiles agree. The
        // deepest zoom, which is shown enlarged, keeps every vertex.
        const double metres = z == o.maxZoom ? 0 : o.detail * 2 * kPi * 6378137 / n / o.extent;
        std::vector<Cut> cuts(1);
        for (const Layer* l : layers) cuts[0].layers.push_back(metres > 0 ? simplify(*l, {metres, -1}) : *l);
        const auto within = [&](int zoom, uint32_t x, uint32_t y) {
            const double m = std::ldexp(1.0, zoom), pad = o.margin / n;
            return Box{(x / m - pad) * 360 - 180, latitudeOf((y + 1) / m + pad), ((x + 1) / m + pad) * 360 - 180, latitudeOf(y / m - pad)};
        };
        // Down a level at a time, so that a tile looks at what its parent has.
        for (int level = 1; level <= z; ++level) {
            std::vector<Cut> next(cuts.size() * 4);
            util::parallelFor(next.size(), 1, [&](size_t i) {
                const Cut& from = cuts[i / 4];
                Cut& to = next[i];
                to.x = from.x * 2 + (i & 1), to.y = from.y * 2 + (i >> 1 & 1);
                const Box b = within(level, to.x, to.y);
                bool any = false;
                for (const Layer& l : from.layers) {
                    to.layers.push_back(cutTo(l, b));
                    any = any || to.layers.back().size() > 0;
                }
                if (!any) to.layers.clear();
            });
            std::erase_if(next, [](const Cut& c) { return c.layers.empty(); });
            cuts = std::move(next);
        }
        util::parallelFor(cuts.size(), 1, [&](size_t i) {
            try {
                Cut& c = cuts[i];
                std::vector<const Layer*> list;
                for (Layer& l : c.layers) {
                    if (l.size() > o.most) {
                        std::vector<uint32_t> first(o.most);
                        for (uint32_t k = 0; k < o.most; ++k) first[k] = k;
                        l = l.select(first);
                    }
                    list.push_back(&l);
                }
                const Bytes b = writeTile(list, z, c.x, c.y, o.extent, o.margin);
                if (b.empty()) return;
                TileBytes t{pmTileId(z, c.x, c.y), zipped(b)};
                const std::lock_guard hold(lock);
                tiles.push_back(std::move(t));
            } catch (const std::exception& e) {
                const std::lock_guard hold(lock);
                wrong = e.what();
            }
        });
        if (!wrong.empty()) fail(wrong);
        done += std::ldexp(3.0, 2 * (z - o.minZoom));
        if (told) told(std::min(1.0, done / work));
    }
    std::string meta = "{\"name\":";
    putJson(meta, Cell::string(o.name));
    meta += ",\"format\":\"pbf\",\"vector_layers\":[";
    for (size_t i = 0; i < layers.size(); ++i) {
        if (i) meta += ',';
        meta += "{\"id\":";
        putJson(meta, Cell::string(layers[i]->name.empty() ? "layer" : layers[i]->name));
        meta += ",\"minzoom\":" + std::to_string(o.minZoom) + ",\"maxzoom\":" + std::to_string(o.maxZoom) + ",\"fields\":{";
        bool first = true;
        for (const Column& c : layers[i]->cols) {
            const Cell::Kind k = c.common();
            if (!first) meta += ',';
            first = false;
            putJson(meta, Cell::string(c.name));
            meta += k == Cell::Number ? ":\"Number\"" : k == Cell::Bool ? ":\"Boolean\"" : ":\"String\"";
        }
        meta += "}}";
    }
    meta += ']';
    if (!o.metadata.empty()) (meta += ',') += o.metadata;
    meta += '}';
    PmHeader h;
    h.tiles = 2, h.type = 1;
    h.minZoom = static_cast<uint8_t>(o.minZoom), h.maxZoom = static_cast<uint8_t>(o.maxZoom);
    h.box[0] = all.x0, h.box[1] = std::max(all.y0, -85.0511287), h.box[2] = all.x1, h.box[3] = std::min(all.y1, 85.0511287);
    const Pt a = mercator({h.box[0], h.box[3]}), b = mercator({h.box[2], h.box[1]});
    h.center[0] = (h.box[0] + h.box[2]) / 2, h.center[1] = latitudeOf((a.y + b.y) / 2);
    const double across = std::max({b.x - a.x, b.y - a.y, 1e-7});
    h.centerZoom = static_cast<uint8_t>(std::clamp(std::floor(-std::log2(across)) + 1, static_cast<double>(o.minZoom), static_cast<double>(o.maxZoom)));
    return packPmTiles(std::move(tiles), h, meta);
}

}  // namespace bro::geo
