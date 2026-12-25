// Shapefiles: the shapes (.shp, .shx), their dBASE table (.dbf) and projection.

#include "geo/crs.h"
#include "geo/formats.h"
#include "office/archive.h"
#include "util/from_chars.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdio>
#include <cstring>

namespace bro::geo {

namespace {

uint32_t le32(View b, size_t at) { return b[at] | uint32_t{b[at + 1]} << 8 | uint32_t{b[at + 2]} << 16 | uint32_t{b[at + 3]} << 24; }
uint32_t be32(View b, size_t at) { return b[at + 3] | uint32_t{b[at + 2]} << 8 | uint32_t{b[at + 1]} << 16 | uint32_t{b[at]} << 24; }
uint32_t le16(View b, size_t at) { return b[at] | uint32_t{b[at + 1]} << 8; }
double leF64(View b, size_t at) { return std::bit_cast<double>(uint64_t{le32(b, at)} | uint64_t{le32(b, at + 4)} << 32); }

std::string toUtf8(std::string_view s, bool utf8) {
    if (utf8 || office::isUtf8(s)) return std::string(s);
    // Windows-1252, whose 0x80 to 0x9F are its own.
    static constexpr uint16_t kHigh[32] = {0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                           0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD, 0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                           0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178};
    std::string out;
    for (const char ch : s) {
        const uint32_t b = static_cast<uint8_t>(ch), c = b >= 0x80 && b < 0xA0 ? kHigh[b - 0x80] : b;
        if (c < 0x80) out += ch;
        else if (c < 0x800) (out += static_cast<char>(0xC0 | (c >> 6))) += static_cast<char>(0x80 | (c & 63));
        else ((out += static_cast<char>(0xE0 | (c >> 12))) += static_cast<char>(0x80 | ((c >> 6) & 63))) += static_cast<char>(0x80 | (c & 63));
    }
    return out;
}

struct Field {
    std::string name;
    char type;
    size_t at, length;
};

struct Table {
    View b;
    std::vector<Field> fields;
    size_t rows = 0, head = 0, step = 0;
    bool utf8 = false;

    Table(View bytes, std::string_view encoding) : b(bytes) {
        std::string e;
        for (const char c : encoding)
            if ((c | 32) >= 'a' && (c | 32) <= 'z') e += static_cast<char>(c | 32);
            else if (c >= '0' && c <= '9') e += c;
        utf8 = e == "utf8" || e == "65001";
        if (b.empty()) return;
        if (b.size() < 33) fail("the .dbf is cut short");
        rows = le32(b, 4);
        head = le16(b, 8);
        step = le16(b, 10);
        size_t at = 1;
        for (size_t f = 32; f + 32 <= std::min(head, b.size()) && b[f] != 0x0D; f += 32) {
            const char* n = reinterpret_cast<const char*>(b.data() + f);
            fields.push_back({toUtf8({n, strnlen(n, 11)}, utf8), n[11], at, b[f + 16]});
            if (n[11] == 'C') fields.back().length += size_t{b[f + 17]} << 8;  // long texts keep the high byte there
            at += fields.back().length;
        }
        if (at > step || head < 33) fail("the .dbf's fields are damaged");
        rows = std::min(rows, b.size() > head ? (b.size() - head) / step : 0);
    }

    void read(Layer& l, size_t row) const {
        if (row >= rows) return;
        for (const Field& f : fields) {
            const View v = b.subspan(head + row * step + f.at, f.length);
            std::string_view s(reinterpret_cast<const char*>(v.data()), v.size());
            if (f.type == 'I' && v.size() == 4) {
                l.cell(f.name, Cell::number(static_cast<int32_t>(le32(v, 0))));
                continue;
            }
            if ((f.type == 'O' || f.type == 'B') && v.size() == 8) {
                l.cell(f.name, Cell::number(leF64(v, 0)));
                continue;
            }
            s = s.substr(0, s.find('\0'));
            while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
            Cell c;
            if (f.type == 'N' || f.type == 'F') {
                while (!s.empty() && (s.front() == ' ' || s.front() == '+')) s.remove_prefix(1);
                double d = 0;
                if (!s.empty() && s[0] != '*' && util::from_chars(s.data(), s.data() + s.size(), d).ec == std::errc()) c = Cell::number(d);
            } else if (f.type == 'L') {
                if (!s.empty() && std::strchr("TtYyFfNn", s[0])) c = Cell::boolean(std::strchr("TtYy", s[0]) != nullptr);
            } else if (f.type == 'D') {
                if (s.size() == 8) c = Cell::string(std::string(s.substr(0, 4)) + "-" + std::string(s.substr(4, 2)) + "-" + std::string(s.substr(6)));
            } else if (!s.empty()) c = Cell::string(toUtf8(s, utf8));
            l.cell(f.name, c);
        }
    }
};

}  // namespace

Layer readShapefile(View shp, View dbf, std::string_view prj, std::string_view encoding) {
    if (shp.size() < 100 || be32(shp, 0) != 9994) fail("it is not a .shp file");
    const Table table(dbf, encoding);
    Layer l;
    size_t row = 0;
    for (size_t at = 100; at + 12 <= shp.size(); ++row) {
        const size_t n = size_t{be32(shp, at + 4)} * 2;
        at += 8;
        if (n < 4 || n > shp.size() - at) fail("the .shp is cut short in shape " + std::to_string(row + 1));
        const View s = shp.subspan(at, n);
        at += n;
        const uint32_t type = le32(s, 0), kind = type > 28 ? 99 : type % 10;  // (31 is a multipatch)
        const auto room = [&](uint64_t bytes) {
            if (bytes > s.size()) fail("shape " + std::to_string(row + 1) + " of the .shp is damaged");
        };
        if (kind == 1) {
            room(type == 11 ? 28 : 20);
            l.point({leF64(s, 4), leF64(s, 12)}, type == 11 ? leF64(s, 20) : kNaN);
            l.closePart(Part::Points);
        } else if (kind == 8) {
            room(40);
            const uint64_t count = le32(s, 36), z = 40 + count * 16 + 16;
            room(type == 18 ? z + count * 8 : 40 + count * 16);
            for (uint64_t i = 0; i < count; ++i)
                l.point({leF64(s, 40 + i * 16), leF64(s, 48 + i * 16)}, type == 18 ? leF64(s, z + i * 8) : kNaN);
            if (count) l.closePart(Part::Points);
        } else if (kind == 3 || kind == 5) {
            room(44);
            const uint64_t parts = le32(s, 36), count = le32(s, 40), from = 44 + parts * 4, z = from + count * 16 + 16;
            room(type / 10 == 1 ? z + count * 8 : from + count * 16);
            std::vector<std::vector<Pt>> rings;
            double sum = 0;
            for (uint64_t p = 0; p < parts; ++p) {
                const uint64_t a = le32(s, 44 + p * 4), b = p + 1 < parts ? le32(s, 48 + p * 4) : count;
                if (a > b || b > count) fail("shape " + std::to_string(row + 1) + " of the .shp is damaged");
                if (kind == 3) {
                    for (uint64_t i = a; i < b; ++i)
                        l.point({leF64(s, from + i * 16), leF64(s, from + i * 16 + 8)}, type == 13 ? leF64(s, z + i * 8) : kNaN);
                    l.closePart(Part::Line);
                    continue;
                }
                auto& r = rings.emplace_back();
                for (uint64_t i = b; i-- > a;) r.push_back({leF64(s, from + i * 16), leF64(s, from + i * 16 + 8)});
                sum += ringArea(r);
            }
            // Outlines run clockwise there, which reading backwards has turned;
            // a file that has them the other way sums to less than nothing.
            if (sum < 0)
                for (auto& r : rings) std::reverse(r.begin(), r.end());
            if (kind == 5) nestRings(l, std::move(rings));
        } else if (type != 0) fail("the .shp has shapes of type " + std::to_string(type) + ", which are not read");
        table.read(l, row);
        l.closeFeature();
    }
    if (!prj.empty()) {
        Crs from, wgs;
        if (!crsOfWkt(prj, from)) fail("the .prj is of a projection that is not read: " + std::string(prj.substr(0, 80)));
        if (from.epsg) l.epsg = from.epsg;
        else {
            crsOf(4326, wgs);
            reproject(l, from, wgs);
        }
    } else {
        const Box b = l.box();
        if (!b.empty() && (b.x0 < -361 || b.x1 > 361 || b.y0 < -91 || b.y1 > 91)) l.epsg = 0;
    }
    return l;
}

// ---- writing -----------------------------------------------------------------------

namespace {

void p32(Bytes& o, uint32_t v) {
    for (int i = 0; i < 32; i += 8) o.push_back(static_cast<uint8_t>(v >> i));
}
void pB32(Bytes& o, uint32_t v) {
    for (int i = 24; i >= 0; i -= 8) o.push_back(static_cast<uint8_t>(v >> i));
}
void pF64(Bytes& o, double d) {
    const auto v = std::bit_cast<uint64_t>(d);
    p32(o, static_cast<uint32_t>(v));
    p32(o, static_cast<uint32_t>(v >> 32));
}
void pBox(Bytes& o, const Box& b) {
    for (const double d : {b.x0, b.y0, b.x1, b.y1}) pF64(o, b.empty() ? 0 : d);
}
void header(Bytes& o, uint32_t type, const Box& b, size_t bytes) {
    Bytes h;
    pB32(h, 9994);
    for (int i = 0; i < 5; ++i) pB32(h, 0);
    pB32(h, static_cast<uint32_t>(bytes / 2));
    p32(h, 1000);
    p32(h, type);
    pBox(h, b);
    for (int i = 0; i < 4; ++i) pF64(h, 0);
    std::copy(h.begin(), h.end(), o.begin());
}

Bytes writeTable(const Layer& l) {
    struct Out {
        const Column* c;
        std::string name;
        char type;
        size_t length, places;
    };
    std::vector<Out> cols;
    size_t step = 1;
    for (const Column& c : l.cols) {
        Out o{&c, {}, 'C', 1, 0};
        for (const char ch : c.name)
            if (static_cast<uint8_t>(ch) > ' ' && static_cast<uint8_t>(ch) < 0x7F) o.name += ch;
        if (o.name.empty()) o.name = "FIELD";
        o.name.resize(std::min<size_t>(o.name.size(), 10));
        for (int n = 1; std::any_of(cols.begin(), cols.end(), [&](const Out& x) { return x.name == o.name; }); ++n) {
            const std::string tail = "_" + std::to_string(n);
            o.name = o.name.substr(0, std::min(o.name.find('_') == std::string::npos ? o.name.size() : o.name.find('_'), 10 - tail.size())) + tail;
        }
        const Cell::Kind k = c.common();
        if (k == Cell::Number) {
            bool whole = true;
            for (size_t i = 0; i < c.size(); ++i)
                whole = whole && (c.kind(i) == Cell::Null || (c.num(i) == std::floor(c.num(i)) && std::fabs(c.num(i)) < 1e17));
            o.type = 'N';
            o.length = whole ? 18 : 24;
            o.places = whole ? 0 : 15;
        } else if (k == Cell::Bool) o.type = 'L';
        else {
            for (size_t i = 0; i < c.size(); ++i) {
                const Cell v = c.at(i);
                o.length = std::max(o.length, v.kind >= Cell::Text ? v.text.size() : v.kind == Cell::Null ? 0 : size_t{24});
            }
            o.length = std::min<size_t>(o.length, 254);
        }
        step += o.length;
        cols.push_back(std::move(o));
    }
    if (cols.empty()) {  // the format wants one
        cols.push_back({nullptr, "ID", 'N', 11, 0});
        step += 11;
    }
    Bytes b{3, 126, 12, 24};
    p32(b, static_cast<uint32_t>(l.size()));
    const size_t head = 33 + cols.size() * 32;
    if (step > 65535 || head > 65535) fail("the layer has too many properties for a .dbf");
    for (const size_t v : {head, step}) b.push_back(static_cast<uint8_t>(v)), b.push_back(static_cast<uint8_t>(v >> 8));
    b.resize(32);
    for (const Out& o : cols) {
        const size_t at = b.size();
        b.resize(at + 32);
        std::memcpy(b.data() + at, o.name.data(), o.name.size());
        b[at + 11] = static_cast<uint8_t>(o.type);
        b[at + 16] = static_cast<uint8_t>(o.length);
        b[at + 17] = static_cast<uint8_t>(o.places);
    }
    b.push_back(0x0D);
    for (size_t f = 0; f < l.size(); ++f) {
        b.push_back(' ');
        for (const Out& o : cols) {
            std::string s;
            const Cell c = o.c ? o.c->at(f) : Cell::number(static_cast<double>(f));
            if (c.kind == Cell::Number) {
                char buf[40];
                std::snprintf(buf, sizeof buf, o.places ? "%.16g" : "%.0f", c.num);
                s = buf;
            } else if (c.kind == Cell::Bool) s = o.type == 'L' ? (c.num != 0 ? "T" : "F") : c.num != 0 ? "true" : "false";
            else s = c.text;
            if (o.type == 'L' && s.empty()) s = "?";
            if (s.size() > o.length) {
                size_t n = o.length;
                while (n && (static_cast<uint8_t>(s[n]) & 0xC0) == 0x80) --n;  // a whole character
                s.resize(n);
            }
            const std::string gap(o.length - s.size(), ' ');
            const std::string out = o.type == 'N' ? gap + s : s + gap;
            b.insert(b.end(), out.begin(), out.end());
        }
    }
    b.push_back(0x1A);
    return b;
}

}  // namespace

Shapefile writeShapefile(const Layer& l) {
    uint32_t type = 0;
    for (size_t f = 0; f < l.size(); ++f) {
        const std::string t = l.type(f);
        const uint32_t mine = t.empty() ? 0 : t.ends_with("Point") ? 1 : t.ends_with("String") ? 3 : 5;
        if (!type) type = mine;
        if (type == 1 && t == "MultiPoint") type = 8;
    }
    Shapefile out;
    out.shp.resize(100);
    out.shx.resize(100);
    Box all;
    for (size_t f = 0; f < l.size(); ++f) {
        Bytes s;
        Box box;
        std::vector<uint32_t> starts;
        std::vector<Pt> pts;
        const Part want = type == 3 ? Part::Line : Part::Points;
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
            if (type == 5 ? l.kinds[p] < Part::Outer : l.kinds[p] != want) continue;
            starts.push_back(static_cast<uint32_t>(pts.size()));
            const auto r = l.part(p);
            pts.insert(pts.end(), r.begin(), r.end());
            if (type != 5) continue;
            const auto from = pts.end() - static_cast<std::ptrdiff_t>(r.size());
            if ((ringArea(r) > 0) == (l.kinds[p] == Part::Outer)) std::reverse(from, pts.end());
            pts.push_back(Pt(pts[starts.back()]));
        }
        for (const Pt& p : pts) box.add(p);
        all.add(box);
        if (pts.empty()) p32(s, 0);
        else if (type == 1) {
            p32(s, 1);
            pF64(s, pts[0].x), pF64(s, pts[0].y);
        } else {
            p32(s, type);
            pBox(s, box);
            if (type != 8) p32(s, static_cast<uint32_t>(starts.size()));
            p32(s, static_cast<uint32_t>(pts.size()));
            if (type != 8) for (const uint32_t v : starts) p32(s, v);
            for (const Pt& p : pts) pF64(s, p.x), pF64(s, p.y);
        }
        const auto words = static_cast<uint32_t>(s.size() / 2);
        pB32(out.shx, static_cast<uint32_t>(out.shp.size() / 2));
        pB32(out.shx, words);
        pB32(out.shp, static_cast<uint32_t>(f + 1));
        pB32(out.shp, words);
        out.shp.insert(out.shp.end(), s.begin(), s.end());
        if (out.shp.size() > 0x7FFFFFFFu) fail("the layer is too large for a shapefile (2 GB)");
    }
    header(out.shp, type, all, out.shp.size());
    header(out.shx, type, all, out.shx.size());
    out.dbf = writeTable(l);
    Crs c;
    if (crsOf(l.epsg, c)) out.prj = wktOf(c);
    return out;
}

}  // namespace bro::geo
