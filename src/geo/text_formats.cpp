// KML, GPX, WKT and WKB.

#include "geo/formats.h"
#include "office/xml.h"
#include "util/from_chars.h"
#include "util/json_out.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstring>

namespace bro::geo {

namespace {

using office::XmlReader;

// `start(reader)` at each element's beginning and `end(name, text)` at its end,
// with the text since the last tag.
template <class Start, class End>
void walkXml(std::string_view xml, const char* what, Start&& start, End&& end) {
    XmlReader x(xml);
    std::string text;
    while (true) {
        switch (x.next()) {
            case XmlReader::Event::Start:
                text.clear();
                start(x);
                break;
            case XmlReader::Event::Text: x.appendText(text); break;
            case XmlReader::Event::End:
                end(x.local(), text);
                text.clear();
                break;
            case XmlReader::Event::Eof: return;
            case XmlReader::Event::Error: fail(std::string("the ") + what + " is damaged: " + x.error());
        }
    }
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && static_cast<unsigned char>(s.front()) <= ' ') s.remove_prefix(1);
    while (!s.empty() && static_cast<unsigned char>(s.back()) <= ' ') s.remove_suffix(1);
    return s;
}

// Up to three numbers from the front of `s`, past commas and, with `spaces`,
// spaces. Answers how many.
int numbers(std::string_view& s, double (&v)[3], bool spaces) {
    int n = 0;
    while (!s.empty()) {
        if (n && !spaces && static_cast<unsigned char>(s.front()) <= ' ') break;
        while (!s.empty() && (static_cast<unsigned char>(s.front()) <= ' ' || s.front() == ',' || s.front() == '+')) s.remove_prefix(1);
        double d = 0;
        const auto r = util::from_chars(s.data(), s.data() + s.size(), d);
        if (r.ptr == s.data()) break;
        if (n < 3) v[n] = d;
        ++n;
        s.remove_prefix(static_cast<size_t>(r.ptr - s.data()));
    }
    return n;
}

Cell guess(std::string_view s) {  // a number when all of it is one
    s = trim(s);
    double d = 0;
    const auto r = util::from_chars(s.data(), s.data() + s.size(), d);
    const bool zeros = s.size() > 1 && s[0] == '0' && s[1] != '.';  // a code
    if (!s.empty() && r.ec == std::errc() && r.ptr == s.data() + s.size() && !zeros) return Cell::number(d);
    return Cell::string(std::string(s));
}

double decimal(std::string_view s) {
    s = trim(s);
    double d = kNaN;
    util::from_chars(s.data(), s.data() + s.size(), d);
    return d;
}

}  // namespace

Layer readKml(std::string_view xml) {
    Layer l;
    bool mark = false, inner = false, outline = false;
    std::string field;
    std::vector<std::string> folders;
    std::vector<std::string_view> open;
    walkXml(xml, "KML", [&](XmlReader& x) {
        const std::string_view n = x.local();
        if (n == "Placemark") mark = true;
        else if (n == "Folder" || n == "Document") folders.emplace_back();
        else if (n == "innerBoundaryIs") inner = true;
        else if (n == "outerBoundaryIs" || n == "Polygon") inner = false;
        else if (n == "Data" || n == "SimpleData") field = office::xmlDecode(x.attr("name"), true);
        open.push_back(n);
    }, [&](std::string_view n, const std::string& text) {
        open.pop_back();
        const std::string_view in = open.empty() ? std::string_view() : open.back();
        if (!mark) {
            if (n == "Folder" || n == "Document") folders.pop_back();
            else if (n == "name" && (in == "Folder" || in == "Document") && !folders.empty()) {
                folders.back() = std::string(trim(text));
                if (l.name.empty()) l.name = folders.back();
            }
            return;
        }
        if (n == "coordinates") {
            std::string_view s = text;
            double v[3];
            for (int k; v[2] = kNaN, (k = numbers(s, v, false)) > 0;)
                if (k >= 2) l.point({v[0], v[1]}, v[2]);
            if (in == "Point") l.closePart(Part::Points);
            else if (in == "LineString") l.closePart(Part::Line);
            else if (in == "LinearRing" && inner && !outline) l.pts.resize(l.partAt.back()), l.z.resize(l.z.empty() ? 0 : l.pts.size());
            else if (in == "LinearRing") {
                const bool kept = l.closePart(inner ? Part::Hole : Part::Outer);
                if (!inner) outline = kept;
            }
        } else if (n == "coord") {  // gx:Track
            std::string_view s = text;
            double v[3] = {0, 0, kNaN};
            if (numbers(s, v, true) >= 2) l.point({v[0], v[1]}, v[2]);
        } else if (n == "Track") l.closePart(Part::Line);
        else if ((n == "name" || n == "description") && in == "Placemark") l.cell(n, Cell::string(std::string(trim(text))));
        else if (n == "value" && in == "Data") l.cell(field, guess(text));
        else if (n == "SimpleData") l.cell(field, guess(text));
        else if (n == "when" && in == "TimeStamp") l.cell("time", Cell::string(std::string(trim(text))));
        else if (n == "Placemark") {
            if (!folders.empty() && folders.size() > 1 && !folders.back().empty()) l.cell("folder", Cell::string(folders.back()));
            l.closeFeature();
            mark = false;
        }
    });
    return l;
}

std::vector<Layer> readGpx(std::string_view xml) {
    Layer points, routes, tracks;
    points.name = "waypoints", routes.name = "routes", tracks.name = "tracks";
    Layer* now = nullptr;
    Pt at;
    double ele = kNaN;
    std::string times;
    bool timed = false;
    std::vector<std::string_view> open;
    walkXml(xml, "GPX", [&](XmlReader& x) {
        const std::string_view n = x.local();
        open.push_back(n);
        if (n == "wpt") now = &points;
        else if (n == "rte") now = &routes, times.clear(), timed = false;
        else if (n == "trk") now = &tracks, times.clear(), timed = false;
        if (n == "wpt" || n == "rtept" || n == "trkpt") {
            at = {decimal(x.attr("lon")), decimal(x.attr("lat"))};
            if (std::isnan(at.x) || std::isnan(at.y)) fail("the GPX has a point without lat and lon");
            ele = kNaN;
            if (n != "wpt") times += times.empty() ? "null" : ",null";
        }
    }, [&](std::string_view n, const std::string& text) {
        open.pop_back();
        const std::string_view in = open.empty() ? std::string_view() : open.back();
        if (!now) return;
        const bool ofPoint = in == "wpt" || in == "rtept" || in == "trkpt";
        if (n == "ele" && ofPoint) ele = decimal(text);
        else if (n == "time" && (in == "rtept" || in == "trkpt")) {
            times.resize(times.size() - 4);
            times += util::JsonOut::quoted(trim(text));
            timed = true;
        } else if ((n == "name" || n == "desc" || n == "cmt" || n == "sym" || n == "type" || n == "time") &&
                   (in == "wpt" || in == "rte" || in == "trk")) {
            if (!trim(text).empty()) now->cell(n, Cell::string(std::string(trim(text))));
        } else if (n == "rtept" || n == "trkpt" || n == "wpt") {
            now->point(at, ele);
            if (n != "wpt") return;
            now->closePart(Part::Points);
            now->closeFeature();
            now = nullptr;
        } else if (n == "trkseg") now->closePart(Part::Line);
        else if (n == "rte" || n == "trk") {
            if (n == "rte") now->closePart(Part::Line);
            if (timed) now->cell("times", Cell::json("[" + times + "]"));
            now->closeFeature();
            now = nullptr;
        }
    });
    std::vector<Layer> out;
    for (Layer* l : {&points, &routes, &tracks})
        if (l->size()) out.push_back(std::move(*l));
    if (out.empty()) out.push_back(std::move(points));
    return out;
}

namespace {

std::string cellText(const Cell& c) {
    if (c.kind == Cell::Text) return c.text;
    std::string s;
    putJson(s, c);
    return s;
}

void tag(std::string& out, std::string_view name, std::string_view text) {
    ((out += '<') += name) += '>';
    office::xmlEscape(out, text);
    ((out += "</") += name) += ">\n";
}

const std::string kHead = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";

}  // namespace

std::string writeKml(const Layer& l) {
    std::string out = kHead + "<kml xmlns=\"http://www.opengis.net/kml/2.2\"><Document>\n";
    if (!l.name.empty()) tag(out, "name", l.name);
    const auto position = [&](uint32_t i) {
        putNumber(out, l.pts[i].x, 9);
        out += ',';
        putNumber(out, l.pts[i].y, 9);
        if (!l.z.empty() && !std::isnan(l.z[i])) out += ',', putNumber(out, l.z[i], 3);
        out += ' ';
    };
    const auto line = [&](size_t p, bool ring) {
        out += "<coordinates>";
        for (uint32_t i = l.partAt[p]; i < l.partAt[p + 1]; ++i) position(i);
        if (ring) position(l.partAt[p]);
        out += "</coordinates>";
    };
    for (size_t f = 0; f < l.size(); ++f) {
        out += "<Placemark>\n";
        bool data = false;
        for (const Column& c : l.cols)
            if ((c.name == "name" || c.name == "description") && c.kind(f) != Cell::Null) tag(out, c.name, cellText(c.at(f)));
            else data = data || c.kind(f) != Cell::Null;
        if (data) {
            out += "<ExtendedData>";
            for (const Column& c : l.cols) {
                if (c.name == "name" || c.name == "description" || c.kind(f) == Cell::Null) continue;
                out += "<Data name=\"";
                office::xmlEscape(out, c.name);
                out += "\">";
                tag(out, "value", cellText(c.at(f)));
                out += "</Data>";
            }
            out += "</ExtendedData>\n";
        }
        const std::string type = l.type(f);
        const bool many = type.starts_with("Multi") || type == "GeometryCollection";
        if (many) out += "<MultiGeometry>";
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
            if (l.kinds[p] == Part::Points) {
                for (uint32_t i = l.partAt[p]; i < l.partAt[p + 1]; ++i) {
                    out += "<Point><coordinates>";
                    position(i);
                    out += "</coordinates></Point>";
                }
            } else if (l.kinds[p] == Part::Line) {
                out += "<LineString>";
                line(p, false);
                out += "</LineString>";
            } else {
                const bool outer = l.kinds[p] == Part::Outer;
                out += outer ? "<Polygon><outerBoundaryIs><LinearRing>" : "<innerBoundaryIs><LinearRing>";
                line(p, true);
                out += outer ? "</LinearRing></outerBoundaryIs>" : "</LinearRing></innerBoundaryIs>";
                if (p + 1 == l.endPart(f) || l.kinds[p + 1] != Part::Hole) out += "</Polygon>";
            }
        }
        out += many ? "</MultiGeometry>\n</Placemark>\n" : "\n</Placemark>\n";
    }
    return out += "</Document></kml>\n";
}

std::string writeGpx(const Layer& l) {
    std::string out = kHead + "<gpx version=\"1.1\" creator=\"bro\" xmlns=\"http://www.topografix.com/GPX/1/1\">\n";
    const auto point = [&](const char* name, uint32_t i) {
        ((out += '<') += name) += " lat=\"";
        putNumber(out, l.pts[i].y, 9);
        out += "\" lon=\"";
        putNumber(out, l.pts[i].x, 9);
        out += "\">";
        if (!l.z.empty() && !std::isnan(l.z[i])) out += "<ele>", putNumber(out, l.z[i], 3), out += "</ele>";
    };
    const auto about = [&](size_t f) {
        for (const char* n : {"name", "cmt", "desc", "sym", "type"})
            if (const Column* c = l.find(n); c && c->kind(f) != Cell::Null) tag(out, n, cellText(c->at(f)));
    };
    // The schema wants all waypoints before the first track.
    for (size_t f = 0; f < l.size(); ++f)
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p)
            if (l.kinds[p] == Part::Points)
                for (uint32_t i = l.partAt[p]; i < l.partAt[p + 1]; ++i) {
                    point("wpt", i);
                    about(f);
                    out += "</wpt>\n";
                }
    for (size_t f = 0; f < l.size(); ++f) {
        bool any = false;
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
            if (l.kinds[p] == Part::Points) continue;
            if (!any) out += "<trk>", about(f);
            any = true;
            out += "<trkseg>\n";
            const uint32_t a = l.partAt[p], b = l.partAt[p + 1];
            for (uint32_t i = a; i < b + (l.kinds[p] == Part::Line ? 0u : 1u); ++i) {
                point("trkpt", i == b ? a : i);
                out += "</trkpt>\n";
            }
            out += "</trkseg>";
        }
        if (any) out += "</trk>\n";
    }
    return out += "</gpx>\n";
}

// ---- WKT ---------------------------------------------------------------------------

namespace {

class Wkt {
public:
    Wkt(std::string_view s, Layer& l) : s_(s), l_(l) {}

    bool feature() {
        while (!s_.empty() && (static_cast<unsigned char>(s_.front()) <= ' ' || s_.front() == ',' || s_.front() == ';')) s_.remove_prefix(1);
        if (s_.empty()) return false;
        std::string w = word();
        if (w == "SRID") {
            const size_t end = s_.find(';');
            if (s_.empty() || s_[0] != '=' || end == std::string_view::npos) bad();
            l_.epsg = static_cast<int>(decimal(s_.substr(1, end - 1)));
            s_.remove_prefix(end + 1);
            w = word();
        }
        geometry(w, 0);
        l_.closeFeature();
        return true;
    }

private:
    [[noreturn]] void bad() const { fail("the WKT is damaged at '" + std::string(s_.substr(0, 24)) + "'"); }
    void space() { while (!s_.empty() && static_cast<unsigned char>(s_.front()) <= ' ') s_.remove_prefix(1); }
    std::string word() {
        space();
        std::string w;
        while (!s_.empty() && ((s_[0] | 32) >= 'a' && (s_[0] | 32) <= 'z')) {
            w += static_cast<char>(s_[0] & ~32);
            s_.remove_prefix(1);
        }
        space();
        return w;
    }
    bool accept(char c) {
        space();
        if (s_.empty() || s_[0] != c) return false;
        s_.remove_prefix(1);
        return true;
    }
    template <class F>
    void list(F&& each) {
        if (!accept('(')) {
            if (word() != "EMPTY") bad();
            return;
        }
        do each();
        while (accept(','));
        if (!accept(')')) bad();
    }
    void position() {
        const bool braced = accept('(');  // MULTIPOINT((1 2), (3 4))
        double v[4] = {0, 0, kNaN, 0};
        int n = 0;
        for (; n < 4; ++n) {
            space();
            const auto r = util::from_chars(s_.data(), s_.data() + s_.size(), v[n]);
            if (r.ptr == s_.data()) break;
            s_.remove_prefix(static_cast<size_t>(r.ptr - s_.data()));
        }
        if (n < 2 || (braced && !accept(')'))) bad();
        l_.point({v[0], v[1]}, measured_ ? kNaN : v[2]);
    }
    void line(Part kind) {
        list([&] { position(); });
        if (l_.pts.size() > l_.partAt.back()) l_.closePart(kind);
    }
    void polygon() {
        bool first = true;
        list([&] {
            line(first ? Part::Outer : Part::Hole);
            first = false;
        });
    }
    void geometry(std::string w, int depth) {
        if (depth > 16) bad();
        measured_ = false;
        for (const char* suffix : {"ZM", "Z", "M"})
            if (w.size() > 3 && w.ends_with(suffix)) {
                w.resize(w.size() - std::strlen(suffix));
                measured_ = suffix[0] == 'M';
                break;
            }
        space();
        if (!s_.empty() && s_[0] != '(') {
            const std::string_view was = s_;
            const std::string dims = word();
            if (dims == "EMPTY") s_ = was;
            else measured_ = dims == "M";
        }
        if (w == "POINT" || w == "MULTIPOINT") line(Part::Points);
        else if (w == "LINESTRING") line(Part::Line);
        else if (w == "MULTILINESTRING") list([&] { line(Part::Line); });
        else if (w == "POLYGON") polygon();
        else if (w == "MULTIPOLYGON") list([&] { polygon(); });
        else if (w == "GEOMETRYCOLLECTION") list([&] { geometry(word(), depth + 1); });
        else fail("'" + w + "' is not a WKT geometry that is read");
    }

    std::string_view s_;
    Layer& l_;
    bool measured_ = false;
};

}  // namespace

Layer readWkt(std::string_view text) {
    Layer l;
    Wkt w(text, l);
    while (w.feature()) {}
    return l;
}

std::string writeWkt(const Layer& l, size_t f, int digits) {
    const auto put = [&](std::string& out, size_t p) {
        const uint32_t a = l.partAt[p], b = l.partAt[p + 1];
        out += '(';
        for (uint32_t i = a; i < b + (l.kinds[p] >= Part::Outer ? 1u : 0u); ++i) {
            const uint32_t k = i == b ? a : i;
            if (i != a) out += ", ";
            putNumber(out, l.pts[k].x, digits);
            out += ' ';
            putNumber(out, l.pts[k].y, digits);
        }
        out += ')';
    };
    std::string point, line, area;
    size_t lines = 0, areas = 0, points = 0;
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
        if (l.kinds[p] == Part::Points) {
            points += l.part(p).size();
            std::string s;
            put(s, p);
            point += (point.empty() ? "" : ", ") + s.substr(1, s.size() - 2);
        } else if (l.kinds[p] == Part::Line) {
            if (lines++) line += ", ";
            put(line, p);
        } else {
            if (l.kinds[p] == Part::Outer) area += areas++ ? "), (" : "(";
            else area += ", ";
            put(area, p);
        }
    }
    std::vector<std::string> out;
    if (points) out.push_back((points > 1 ? "MULTIPOINT (" : "POINT (") + point + ")");
    if (lines) out.push_back(lines > 1 ? "MULTILINESTRING (" + line + ")" : "LINESTRING " + line);
    if (areas) out.push_back(areas > 1 ? "MULTIPOLYGON (" + area + "))" : "POLYGON " + area + ")");
    if (out.empty()) return "GEOMETRYCOLLECTION EMPTY";
    if (out.size() == 1) return out[0];
    std::string all = "GEOMETRYCOLLECTION (";
    for (size_t i = 0; i < out.size(); ++i) all += (i ? ", " : "") + out[i];
    return all + ")";
}

// ---- WKB ---------------------------------------------------------------------------

namespace {

class Wkb {
public:
    Wkb(View b, Layer& l) : b_(b), l_(l) {}
    bool more() const { return at_ < b_.size(); }

    void geometry(int depth) {
        if (depth > 16) fail("the WKB is nested too deeply");
        need(5);
        little_ = b_[at_++] == 1;
        uint32_t t = u32();
        const bool ez = t & 0x80000000u, em = t & 0x40000000u;
        if (t & 0x20000000u) l_.epsg = static_cast<int>(u32());
        t &= 0x0FFFFFFFu;
        const uint32_t dims = t / 1000;
        z_ = ez || dims == 1 || dims == 3;
        m_ = em || dims == 2 || dims == 3;
        t %= 1000;
        if (t == 1) {
            const Pt p = position();
            if (std::isnan(p.x)) l_.pts.pop_back(), l_.z.resize(l_.z.empty() ? 0 : l_.pts.size());  // an empty point
            else l_.closePart(Part::Points);
        } else if (t == 2) line(Part::Line);
        else if (t == 3) {
            const uint32_t n = u32();
            for (uint32_t i = 0; i < n; ++i) line(i ? Part::Hole : Part::Outer);
        } else if (t >= 4 && t <= 7) {
            const uint32_t n = u32();
            for (uint32_t i = 0; i < n; ++i) geometry(depth + 1);
        } else fail("the WKB has a geometry of type " + std::to_string(t) + ", which is not read");
    }

private:
    void need(uint64_t n) const {
        if (b_.size() - at_ < n) fail("the WKB is cut short");
    }
    uint64_t bits(size_t n) {
        need(n);
        uint64_t v = 0;
        for (size_t i = 0; i < n; ++i) v |= uint64_t{b_[at_ + i]} << (8 * (little_ ? i : n - 1 - i));
        at_ += n;
        return v;
    }
    uint32_t u32() { return static_cast<uint32_t>(bits(4)); }
    double f64() { return std::bit_cast<double>(bits(8)); }
    Pt position() {
        const double x = f64(), y = f64(), z = z_ ? f64() : kNaN;
        if (m_) f64();
        l_.point({x, y}, z);
        return {x, y};
    }
    void line(Part kind) {
        const uint32_t n = u32();
        need(uint64_t{n} * (16 + 8 * z_ + 8 * m_));
        for (uint32_t i = 0; i < n; ++i) position();
        l_.closePart(kind);
    }

    View b_;
    Layer& l_;
    size_t at_ = 0;
    bool little_ = true, z_ = false, m_ = false;
};

void put32(Bytes& out, uint32_t v) {
    for (int i = 0; i < 32; i += 8) out.push_back(static_cast<uint8_t>(v >> i));
}
void putPt(Bytes& out, Pt p) {
    for (const double d : {p.x, p.y}) {
        const auto v = std::bit_cast<uint64_t>(d);
        for (int i = 0; i < 64; i += 8) out.push_back(static_cast<uint8_t>(v >> i));
    }
}

}  // namespace

Layer readWkb(View bytes) {
    Layer l;
    Wkb w(bytes, l);
    while (w.more()) {
        w.geometry(0);
        l.closeFeature();
    }
    return l;
}

void writeWkb(Bytes& out, const Layer& l, size_t f) {
    const std::string type = l.type(f);
    const auto head = [&](uint32_t t) {
        out.push_back(1);
        put32(out, t);
    };
    const auto line = [&](size_t p) {
        const auto r = l.part(p);
        const bool ring = l.kinds[p] >= Part::Outer;
        put32(out, static_cast<uint32_t>(r.size() + ring));
        for (const Pt& q : r) putPt(out, q);
        if (ring) putPt(out, r[0]);
    };
    uint32_t members = 0;
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p)
        members += l.kinds[p] == Part::Points ? static_cast<uint32_t>(l.part(p).size()) : l.kinds[p] != Part::Hole;
    const bool many = type.empty() || type == "GeometryCollection" || type.starts_with("Multi");
    if (many) {
        head(type == "MultiPoint" ? 4 : type == "MultiLineString" ? 5 : type == "MultiPolygon" ? 6 : 7);
        put32(out, members);
    }
    for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
        if (l.kinds[p] == Part::Points) {
            for (const Pt& q : l.part(p)) head(1), putPt(out, q);
        } else if (l.kinds[p] == Part::Line) {
            head(2);
            line(p);
        } else if (l.kinds[p] == Part::Outer) {
            size_t end = p + 1;
            while (end < l.endPart(f) && l.kinds[end] == Part::Hole) ++end;
            head(3);
            put32(out, static_cast<uint32_t>(end - p));
            for (size_t k = p; k < end; ++k) line(k);
        }
    }
}

}  // namespace bro::geo
