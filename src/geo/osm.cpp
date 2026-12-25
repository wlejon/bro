#include "geo/osm.h"

#include "office/xml.h"
#include "util/parallel.h"

#include <miniz.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_set>

namespace bro::geo {

namespace {

// Protocol Buffers, as much of them as is needed.
class Fields {
public:
    explicit Fields(std::span<const uint8_t> b) : p_(b.data()), end_(b.data() + b.size()) {}
    bool more() const { return p_ < end_; }
    uint64_t varint() {
        uint64_t v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (p_ >= end_) broken();
            const uint8_t b = *p_++;
            v |= uint64_t{b & 0x7Fu} << shift;
            if (b < 0x80) return v;
        }
        broken();
    }
    int64_t zigzag() {
        const uint64_t v = varint();
        return static_cast<int64_t>(v >> 1) ^ -static_cast<int64_t>(v & 1);
    }
    std::span<const uint8_t> bytes() {
        const uint64_t n = varint();
        if (n > static_cast<uint64_t>(end_ - p_)) broken();
        p_ += n;
        return {p_ - n, static_cast<size_t>(n)};
    }
    void skip(uint64_t wire) {
        if (wire == 0) varint();
        else if (wire == 2) bytes();
        else if (wire == 1 || wire == 5) {
            const ptrdiff_t n = wire == 1 ? 8 : 4;
            if (end_ - p_ < n) broken();
            p_ += n;
        } else broken();
    }

private:
    [[noreturn]] static void broken() { fail("the OpenStreetMap file is damaged"); }
    const uint8_t *p_, *end_;
};

template <class F>
void packed(std::span<const uint8_t> b, F&& f) {
    for (Fields p(b); p.more();) f(p);
}

std::vector<uint8_t> unpackBlob(std::span<const uint8_t> blob) {
    std::span<const uint8_t> raw, zlib;
    uint64_t size = 0;
    for (Fields f(blob); f.more();) {
        const uint64_t tag = f.varint();
        if (tag == 10) raw = f.bytes();
        else if (tag == 16) size = f.varint();
        else if (tag == 26) zlib = f.bytes();
        else if (tag == 34 || tag == 50 || tag == 58) fail("the OpenStreetMap file is compressed with lzma, lz4 or zstd; only zlib is read");
        else f.skip(tag & 7);
    }
    if (!raw.empty()) return {raw.begin(), raw.end()};
    if (size > 64u << 20) fail("the OpenStreetMap file has a block that is too large");
    std::vector<uint8_t> out(static_cast<size_t>(size));
    if (size && tinfl_decompress_mem_to_mem(out.data(), out.size(), zlib.data(), zlib.size(), TINFL_FLAG_PARSE_ZLIB_HEADER) != out.size())
        fail("the OpenStreetMap file is damaged");
    return out;
}

// Keys and values in two lists beside each other.
void tagPairs(std::vector<uint32_t>& tags, std::span<const uint8_t> keys, std::span<const uint8_t> values) {
    Fields k(keys), v(values);
    while (k.more() && v.more()) {
        tags.push_back(static_cast<uint32_t>(k.varint()));
        tags.push_back(static_cast<uint32_t>(v.varint()));
    }
}

void parseGroup(OsmBlock& o, std::span<const uint8_t> group, unsigned kinds, int64_t grain, int64_t lat0, int64_t lon0) {
    const auto place = [&](int64_t lat, int64_t lon) {
        return Pt{static_cast<double>(lon0 + grain * lon) * 1e-9, static_cast<double>(lat0 + grain * lat) * 1e-9};
    };
    for (Fields g(group); g.more();) {
        const uint64_t tag = g.varint();
        const bool take = (tag == 10 || tag == 18) ? kinds & kOsmNodes : tag == 26 ? kinds & kOsmWays : tag == 34 ? kinds & kOsmRelations : false;
        if (!take) {
            g.skip(tag & 7);
            continue;
        }
        Fields f(g.bytes());
        std::span<const uint8_t> keys, values, a, b, c;
        int64_t id = 0, lat = 0, lon = 0;
        if (tag == 18) {
            while (f.more()) {
                const uint64_t t = f.varint();
                if (t == 10) a = f.bytes();
                else if (t == 66) b = f.bytes();
                else if (t == 74) c = f.bytes();
                else if (t == 82) keys = f.bytes();
                else f.skip(t & 7);
            }
            Fields ids(a), lats(b), lons(c), tags(keys);
            while (ids.more()) {
                o.nodeIds.push_back(id += ids.zigzag());
                lat += lats.zigzag(), lon += lons.zigzag();
                o.nodes.push_back(place(lat, lon));
                while (tags.more()) {
                    const uint64_t k = tags.varint();
                    if (!k) break;
                    o.nodeTags.push_back(static_cast<uint32_t>(k));
                    o.nodeTags.push_back(static_cast<uint32_t>(tags.varint()));
                }
                o.nodeTagAt.push_back(static_cast<uint32_t>(o.nodeTags.size()));
            }
            continue;
        }
        while (f.more()) {
            const uint64_t t = f.varint();
            if (t == 8) id = tag == 10 ? f.zigzag() : static_cast<int64_t>(f.varint());
            else if (t == 18) keys = f.bytes();
            else if (t == 26) values = f.bytes();
            else if (t == 64 && tag == 10) lat = f.zigzag();
            else if (t == 72 && tag == 10) lon = f.zigzag();
            else if (t == 66) a = f.bytes();
            else if (t == 74) b = f.bytes();
            else if (t == 82) c = f.bytes();
            else f.skip(t & 7);
        }
        if (tag == 10) {
            o.nodeIds.push_back(id);
            o.nodes.push_back(place(lat, lon));
            tagPairs(o.nodeTags, keys, values);
            o.nodeTagAt.push_back(static_cast<uint32_t>(o.nodeTags.size()));
        } else if (tag == 26) {
            o.wayIds.push_back(id);
            int64_t ref = 0;
            packed(a, [&](Fields& p) { o.refs.push_back(ref += p.zigzag()); });
            o.refAt.push_back(static_cast<uint32_t>(o.refs.size()));
            tagPairs(o.wayTags, keys, values);
            o.wayTagAt.push_back(static_cast<uint32_t>(o.wayTags.size()));
        } else {
            o.relationIds.push_back(id);
            Fields roles(a), ids(b), types(c);
            int64_t member = 0;
            while (ids.more()) {
                member += ids.zigzag();
                const auto role = static_cast<uint32_t>(roles.varint());
                o.members.push_back({member, role, static_cast<uint8_t>(types.varint())});
            }
            o.memberAt.push_back(static_cast<uint32_t>(o.members.size()));
            tagPairs(o.relationTags, keys, values);
            o.relationTagAt.push_back(static_cast<uint32_t>(o.relationTags.size()));
        }
    }
}

void parseBlock(OsmBlock& o, std::span<const uint8_t> bytes, unsigned kinds) {
    std::vector<std::span<const uint8_t>> groups;
    int64_t grain = 100, lat0 = 0, lon0 = 0;
    for (Fields f(bytes); f.more();) {
        const uint64_t tag = f.varint();
        if (tag == 10) {
            for (Fields s(f.bytes()); s.more();) {
                if (s.varint() != 10) fail("the OpenStreetMap file is damaged");
                const auto t = s.bytes();
                o.strings.emplace_back(reinterpret_cast<const char*>(t.data()), t.size());
            }
        } else if (tag == 18) groups.push_back(f.bytes());
        else if (tag == 136) grain = static_cast<int64_t>(f.varint());
        else if (tag == 152) lat0 = static_cast<int64_t>(f.varint());
        else if (tag == 160) lon0 = static_cast<int64_t>(f.varint());
        else f.skip(tag & 7);
    }
    for (const auto& g : groups) parseGroup(o, g, kinds, grain, lat0, lon0);
    // Every number of a string is checked here, once.
    const auto n = static_cast<uint32_t>(o.strings.size());
    for (const auto* tags : {&o.nodeTags, &o.wayTags, &o.relationTags})
        for (const uint32_t t : *tags)
            if (t >= n) fail("the OpenStreetMap file is damaged");
    for (const auto& m : o.members)
        if (m.role >= n) fail("the OpenStreetMap file is damaged");
}

std::unique_ptr<OsmBlock> parseXml(std::string_view text) {
    auto o = std::make_unique<OsmBlock>();
    std::unordered_map<std::string, uint32_t> ids;
    const auto string = [&](std::string s) {
        const auto [it, added] = ids.try_emplace(std::move(s), static_cast<uint32_t>(o->strings.size()));
        if (added) o->strings.push_back(it->first);
        return it->second;
    };
    office::XmlReader x(text);
    using Event = office::XmlReader::Event;
    const auto whole = [&](const char* name) { return static_cast<int64_t>(std::strtoll(std::string(x.attr(name)).c_str(), nullptr, 10)); };
    const auto real = [&](const char* name) { return std::strtod(std::string(x.attr(name)).c_str(), nullptr); };
    int in = -1;
    std::vector<uint32_t>* lists[3] = {&o->nodeTags, &o->wayTags, &o->relationTags};
    while (true) {
        const Event e = x.next();
        if (e == Event::Error) fail("the OpenStreetMap file is not well-formed XML: " + x.error());
        if (e == Event::Eof) return o;
        const auto n = x.local();
        const int kind = n == "node" ? 0 : n == "way" ? 1 : n == "relation" ? 2 : -1;
        if (e == Event::Start) {
            if (kind >= 0) {
                in = kind;
                (kind == 0 ? o->nodeIds : kind == 1 ? o->wayIds : o->relationIds).push_back(whole("id"));
                if (kind == 0) o->nodes.push_back({real("lon"), real("lat")});
            } else if (in >= 0 && n == "tag") {
                lists[in]->push_back(string(office::xmlDecode(x.attr("k"), true)));
                lists[in]->push_back(string(office::xmlDecode(x.attr("v"), true)));
            } else if (in == 1 && n == "nd") o->refs.push_back(whole("ref"));
            else if (in == 2 && n == "member") {
                const auto t = x.attr("type");
                o->members.push_back({whole("ref"), string(office::xmlDecode(x.attr("role"), true)), static_cast<uint8_t>(t == "way" ? 1 : t == "node" ? 0 : 2)});
            }
        } else if (e == Event::End && kind >= 0) {
            if (kind == 0) o->nodeTagAt.push_back(static_cast<uint32_t>(o->nodeTags.size()));
            else if (kind == 1) {
                o->refAt.push_back(static_cast<uint32_t>(o->refs.size()));
                o->wayTagAt.push_back(static_cast<uint32_t>(o->wayTags.size()));
            } else {
                o->memberAt.push_back(static_cast<uint32_t>(o->members.size()));
                o->relationTagAt.push_back(static_cast<uint32_t>(o->relationTags.size()));
            }
            in = -1;
        }
    }
}

}  // namespace

const std::string* OsmBlock::tag(const std::vector<uint32_t>& at, const std::vector<uint32_t>& tags, size_t i, std::string_view key) const {
    for (uint32_t k = at[i]; k + 1 < at[i + 1]; k += 2)
        if (strings[tags[k]] == key) return &strings[tags[k + 1]];
    return nullptr;
}

OsmFile::OsmFile(std::unique_ptr<office::ByteSource> source) : source_(std::move(source)) {
    const uint64_t size = source_->size();
    uint8_t head[4] = {};
    if (size < 8 || !source_->read(0, head, 4)) fail("the file is empty");
    if (head[0] == '<' || head[0] == 0xEF || head[0] == 0xFF || head[0] == 0xFE || head[0] == 0x1F) {
        if (size > 2ull << 30) fail("an .osm file of this size is better read as .osm.pbf");
        std::vector<uint8_t> all(static_cast<size_t>(size));
        if (!source_->read(0, all.data(), all.size())) fail("the file could not be read");
        if (head[0] == 0x1F) {
            std::vector<uint8_t> out;
            std::string err;
            if (!office::gunzipBytes(all.data(), all.size(), 8ull << 30, out, err)) fail(err);
            all = std::move(out);
        }
        whole_ = parseXml(office::xmlText(std::move(all)));
        return;
    }
    for (uint64_t at = 0; at + 4 <= size;) {
        if (!source_->read(at, head, 4)) fail("the file could not be read");
        const uint32_t n = uint32_t{head[0]} << 24 | uint32_t{head[1]} << 16 | uint32_t{head[2]} << 8 | head[3];
        std::vector<uint8_t> h(n <= 65536 ? n : 0);
        if (h.empty() || at + 4 + n > size || !source_->read(at + 4, h.data(), n)) fail("the file is no OpenStreetMap file");
        std::string type;
        uint64_t bytes = 0;
        for (Fields f(h); f.more();) {
            const uint64_t tag = f.varint();
            if (tag == 10) {
                const auto t = f.bytes();
                type.assign(reinterpret_cast<const char*>(t.data()), t.size());
            } else if (tag == 24) bytes = f.varint();
            else f.skip(tag & 7);
        }
        at += 4 + n;
        if (bytes > 64u << 20 || at + bytes > size) fail("the OpenStreetMap file ends too soon");
        if (at == 4 + n && type != "OSMHeader") fail("the file is no OpenStreetMap file");
        if (type == "OSMData") blobs_.push_back({at, static_cast<uint32_t>(bytes)});
        at += bytes;
    }
}

void OsmFile::read(unsigned kinds, const std::function<void(OsmBlock&)>& early, const std::function<void(OsmBlock&)>& each) const {
    if (whole_) {
        if (early) early(*whole_);
        if (each) each(*whole_);
        return;
    }
    constexpr size_t kAtOnce = 64;
    for (size_t from = 0; from < blobs_.size(); from += kAtOnce) {
        const size_t n = std::min(kAtOnce, blobs_.size() - from);
        std::vector<std::vector<uint8_t>> packedBlobs(n);
        for (size_t i = 0; i < n; ++i) {
            const Blob& b = blobs_[from + i];
            packedBlobs[i].resize(b.bytes);
            if (b.bytes && !source_->read(b.at, packedBlobs[i].data(), b.bytes)) fail("the file could not be read");
        }
        std::vector<OsmBlock> blocks(n);
        // An error on a helper thread is thrown again on this one.
        std::mutex lock;
        std::string wrong;
        util::parallelFor(n, 1, [&](size_t i) {
            try {
                parseBlock(blocks[i], unpackBlob(packedBlobs[i]), kinds);
                packedBlobs[i] = {};
                if (early) early(blocks[i]);
            } catch (const std::exception& e) {
                const std::lock_guard hold(lock);
                wrong = e.what();
            }
        });
        if (!wrong.empty()) fail(wrong);
        if (each)
            for (OsmBlock& b : blocks) each(b);
    }
}

void OsmPlaces::fill(const OsmFile& file) {
    std::sort(ids_.begin(), ids_.end());
    ids_.erase(std::unique(ids_.begin(), ids_.end()), ids_.end());
    ids_.shrink_to_fit();
    if (ids_.size() > 0xFFFFFFF0u) fail("the OpenStreetMap file has too many nodes in use");
    at_.assign(ids_.size(), {kNaN, kNaN});
    file.read(kOsmNodes, [&](OsmBlock& b) {
        // Ids mostly rise, so the next is looked for from the last one on.
        size_t from = 0;
        int64_t last = std::numeric_limits<int64_t>::min();
        for (size_t i = 0; i < b.nodeIds.size(); ++i) {
            const int64_t id = b.nodeIds[i];
            if (id < last) from = 0;
            last = id;
            const auto it = std::lower_bound(ids_.begin() + static_cast<ptrdiff_t>(from), ids_.end(), id);
            from = static_cast<size_t>(it - ids_.begin());
            if (it != ids_.end() && *it == id) at_[from] = b.nodes[i];
        }
    }, nullptr);
}

uint32_t OsmPlaces::index(int64_t id) const {
    const auto it = std::lower_bound(ids_.begin(), ids_.end(), id);
    return it != ids_.end() && *it == id ? static_cast<uint32_t>(it - ids_.begin()) : ~0u;
}
Pt OsmPlaces::at(int64_t id) const {
    const uint32_t i = index(id);
    return i == ~0u ? Pt{kNaN, kNaN} : at_[i];
}

// ---- features -------------------------------------------------------------------------------

namespace {

bool isArea(const OsmBlock& b, size_t way) {
    if (const std::string* a = b.tag(b.wayTagAt, b.wayTags, way, "area")) return *a != "no";
    static const std::unordered_set<std::string_view> kAreas{"building", "building:part", "landuse", "leisure", "amenity", "shop", "tourism", "historic", "place",
                                                             "office", "military", "boundary", "public_transport", "craft"};
    static const std::unordered_set<std::string_view> kLines{"coastline", "cliff", "ridge", "arete", "tree_row", "valley"};
    for (uint32_t k = b.wayTagAt[way]; k + 1 < b.wayTagAt[way + 1]; k += 2) {
        const std::string &key = b.strings[b.wayTags[k]], &value = b.strings[b.wayTags[k + 1]];
        if (value == "no") continue;
        if (kAreas.contains(key)) return true;
        if (key == "natural" && !kLines.contains(value)) return true;
        if (key == "waterway" && (value == "riverbank" || value == "dock" || value == "boatyard" || value == "dam")) return true;
        if (key == "aeroway" && value != "runway" && value != "taxiway") return true;
        if (key == "man_made" && value != "pipeline" && value != "embankment" && value != "cutline" && value != "breakwater" && value != "groyne") return true;
    }
    return false;
}

struct Thing {
    std::string id;
    std::vector<std::pair<std::string, std::string>> tags;
    std::vector<int64_t> refs;                    // of a way
    std::vector<std::pair<int64_t, bool>> ways;   // of a multipolygon, and whether it is inner
    Pt at;
    uint8_t kind = 0;                             // 0 node, 1 line, 2 area, 3 multipolygon
};

// Ways end to end as rings of node ids. What does not close is left out.
std::vector<std::vector<int64_t>> closeRings(std::vector<const std::vector<int64_t>*> ways) {
    std::vector<std::vector<int64_t>> rings;
    std::unordered_multimap<int64_t, size_t> ends;
    std::vector<uint8_t> used(ways.size());
    for (size_t i = 0; i < ways.size(); ++i) {
        if (ways[i]->size() < 2) {
            used[i] = 1;
            continue;
        }
        ends.emplace(ways[i]->front(), i);
        ends.emplace(ways[i]->back(), i);
    }
    for (size_t i = 0; i < ways.size(); ++i) {
        if (used[i]) continue;
        used[i] = 1;
        std::vector<int64_t> ring = *ways[i];
        while (ring.front() != ring.back()) {
            const auto [from, to] = ends.equal_range(ring.back());
            const auto next = std::find_if(from, to, [&](const auto& e) { return !used[e.second]; });
            if (next == to) break;
            const size_t k = next->second;
            used[k] = 1;
            const auto& w = *ways[k];
            if (w.front() == ring.back()) ring.insert(ring.end(), w.begin() + 1, w.end());
            else ring.insert(ring.end(), w.rbegin() + 1, w.rend());
        }
        if (ring.size() > 3 && ring.front() == ring.back()) rings.push_back(std::move(ring));
    }
    return rings;
}

}  // namespace

Layer readOsm(const OsmFile& file, const OsmQuery& q) {
    const auto wanted = [&](const OsmBlock& b, const std::vector<uint32_t>& at, const std::vector<uint32_t>& tags, size_t i) {
        if (at[i] == at[i + 1]) return false;
        if (q.any.empty()) return true;
        for (const auto& r : q.any)
            if (const std::string* v = b.tag(at, tags, i, r.key); v && (r.values.empty() ? *v != "no" : std::find(r.values.begin(), r.values.end(), *v) != r.values.end())) return true;
        return false;
    };
    const auto keep = [&](Thing& t, const OsmBlock& b, const std::vector<uint32_t>& at, const std::vector<uint32_t>& tags, size_t i) {
        for (uint32_t k = at[i]; k + 1 < at[i + 1]; k += 2) {
            const std::string& key = b.strings[tags[k]];
            if (q.tags.empty() || std::find(q.tags.begin(), q.tags.end(), key) != q.tags.end()) t.tags.emplace_back(key, b.strings[tags[k + 1]]);
        }
    };
    std::vector<Thing> things;
    std::unordered_map<int64_t, std::vector<int64_t>> memberWays;
    if (q.areas)
        file.read(kOsmRelations, nullptr, [&](OsmBlock& b) {
            for (size_t i = 0; i < b.relationIds.size(); ++i) {
                const std::string* type = b.tag(b.relationTagAt, b.relationTags, i, "type");
                if (!type || (*type != "multipolygon" && *type != "boundary") || !wanted(b, b.relationTagAt, b.relationTags, i)) continue;
                Thing t;
                t.id = "r" + std::to_string(b.relationIds[i]);
                t.kind = 3;
                for (uint32_t k = b.memberAt[i]; k < b.memberAt[i + 1]; ++k)
                    if (b.members[k].type == 1) {
                        t.ways.emplace_back(b.members[k].id, b.strings[b.members[k].role] == "inner");
                        memberWays[b.members[k].id];
                    }
                keep(t, b, b.relationTagAt, b.relationTags, i);
                things.push_back(std::move(t));
            }
        });
    OsmPlaces places;
    if (q.lines || q.areas)
        file.read(kOsmWays, nullptr, [&](OsmBlock& b) {
            for (size_t i = 0; i < b.wayIds.size(); ++i) {
                const std::span<const int64_t> refs(b.refs.data() + b.refAt[i], b.refAt[i + 1] - b.refAt[i]);
                if (const auto it = memberWays.find(b.wayIds[i]); it != memberWays.end()) {
                    it->second.assign(refs.begin(), refs.end());
                    places.want(refs);
                }
                if (refs.size() < 2 || !wanted(b, b.wayTagAt, b.wayTags, i)) continue;
                const bool area = refs.size() > 3 && refs.front() == refs.back() && isArea(b, i);
                if (!(area ? q.areas : q.lines)) continue;
                Thing t;
                t.id = "w" + std::to_string(b.wayIds[i]);
                t.kind = area ? 2 : 1;
                t.refs.assign(refs.begin(), refs.end());
                keep(t, b, b.wayTagAt, b.wayTags, i);
                places.want(refs);
                things.push_back(std::move(t));
            }
        });
    std::vector<Thing> points;
    if (q.points)
        file.read(kOsmNodes, nullptr, [&](OsmBlock& b) {
            for (size_t i = 0; i < b.nodeIds.size(); ++i) {
                if (b.nodeTagAt[i] == b.nodeTagAt[i + 1] || (!q.box.empty() && !q.box.holds(b.nodes[i])) || !wanted(b, b.nodeTagAt, b.nodeTags, i)) continue;
                Thing t;
                t.id = "n" + std::to_string(b.nodeIds[i]);
                t.at = b.nodes[i];
                keep(t, b, b.nodeTagAt, b.nodeTags, i);
                points.push_back(std::move(t));
            }
        });
    places.fill(file);

    Layer out;
    out.name = "osm";
    const auto way = [&](const std::vector<int64_t>& refs) {
        std::vector<Pt> p;
        for (const int64_t r : refs)
            if (const Pt at = places.at(r); !std::isnan(at.x)) p.push_back(at);
        return p;
    };
    const auto outside = [&](const std::vector<std::vector<Pt>>& parts) {
        if (q.box.empty()) return false;
        Box b;
        for (const auto& part : parts)
            for (const Pt& p : part) b.add(p);
        return b.empty() || !b.meets(q.box);
    };
    const auto finish = [&](const Thing& t) {
        if (out.kinds.size() == out.featAt.back()) return;
        out.cell("id", Cell::string(t.id));
        for (const auto& [k, v] : t.tags)
            if (k != "id") out.cell(k, Cell::string(v));
        out.closeFeature();
    };
    for (const Thing& t : points) out.add(Part::Points, std::span<const Pt>(&t.at, 1)), finish(t);
    for (const Thing& t : things) {
        if (t.kind < 3) {
            std::vector<std::vector<Pt>> one{way(t.refs)};
            if (outside(one)) continue;
            if (t.kind == 1) out.add(Part::Line, one[0]);
            else {
                if (one[0].size() < 4) continue;
                if (one[0].front() == one[0].back()) one[0].pop_back();
                if (ringArea(one[0]) < 0) std::reverse(one[0].begin(), one[0].end());
                out.add(Part::Outer, one[0]);
            }
        } else {
            std::vector<std::vector<Pt>> rings;
            for (const bool inner : {false, true}) {
                std::vector<const std::vector<int64_t>*> ways;
                for (const auto& [id, in] : t.ways)
                    if (in == inner) ways.push_back(&memberWays[id]);
                for (const auto& r : closeRings(std::move(ways))) {
                    std::vector<Pt> p = way(r);
                    if (p.size() > 1 && p.front() == p.back()) p.pop_back();
                    if (p.size() < 3) continue;
                    if ((ringArea(p) < 0) != inner) std::reverse(p.begin(), p.end());
                    rings.push_back(std::move(p));
                }
            }
            if (outside(rings)) continue;
            nestRings(out, std::move(rings));
        }
        finish(t);
    }
    return out;
}

}  // namespace bro::geo
