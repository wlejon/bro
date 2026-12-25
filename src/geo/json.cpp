// GeoJSON and TopoJSON. GeoJSON is read in one pass straight into the layer, as
// its files are often hundreds of megabytes of coordinates.

#include "geo/formats.h"
#include "geo/topology.h"
#include "util/from_chars.h"
#include "util/json_in.h"
#include "util/json_out.h"

#include <algorithm>
#include <charconv>

namespace bro::geo {

namespace {

class Json {
public:
    explicit Json(std::string_view s) : s_(s) {
        if (s_.starts_with("\xEF\xBB\xBF")) at_ = 3;
    }

    bool more() {
        space();
        return at_ < s_.size();
    }
    char peek() {
        space();
        return at_ < s_.size() ? s_[at_] : '\0';
    }
    bool accept(char c) {
        if (peek() != c) return false;
        ++at_;
        return true;
    }
    void expect(char c) {
        if (!accept(c)) bad(std::string("'") + c + "' is missing");
    }
    [[noreturn]] void bad(const std::string& why) const { fail("the JSON is damaged at byte " + std::to_string(at_) + ": " + why); }

    double number() {
        space();
        if (at_ < s_.size() && s_[at_] == '+') ++at_;
        double v = 0;
        const auto r = util::from_chars(s_.data() + at_, s_.data() + s_.size(), v);
        if (r.ec == std::errc::invalid_argument) bad("a number is missing");
        at_ = static_cast<size_t>(r.ptr - s_.data());
        return v;
    }

    std::string string() {
        expect('"');
        std::string out;
        while (true) {
            const size_t end = s_.find_first_of("\"\\", at_);
            if (end == std::string_view::npos) bad("a string does not end");
            out.append(s_.substr(at_, end - at_));
            at_ = end + 1;
            if (s_[end] == '"') return out;
            if (at_ >= s_.size()) bad("a string does not end");
            const char c = s_[at_++];
            switch (c) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': unicode(out); break;
                default: out += c;
            }
        }
    }

    /// Passes over a value, whatever it is, and answers its text.
    std::string_view raw() {
        space();
        const size_t from = at_;
        size_t depth = 0;
        do {
            const char c = peek();
            if (c == '"') string();
            else if (c == '{' || c == '[') ++depth, ++at_;
            else if ((c == '}' || c == ']') && depth) --depth, ++at_;
            else if ((c == ',' || c == ':') && depth) ++at_;
            else {
                const size_t end = std::min(s_.find_first_of(",]} \t\r\n", at_), s_.size());
                if (end == at_) bad("a value is missing");
                at_ = end;
            }
        } while (depth);
        return s_.substr(from, at_ - from);
    }

    template <class F>
    void object(F&& each) {
        expect('{');
        if (accept('}')) return;
        do {
            const std::string key = string();
            expect(':');
            each(key);
        } while (accept(','));
        expect('}');
    }
    template <class F>
    void array(F&& each) {
        expect('[');
        if (accept(']')) return;
        do each();
        while (accept(','));
        expect(']');
    }

private:
    void space() {
        while (at_ < s_.size() && static_cast<unsigned char>(s_[at_]) <= ' ') ++at_;
    }
    uint32_t hex4() {
        uint32_t v = 0;
        if (at_ + 4 > s_.size() || std::from_chars(s_.data() + at_, s_.data() + at_ + 4, v, 16).ptr != s_.data() + at_ + 4)
            bad("\\u needs four hexadecimal digits");
        at_ += 4;
        return v;
    }
    void unicode(std::string& out) {
        uint32_t c = hex4();
        if (c >= 0xD800 && c < 0xDC00 && s_.substr(at_).starts_with("\\u")) {
            at_ += 2;
            const uint32_t low = hex4();
            c = low >= 0xDC00 && low < 0xE000 ? 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00) : 0xFFFD;
        } else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) (out += static_cast<char>(0xC0 | (c >> 6))) += static_cast<char>(0x80 | (c & 63));
        else {
            if (c < 0x10000) out += static_cast<char>(0xE0 | (c >> 12));
            else (out += static_cast<char>(0xF0 | (c >> 18))) += static_cast<char>(0x80 | ((c >> 12) & 63));
            (out += static_cast<char>(0x80 | ((c >> 6) & 63))) += static_cast<char>(0x80 | (c & 63));
        }
    }

    std::string_view s_;
    size_t at_ = 0;
};

// Coordinates before it is known what they are of (the type may follow them).
struct Coords {
    std::vector<Pt> pts;
    std::vector<double> z;
    std::vector<size_t> lines;     // where each list of positions ends in pts
    std::vector<size_t> polygons;  // where each list of those ends in lines
};

int readCoords(Json& j, Coords& c, int depth) {
    if (depth > 5) j.bad("coordinates are nested too deeply");
    if (j.peek() == 'n') return j.raw(), 0;
    j.expect('[');
    if (j.accept(']')) return 0;
    if (j.peek() != '[' && j.peek() != 'n') {
        double v[3] = {0, 0, kNaN};
        int n = 0;
        do {
            const double d = j.number();
            if (n < 3) v[n] = d;
            ++n;
        } while (j.accept(','));
        j.expect(']');
        if (n < 2) j.bad("a position needs two numbers");
        c.pts.push_back({v[0], v[1]});
        c.z.push_back(v[2]);
        return 1;
    }
    int level = 0;
    do level = std::max(level, readCoords(j, c, depth + 1));
    while (j.accept(','));
    j.expect(']');
    if (level == 1) c.lines.push_back(c.pts.size());
    if (level == 2) c.polygons.push_back(c.lines.size());
    return level + 1;
}

void addCoords(Layer& l, const std::string& type, const Coords& c) {
    const auto put = [&](size_t from, size_t to, Part kind) {
        for (size_t i = from; i < to; ++i) l.point(c.pts[i], c.z[i]);
        return l.closePart(kind);
    };
    if (type == "Point" || type == "MultiPoint") {
        if (!c.pts.empty()) put(0, c.pts.size(), Part::Points);
        return;
    }
    const bool lines = type == "LineString" || type == "MultiLineString";
    if (!lines && type != "Polygon" && type != "MultiPolygon") return;
    size_t from = 0, line = 0;
    for (size_t p = 0; p < std::max<size_t>(1, c.polygons.size()); ++p) {
        const size_t end = p < c.polygons.size() ? c.polygons[p] : c.lines.size();
        bool outline = false;
        for (bool first = true; line < end; ++line, first = false) {
            const size_t to = c.lines[line];
            if (lines) put(from, to, Part::Line);
            else if (first) outline = put(from, to, Part::Outer);
            else if (outline) put(from, to, Part::Hole);
            from = to;
        }
    }
}

Cell readCell(Json& j) {
    const char c = j.peek();
    if (c == '"') return Cell::string(j.string());
    if (c == '{' || c == '[') return Cell::json(std::string(j.raw()));
    if (c == 't' || c == 'f') return j.raw(), Cell::boolean(c == 't');
    if (c == 'n') return j.raw(), Cell{};
    return Cell::number(j.number());
}

// Any of GeoJSON's objects: which one is known only when its `type` has come.
// `depth` is 0 for what is a feature of its own.
void readObject(Json& j, Layer& l, int depth, int nested = 0) {
    if (++nested > 32) j.bad("objects are nested too deeply");
    std::string type;
    Coords coords;
    Cell id;
    j.object([&](const std::string& key) {
        if (key == "type") type = j.peek() == '"' ? j.string() : (j.raw(), std::string());
        else if (key == "coordinates") readCoords(j, coords, 0);
        else if (key == "geometry" && j.peek() == '{') readObject(j, l, depth + 1, nested);
        else if ((key == "features" || key == "geometries") && j.peek() == '[')
            j.array([&] {
                if (j.peek() == 'n') j.raw();
                else readObject(j, l, key == "features" ? 0 : depth + 1, nested);
            });
        else if (key == "properties" && j.peek() == '{') j.object([&](const std::string& name) {
            const Cell c = readCell(j);
            l.cell(name, c);
        });
        else if (key == "id") id = readCell(j);
        else if (key == "name" && depth == 0 && j.peek() == '"') l.name = j.string();
        else if (key == "crs") {
            const std::string_view crs = j.raw();
            const size_t at = crs.rfind(':');
            const size_t digit = at == std::string_view::npos ? at : crs.find_first_of("0123456789", at);
            int code = 0;
            if (crs.find("EPSG") != std::string_view::npos && digit != std::string_view::npos)
                std::from_chars(crs.data() + digit, crs.data() + crs.size(), code);
            if (code) l.epsg = code;
        } else j.raw();
    });
    addCoords(l, type, coords);
    if (depth || type == "FeatureCollection") return;
    if (type.empty() || type == "Topology") fail(type.empty() ? "it is not GeoJSON: an object has no type" : "it is TopoJSON");
    if (id.kind != Cell::Null && !l.hasCell("id")) l.cell("id", id);
    l.closeFeature();
}

}  // namespace

Layer readGeoJson(std::string_view text) {
    Json j(text);
    Layer l;
    if (j.peek() != '{') j.bad("GeoJSON is an object");
    while (j.more()) readObject(j, l, 0);
    return l;
}

// ---- writing ---------------------------------------------------------------------

void putJson(std::string& out, const Cell& c) {
    switch (c.kind) {
        case Cell::Null: out += "null"; break;
        case Cell::Number: std::isfinite(c.num) ? putNumber(out, c.num, -1) : void(out += "null"); break;
        case Cell::Bool: out += c.num != 0 ? "true" : "false"; break;
        case Cell::Text: out += util::JsonOut::quoted(c.text); break;
        case Cell::Json: out += c.text; break;
    }
}

void putGeometry(std::string& out, const Layer& l, size_t f, int digits) {
    const std::string type = l.type(f);
    if (type.empty()) {
        out += "null";
        return;
    }
    const auto position = [&](uint32_t i) {
        out += '[';
        putNumber(out, l.pts[i].x, digits);
        out += ',';
        putNumber(out, l.pts[i].y, digits);
        if (!l.z.empty() && !std::isnan(l.z[i])) {
            out += ',';
            putNumber(out, l.z[i], digits < 0 ? digits : std::min(digits, 3));
        }
        out += ']';
    };
    const auto line = [&](size_t p) {
        const uint32_t a = l.partAt[p], b = l.partAt[p + 1];
        const bool ring = l.kinds[p] >= Part::Outer;
        // Outlines run counterclockwise and holes clockwise (RFC 7946).
        const bool turn = ring && (ringArea(l.part(p)) > 0) != (l.kinds[p] == Part::Outer);
        out += '[';
        for (uint32_t i = a; i < b; ++i) {
            if (i != a) out += ',';
            position(turn ? a + b - 1 - i : i);
        }
        if (ring) {
            out += ',';
            position(turn ? b - 1 : a);
        }
        out += ']';
    };
    // The parts [p, end) as one geometry of a kind.
    const auto geometry = [&](const std::string& t, size_t p, size_t end) {
        out += "{\"type\":\"" + t + "\",\"coordinates\":";
        const bool multi = t.starts_with("Multi");
        if (t == "Point") position(l.partAt[p]);
        else if (t == "LineString") line(p);
        else {
            out += '[';
            for (size_t k = p; k < end; ++k) {
                if (t == "MultiPoint") {
                    for (uint32_t i = l.partAt[k]; i < l.partAt[k + 1]; ++i) {
                        if (out.back() != '[') out += ',';
                        position(i);
                    }
                    continue;
                }
                const bool outline = l.kinds[k] == Part::Outer;
                if (k != p) out += multi && outline ? "],[" : ",";
                else if (multi && outline) out += '[';
                line(k);
            }
            if (t == "MultiPolygon") out += ']';
            out += ']';
        }
        out += '}';
    };
    if (type != "GeometryCollection") return geometry(type, l.firstPart(f), l.endPart(f));
    out += "{\"type\":\"GeometryCollection\",\"geometries\":[";
    for (size_t p = l.firstPart(f), end = p; p < l.endPart(f); p = end) {
        end = p + 1;
        if (l.kinds[p] >= Part::Outer)
            while (end < l.endPart(f) && l.kinds[end] == Part::Hole) ++end;
        if (p != l.firstPart(f)) out += ',';
        geometry(l.kinds[p] == Part::Line ? "LineString" : l.kinds[p] != Part::Points ? "Polygon"
                 : l.part(p).size() > 1 ? "MultiPoint" : "Point", p, end);
    }
    out += "]}";
}

namespace {

void putProperties(std::string& out, const Layer& l, size_t f) {
    out += '{';
    bool first = true;
    for (const Column& c : l.cols) {
        if (c.kind(f) == Cell::Null) continue;
        if (!first) out += ',';
        first = false;
        out += util::JsonOut::quoted(c.name);
        out += ':';
        putJson(out, c.at(f));
    }
    out += '}';
}

}  // namespace

std::string writeGeoJson(const Layer& l, int digits) {
    std::string out = "{\"type\":\"FeatureCollection\",";
    if (!l.name.empty()) out += "\"name\":" + util::JsonOut::quoted(l.name) + ",";
    if (l.epsg && l.epsg != 4326)
        out += "\"crs\":{\"type\":\"name\",\"properties\":{\"name\":\"urn:ogc:def:crs:EPSG::" + std::to_string(l.epsg) + "\"}},";
    out += "\"features\":[";
    for (size_t f = 0; f < l.size(); ++f) {
        out += f ? ",\n{\"type\":\"Feature\",\"properties\":" : "\n{\"type\":\"Feature\",\"properties\":";
        putProperties(out, l, f);
        out += ",\"geometry\":";
        putGeometry(out, l, f, digits);
        out += '}';
    }
    return out += "\n]}\n";
}

// ---- TopoJSON ----------------------------------------------------------------------

namespace {

struct TopoReader {
    std::vector<std::vector<Pt>> arcs;
    double sx = 1, sy = 1, tx = 0, ty = 0;

    void appendArc(Layer& l, double ref, bool first) const {
        const bool back = ref < 0;
        const double at = back ? -ref - 1 : ref;
        if (!(at >= 0 && at < static_cast<double>(arcs.size()))) fail("the TopoJSON names an arc it has not");
        const auto& a = arcs[static_cast<size_t>(at)];
        for (size_t i = first ? 0 : 1; i < a.size(); ++i) l.point(back ? a[a.size() - 1 - i] : a[i]);
    }
    bool run(Layer& l, const util::JsonValue& refs, Part kind) const {
        for (size_t i = 0; i < refs.array.size(); ++i) appendArc(l, refs.array[i].number, i == 0);
        return l.closePart(kind);
    }
    void polygon(Layer& l, const util::JsonValue& rings) const {
        bool outline = false;
        for (size_t i = 0; i < rings.array.size(); ++i)
            if (i == 0) outline = run(l, rings.array[i], Part::Outer);
            else if (outline) run(l, rings.array[i], Part::Hole);
    }
    void position(Layer& l, const util::JsonValue& p) const {
        if (p.array.size() >= 2) l.point({p.array[0].number * sx + tx, p.array[1].number * sy + ty});
    }
    void geometry(Layer& l, const util::JsonValue& g, int depth) const {
        const std::string& type = g.get("type").string;
        const util::JsonValue& refs = g.get("arcs");
        if (type == "GeometryCollection") {
            for (const auto& each : g.get("geometries").array)
                if (depth == 0) feature(l, each, 1);
                else geometry(l, each, depth + 1);
            return;
        }
        if (type == "Point") position(l, g.get("coordinates")), l.closePart(Part::Points);
        else if (type == "MultiPoint") {
            for (const auto& p : g.get("coordinates").array) position(l, p);
            l.closePart(Part::Points);
        } else if (type == "LineString") run(l, refs, Part::Line);
        else if (type == "MultiLineString") for (const auto& r : refs.array) run(l, r, Part::Line);
        else if (type == "Polygon") polygon(l, refs);
        else if (type == "MultiPolygon") for (const auto& p : refs.array) polygon(l, p);
    }
    void feature(Layer& l, const util::JsonValue& g, int depth) const {
        geometry(l, g, depth);
        for (const auto& [name, v] : g.get("properties").object) {
            using T = util::JsonValue::Type;
            if (v.type == T::Number) l.cell(name, Cell::number(v.number));
            else if (v.type == T::String) l.cell(name, Cell::string(v.string));
            else if (v.type == T::Bool) l.cell(name, Cell::boolean(v.boolean));
        }
        const util::JsonValue& id = g.get("id");
        if (!l.hasCell("id") && (id.isString() || id.isNumber()))
            l.cell("id", id.isString() ? Cell::string(id.string) : Cell::number(id.number));
        l.closeFeature();
    }
};

}  // namespace

std::vector<Layer> readTopoJson(std::string_view text) {
    Json j(text);
    TopoReader t;
    Coords c;
    bool moved = false;
    util::JsonValue objects;
    std::string err;
    j.object([&](const std::string& key) {
        if (key == "arcs") readCoords(j, c, 0);
        else if (key == "objects") {
            if (!util::parseJson(j.raw(), objects, &err)) fail("the TopoJSON's objects are damaged: " + err);
        } else if (key == "transform") {
            util::JsonValue v;
            if (!util::parseJson(j.raw(), v, &err)) fail("the TopoJSON's transform is damaged: " + err);
            const auto &s = v.get("scale").array, &d = v.get("translate").array;
            if (s.size() < 2 || d.size() < 2) fail("the TopoJSON's transform is not complete");
            t.sx = s[0].number, t.sy = s[1].number, t.tx = d[0].number, t.ty = d[1].number;
            moved = true;
        } else j.raw();
    });
    size_t from = 0;
    for (const size_t to : c.lines) {
        auto& arc = t.arcs.emplace_back(c.pts.begin() + static_cast<std::ptrdiff_t>(from), c.pts.begin() + static_cast<std::ptrdiff_t>(to));
        from = to;
        if (!moved) continue;
        double x = 0, y = 0;
        for (Pt& p : arc) {
            x += p.x, y += p.y;
            p = {x * t.sx + t.tx, y * t.sy + t.ty};
        }
    }
    std::vector<Layer> out;
    for (const auto& [name, g] : objects.object) {
        Layer l;
        l.name = name;
        if (g.get("type").string == "GeometryCollection") t.geometry(l, g, 0);
        else t.feature(l, g, 1);
        out.push_back(std::move(l));
    }
    if (out.empty()) fail("the TopoJSON has no objects");
    return out;
}

std::string writeTopoJson(std::span<const Layer* const> layers, int grid) {
    // Arcs are found across all layers, which are joined into one for it.
    Layer all;
    for (const Layer* l : layers)
        for (size_t f = 0; f < l->size(); ++f) {
            for (size_t p = l->firstPart(f); p < l->endPart(f); ++p) all.copyPart(*l, p);
            all.closeFeature();
        }
    const Box b = all.box();
    double sx = 1, sy = 1;
    const bool snap = grid > 1 && !b.empty();
    if (snap) {
        sx = b.x1 > b.x0 ? (b.x1 - b.x0) / (grid - 1) : 1;
        sy = b.y1 > b.y0 ? (b.y1 - b.y0) / (grid - 1) : 1;
        for (Pt& p : all.pts) p = {std::round((p.x - b.x0) / sx), std::round((p.y - b.y0) / sy)};
    }
    const Topology t = topologyOf(all);
    std::string out = "{\"type\":\"Topology\",";
    if (snap) {
        out += "\"transform\":{\"scale\":[";
        putNumber(out, sx, -1), out += ',', putNumber(out, sy, -1);
        out += "],\"translate\":[";
        putNumber(out, b.x0, -1), out += ',', putNumber(out, b.y0, -1);
        out += "]},";
    }
    const auto pair = [&](double x, double y) {
        out += '[';
        putNumber(out, x, -1);
        out += ',';
        putNumber(out, y, -1);
        out += ']';
    };
    out += "\"objects\":{";
    size_t feature = 0;
    for (size_t k = 0; k < layers.size(); ++k) {
        const Layer& l = *layers[k];
        if (k) out += ',';
        out += util::JsonOut::quoted(l.name.empty() ? "layer" + (k ? std::to_string(k) : std::string()) : l.name);
        out += ":{\"type\":\"GeometryCollection\",\"geometries\":[";
        for (size_t f = 0; f < l.size(); ++f, ++feature) {
            std::string type = all.type(feature);
            // A mixture keeps what it has most to say with: its areas, or lines.
            if (type == "GeometryCollection") {
                bool area = false;
                for (size_t p = all.firstPart(feature); p < all.endPart(feature); ++p) area = area || all.kinds[p] == Part::Outer;
                type = area ? "MultiPolygon" : "MultiLineString";
            }
            if (f) out += ',';
            out += "{\"type\":" + (type.empty() ? std::string("null") : "\"" + type + "\"") + ",\"properties\":";
            putProperties(out, l, f);
            const bool points = type.ends_with("Point"), multi = type.starts_with("Multi"), area = type.ends_with("Polygon");
            if (points) {
                out += multi ? ",\"coordinates\":[" : ",\"coordinates\":";
                bool first = true;
                for (size_t p = all.firstPart(feature); p < all.endPart(feature); ++p)
                    for (const Pt& q : all.part(p)) {
                        if (!first) out += ',';
                        first = false;
                        pair(q.x, q.y);
                    }
                if (multi) out += ']';
            } else if (!type.empty()) {
                out += ",\"arcs\":";
                if (area || multi) out += '[';
                bool first = true;
                for (size_t p = all.firstPart(feature); p < all.endPart(feature); ++p) {
                    if (all.kinds[p] == Part::Points || (area && all.kinds[p] == Part::Line)) continue;
                    if (area && multi && all.kinds[p] == Part::Outer) out += first ? "[" : "],[";
                    else if (!first) out += ',';
                    first = false;
                    out += '[';
                    for (size_t i = 0; i < t.parts[p].size(); ++i) out += (i ? "," : "") + std::to_string(t.parts[p][i]);
                    out += ']';
                }
                if (area && multi) out += ']';
                if (area || multi) out += ']';
            }
            out += '}';
        }
        out += "]}";
    }
    out += "},\"arcs\":[";
    for (size_t a = 0; a < t.arcs.size(); ++a) {
        out += a ? ",[" : "[";
        Pt last;
        bool any = false;
        for (size_t i = 0; i < t.arcs[a].size(); ++i) {
            const Pt p = t.arcs[a][i];
            if (snap && i && p == last && (i + 1 < t.arcs[a].size() || any)) continue;
            if (i) out += ',', any = true;
            snap && i ? pair(p.x - last.x, p.y - last.y) : pair(p.x, p.y);
            last = p;
        }
        out += ']';
    }
    return out += "]}\n";
}

}  // namespace bro::geo
