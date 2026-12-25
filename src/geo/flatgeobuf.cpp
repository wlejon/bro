// FlatGeobuf 3: a header and then features, each a FlatBuffers table. Read by
// offsets, each checked against the bytes there are; written without an index.

#include "geo/formats.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace bro::geo {

namespace {

[[noreturn]] void damaged() { fail("the FlatGeobuf is damaged or cut short"); }

uint64_t bitsAt(View b, uint64_t at, size_t n) {
    if (at > b.size() || b.size() - at < n) damaged();
    uint64_t v = 0;
    std::memcpy(&v, b.data() + at, n);  // little-endian, as every machine bro runs on
    return v;
}

// A table inside a buffer.
struct Fb {
    View b;
    uint64_t at = 0;

    static Fb root(View b) { return {b, bitsAt(b, 0, 4)}; }
    explicit operator bool() const { return at != 0; }

    uint64_t field(size_t id) const {
        if (!at) return 0;
        const auto back = static_cast<int32_t>(bitsAt(b, at, 4));
        const int64_t table = static_cast<int64_t>(at) - back;
        if (table < 0) damaged();
        const auto v = static_cast<uint64_t>(table);
        if (4 + id * 2 >= bitsAt(b, v, 2)) return 0;
        const uint64_t off = bitsAt(b, v + 4 + id * 2, 2);
        return off ? at + off : 0;
    }
    uint64_t scalar(size_t id, size_t n, uint64_t otherwise = 0) const {
        const uint64_t f = field(id);
        return f ? bitsAt(b, f, n) : otherwise;
    }
    uint64_t target(size_t id) const {
        const uint64_t f = field(id);
        return f ? f + bitsAt(b, f, 4) : 0;
    }
    Fb table(size_t id) const { return {b, target(id)}; }
    /// The first element and the count of a vector.
    std::pair<uint64_t, uint64_t> list(size_t id, size_t each) const {
        const uint64_t t = target(id);
        if (!t) return {0, 0};
        const uint64_t n = bitsAt(b, t, 4);
        if (n * each > b.size() - t - 4) damaged();
        return {t + 4, n};
    }
    std::string text(size_t id) const {
        const auto [from, n] = list(id, 1);
        return std::string(reinterpret_cast<const char*>(b.data() + from), n);
    }
    Fb element(size_t id, uint64_t i) const {
        const auto [from, n] = list(id, 4);
        return i < n ? Fb{b, from + i * 4 + bitsAt(b, from + i * 4, 4)} : Fb{b, 0};
    }
};

struct Col {
    std::string name;
    uint8_t type;
};
std::vector<Col> readColumns(const Fb& t, size_t id) {
    std::vector<Col> out;
    for (uint64_t i = 0, n = t.list(id, 4).second; i < n; ++i) {
        const Fb c = t.element(id, i);
        out.push_back({c.text(0), static_cast<uint8_t>(c.scalar(1, 1))});
    }
    return out;
}

void readGeometry(Layer& l, const Fb& g, uint8_t type, int depth) {
    if (!g || depth > 16) return;
    if (const auto own = static_cast<uint8_t>(g.scalar(6, 1))) type = own;
    if (type == 6 || type == 7) {
        for (uint64_t i = 0, n = g.list(7, 4).second; i < n; ++i) readGeometry(l, g.element(7, i), type == 6 ? 3 : 0, depth + 1);
        return;
    }
    const auto [ends, nEnds] = g.list(0, 4);
    const auto [xy, nXy] = g.list(1, 8);
    const auto [z, nZ] = g.list(2, 8);
    if (type < 1 || type > 5) return;
    const uint64_t n = nXy / 2;
    uint64_t from = 0;
    bool outline = false;
    for (uint64_t k = 0; k < std::max<uint64_t>(nEnds, 1); ++k) {
        const uint64_t to = nEnds ? bitsAt(g.b, ends + k * 4, 4) : n;
        if (to < from || to > n) damaged();
        if (type == 3 && k && !outline) return;
        for (uint64_t i = from; i < to; ++i)
            l.point({std::bit_cast<double>(bitsAt(g.b, xy + i * 16, 8)), std::bit_cast<double>(bitsAt(g.b, xy + i * 16 + 8, 8))},
                    i < nZ ? std::bit_cast<double>(bitsAt(g.b, z + i * 8, 8)) : kNaN);
        const bool kept = to > from && l.closePart(type == 1 || type == 4 ? Part::Points : type == 3 ? (k ? Part::Hole : Part::Outer) : Part::Line);
        if (!k) outline = kept;
        from = to;
    }
}

void readProperties(Layer& l, const Fb& f, const std::vector<Col>& cols) {
    auto [at, n] = f.list(1, 1);
    const uint64_t end = at + n;
    const View b = f.b.first(static_cast<size_t>(end));
    static constexpr uint8_t kSize[] = {1, 1, 1, 2, 2, 4, 4, 8, 8, 4, 8};
    while (at < end) {
        const uint64_t i = bitsAt(b, at, 2);
        at += 2;
        if (i >= cols.size()) damaged();
        const uint8_t t = cols[i].type;
        if (t >= 11) {
            const uint64_t len = bitsAt(b, at, 4);
            at += 4;
            if (len > end - at) damaged();
            std::string s(reinterpret_cast<const char*>(b.data() + at), len);
            at += len;
            if (t != 14) l.cell(cols[i].name, t == 12 ? Cell::json(std::move(s)) : Cell::string(std::move(s)));
            continue;
        }
        const uint64_t v = bitsAt(b, at, kSize[t]);
        at += kSize[t];
        double d = static_cast<double>(v);
        switch (t) {
            case 0: d = static_cast<int8_t>(v); break;
            case 3: d = static_cast<int16_t>(v); break;
            case 5: d = static_cast<int32_t>(v); break;
            case 7: d = static_cast<double>(static_cast<int64_t>(v)); break;
            case 9: d = std::bit_cast<float>(static_cast<uint32_t>(v)); break;
            case 10: d = std::bit_cast<double>(v); break;
            default: break;
        }
        l.cell(cols[i].name, t == 2 ? Cell::boolean(v != 0) : Cell::number(d));
    }
}

}  // namespace

Layer readFlatGeobuf(View b) {
    if (b.size() < 12 || std::memcmp(b.data(), "fgb\x03", 4) != 0) fail("it is not a FlatGeobuf file of version 3");
    uint64_t at = 8;
    const uint64_t size = bitsAt(b, at, 4);
    at += 4;
    if (size > b.size() - at) damaged();
    const Fb h = Fb::root(b.subspan(at, size));
    at += size;
    Layer l;
    l.name = h.text(0);
    const auto type = static_cast<uint8_t>(h.scalar(2, 1));
    const std::vector<Col> cols = readColumns(h, 7);
    const uint64_t count = h.scalar(8, 8), node = h.scalar(9, 2, 16);
    if (const Fb crs = h.table(10)) l.epsg = static_cast<int>(crs.scalar(1, 4));
    if (node > 1 && count) {
        uint64_t n = count, nodes = count;
        do nodes += n = (n + node - 1) / node;
        while (n > 1);
        if (nodes > b.size() / 40) damaged();
        at += nodes * 40;
    }
    while (at < b.size()) {
        const uint64_t n = bitsAt(b, at, 4);
        at += 4;
        if (n > b.size() - at) damaged();
        const Fb f = Fb::root(b.subspan(at, n));
        at += n;
        readGeometry(l, f.table(0), type, 0);
        const std::vector<Col> own = readColumns(f, 2);
        readProperties(l, f, own.empty() ? cols : own);
        l.closeFeature();
    }
    return l;
}

// ---- writing -----------------------------------------------------------------------

namespace {

// A buffer written front to back: a table first, then what its offsets point to.
class FbOut {
public:
    struct Slot {
        size_t id;
        size_t bytes;  // 0: an offset, to be pointed later
        uint64_t value;
    };

    Bytes b = Bytes(8);  // the size, and the offset of the root

    /// Answers where each slot is.
    std::vector<size_t> table(std::vector<Slot> slots) {
        size_t ids = 0;
        for (const Slot& s : slots) ids = std::max(ids, s.id + 1);
        std::vector<size_t> where(slots.size()), order(slots.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t x, size_t y) { return width(slots[x]) > width(slots[y]); });
        const size_t head = 4 + ids * 2;
        while ((b.size() + head) % 8) b.push_back(0);
        const size_t v = b.size(), t = v + head;
        b.resize(t + 8);  // the way back to the vtable, then eights first
        for (const size_t i : order) {
            const size_t n = width(slots[i]);
            // A four-byte slot may lie beside the way back.
            size_t at = n <= 4 && !beside_ ? t + 4 : b.size();
            if (n <= 4 && !beside_) beside_ = true;
            else {
                while (at % n) ++at;
                b.resize(at + n);
            }
            put(at, slots[i].value, n);
            put(v + 4 + slots[i].id * 2, at - t, 2);
            where[i] = at;
        }
        beside_ = false;
        put(v, head, 2);
        put(v + 2, b.size() - t, 2);
        put(t, head, 4);
        last = t;
        return where;
    }
    void point(size_t slot) { put(slot, b.size() - slot, 4); }  // to what comes next
    void pointAt(size_t slot, size_t target) { put(slot, target - slot, 4); }

    /// A vector for `slot`, its elements where they are aligned.
    void list(size_t slot, const void* data, size_t each, size_t n) {
        while ((b.size() + 4) % std::max<size_t>(each, 4)) b.push_back(0);
        point(slot);
        const size_t at = b.size();
        b.resize(at + 4 + each * n);
        put(at, n, 4);
        if (n && data) std::memcpy(b.data() + at + 4, data, each * n);
        first = at + 4;
    }
    void text(size_t slot, const std::string& s) {
        list(slot, s.data(), 1, s.size());
        b.push_back(0);
    }
    void finish(Bytes& out, size_t root) {
        while (b.size() % 8) b.push_back(0);
        put(0, b.size() - 4, 4);
        put(4, root - 4, 4);
        out.insert(out.end(), b.begin(), b.end());
    }

    size_t last = 0;   // the last table
    size_t first = 0;  // the last vector's first element

private:
    static size_t width(const Slot& s) { return s.bytes ? s.bytes : 4; }
    void put(size_t at, uint64_t v, size_t n) { std::memcpy(b.data() + at, &v, n); }
    bool beside_ = false;
};

uint8_t typeCode(const std::string& t) {
    static constexpr const char* kNames[] = {"", "Point", "LineString", "Polygon", "MultiPoint", "MultiLineString", "MultiPolygon", "GeometryCollection"};
    for (uint8_t i = 1; i < 8; ++i)
        if (t == kNames[i]) return i;
    return 0;
}

// The parts [p, end) as a geometry of one kind, pointed to by `slot`.
void putGeometryTable(FbOut& o, size_t slot, const Layer& l, size_t p, size_t end, uint8_t type) {
    if (type >= 6) {
        std::vector<std::pair<size_t, size_t>> each;
        for (size_t k = p; k < end; ++k)
            if (l.kinds[k] == Part::Hole && !each.empty()) each.back().second = k + 1;
            else each.emplace_back(k, k + 1);
        const auto at = o.table({{6, 1, type}, {7, 0, 0}});
        o.pointAt(slot, o.last);
        o.list(at[1], nullptr, 4, each.size());
        const size_t first = o.first;
        for (size_t i = 0; i < each.size(); ++i) {
            const Part k = l.kinds[each[i].first];
            const uint8_t t = k >= Part::Outer ? 3 : k == Part::Line ? 2 : l.part(each[i].first).size() > 1 ? 4 : 1;
            putGeometryTable(o, first + i * 4, l, each[i].first, each[i].second, t);
        }
        return;
    }
    std::vector<Pt> xy;
    std::vector<double> z;
    std::vector<uint32_t> ends;
    for (size_t k = p; k < end; ++k) {
        const uint32_t a = l.partAt[k], b = l.partAt[k + 1];
        for (uint32_t i = a; i < b + (l.kinds[k] >= Part::Outer ? 1u : 0u); ++i) {
            xy.push_back(l.pts[i == b ? a : i]);
            if (!l.z.empty()) z.push_back(l.z[i == b ? a : i]);
        }
        ends.push_back(static_cast<uint32_t>(xy.size()));
    }
    std::vector<FbOut::Slot> slots{{1, 0, 0}, {6, 1, type}};
    const bool lists = ends.size() > 1 && type != 4;
    if (lists) slots.push_back({0, 0, 0});
    if (!z.empty()) slots.push_back({2, 0, 0});
    const auto at = o.table(slots);
    o.pointAt(slot, o.last);
    o.list(at[0], xy.data(), 16, xy.size());
    const auto count = static_cast<uint32_t>(xy.size() * 2);
    std::memcpy(o.b.data() + o.first - 4, &count, 4);  // of doubles
    if (lists) o.list(at[2], ends.data(), 4, ends.size());
    if (!z.empty()) o.list(at.back(), z.data(), 8, z.size());
}

}  // namespace

Bytes writeFlatGeobuf(const Layer& l) {
    Bytes out{'f', 'g', 'b', 3, 'f', 'g', 'b', 0};
    std::vector<uint8_t> types;  // of the columns
    for (const Column& c : l.cols) {
        const Cell::Kind k = c.common();
        types.push_back(k == Cell::Number ? 10 : k == Cell::Bool ? 2 : k == Cell::Json ? 12 : 11);
    }
    uint8_t type = l.size() ? typeCode(l.type(0)) : 0;
    for (size_t f = 1; f < l.size(); ++f)
        if (typeCode(l.type(f)) != type) type = 0;
    {
        FbOut o;
        const auto at = o.table({{8, 8, l.size()}, {0, 0, 0}, {1, 0, 0}, {7, 0, 0}, {10, 0, 0}, {9, 2, 0}, {2, 1, type}, {3, 1, !l.z.empty()}});
        const size_t root = o.last;
        o.text(at[1], l.name);
        const Box b = l.box();
        const double box[4] = {b.x0, b.y0, b.x1, b.y1};
        o.list(at[2], box, 8, b.empty() ? 0 : 4);
        o.list(at[3], nullptr, 4, l.cols.size());
        const size_t first = o.first;
        for (size_t i = 0; i < l.cols.size(); ++i) {
            const auto c = o.table({{0, 0, 0}, {1, 1, types[i]}});
            o.pointAt(first + i * 4, o.last);
            o.text(c[0], l.cols[i].name);
        }
        const auto crs = o.table({{0, 0, 0}, {1, 4, static_cast<uint64_t>(l.epsg)}});
        o.pointAt(at[4], o.last);
        o.text(crs[0], "EPSG");
        o.finish(out, root);
    }
    Bytes props;
    const auto put = [&](uint64_t v, size_t n) {
        for (size_t i = 0; i < n; ++i) props.push_back(static_cast<uint8_t>(v >> (8 * i)));
    };
    for (size_t f = 0; f < l.size(); ++f) {
        props.clear();
        for (size_t i = 0; i < l.cols.size(); ++i) {
            const Cell c = l.cols[i].at(f);
            if (c.kind == Cell::Null) continue;
            put(i, 2);
            if (types[i] == 10) put(std::bit_cast<uint64_t>(c.num), 8);
            else if (types[i] == 2) put(c.num != 0, 1);
            else {
                std::string s = c.text;
                if (types[i] == 12) s.clear(), putJson(s, c);
                put(s.size(), 4);
                props.insert(props.end(), s.begin(), s.end());
            }
        }
        FbOut o;
        const uint8_t mine = typeCode(l.type(f));
        std::vector<FbOut::Slot> slots{{1, 0, 0}};
        if (mine) slots.push_back({0, 0, 0});
        const auto at = o.table(slots);
        const size_t root = o.last;
        o.list(at[0], props.data(), 1, props.size());
        if (mine) putGeometryTable(o, at[1], l, l.firstPart(f), l.endPart(f), mine);
        o.finish(out, root);
    }
    return out;
}

}  // namespace bro::geo
