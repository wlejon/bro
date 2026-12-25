#include "geo/features.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace bro::geo {

Box Layer::box(size_t f) const {
    Box b;
    for (uint32_t i = partAt[featAt[f]]; i < partAt[featAt[f + 1]]; ++i) b.add(pts[i]);
    return b;
}

Box Layer::box() const {
    Box b;
    for (const Pt& p : pts) b.add(p);
    return b;
}

const char* Layer::type(size_t f) const {
    size_t points = 0, lines = 0, areas = 0;
    for (size_t p = firstPart(f); p < endPart(f); ++p) {
        if (kinds[p] == Part::Points) points += part(p).size();
        else if (kinds[p] == Part::Line) ++lines;
        else if (kinds[p] == Part::Outer) ++areas;
    }
    if (!points && !lines && !areas) return "";
    if ((points != 0) + (lines != 0) + (areas != 0) > 1) return "GeometryCollection";
    if (points) return points > 1 ? "MultiPoint" : "Point";
    if (lines) return lines > 1 ? "MultiLineString" : "LineString";
    return areas > 1 ? "MultiPolygon" : "Polygon";
}

const Column* Layer::find(std::string_view column) const {
    for (const Column& c : cols)
        if (c.name == column) return &c;
    return nullptr;
}

size_t Layer::bytes() const {
    size_t n = pts.size() * sizeof(Pt) + z.size() * 8 + partAt.size() * 5 + featAt.size() * 4;
    for (const Column& c : cols) n += c.bytes();
    return n;
}

void Layer::point(Pt p, double zv) {
    if (pts.size() >= 0xFFFFFFF0u) fail("a layer holds up to 4 billion vertices");
    if (!std::isnan(zv) || !z.empty()) {
        z.resize(pts.size(), kNaN);
        z.push_back(zv);
    }
    pts.push_back(p);
}

bool Layer::closePart(Part kind) {
    const size_t from = partAt.back();
    const bool ring = kind >= Part::Outer;
    if (ring)
        while (pts.size() > from + 1 && pts.back() == pts[from]) {
            pts.pop_back();
            if (!z.empty()) z.pop_back();
        }
    const size_t least = ring ? 3 : kind == Part::Line ? 2 : 1;
    if (pts.size() - from < least) {
        pts.resize(from);
        if (!z.empty()) z.resize(from);
        return false;
    }
    partAt.push_back(static_cast<uint32_t>(pts.size()));
    kinds.push_back(kind);
    return true;
}

Column& Layer::column(std::string_view name) {
    if (cursor_ < cols.size() && cols[cursor_].name == name) return cols[cursor_++];
    for (size_t i = 0; i < cols.size(); ++i)
        if (cols[i].name == name) {
            cursor_ = i + 1;
            return cols[i];
        }
    cols.emplace_back();
    cols.back().name = std::string(name);
    cursor_ = cols.size();
    return cols.back();
}

void Layer::cell(std::string_view name, const Cell& c) {
    Column& col = column(name);
    if (col.size() > size()) {
        col.set(size(), c);  // named twice: the last one stands
        return;
    }
    col.pad(size());
    col.push(c);
}

bool Layer::hasCell(std::string_view column) const {
    const Column* c = find(column);
    return c && c->size() > size() && c->kind(size()) != Cell::Null;
}

void Layer::closeFeature() {
    featAt.push_back(static_cast<uint32_t>(kinds.size()));
    for (Column& c : cols) c.pad(size());
    cursor_ = 0;
}

Layer Layer::shell() const {
    Layer out;
    out.name = name;
    out.epsg = epsg;
    for (const Column& c : cols) {
        out.cols.emplace_back();
        out.cols.back().name = c.name;
    }
    return out;
}

void Layer::copyPart(const Layer& from, size_t p) {
    for (uint32_t i = from.partAt[p]; i < from.partAt[p + 1]; ++i) point(from.pts[i], from.z.empty() ? kNaN : from.z[i]);
    closePart(from.kinds[p]);
}

void Layer::copyCells(const Layer& from, size_t f, const std::string& prefix) {
    for (const Column& c : from.cols)
        if (c.kind(f) != Cell::Null) cell(prefix.empty() ? c.name : prefix + c.name, c.at(f));
}

void Layer::copyFeature(const Layer& from, size_t f) {
    for (size_t p = from.firstPart(f); p < from.endPart(f); ++p) copyPart(from, p);
    copyCells(from, f);
    closeFeature();
}

Layer Layer::select(std::span<const uint32_t> features) const {
    Layer out = shell();
    for (const uint32_t f : features) {
        if (f >= size()) fail("there is no feature " + std::to_string(f));
        out.copyFeature(*this, f);
    }
    return out;
}

double ringArea(std::span<const Pt> r) {
    if (r.empty()) return 0;
    const Pt o = r[0];  // near zero, so that far coordinates cost no precision
    double sum = 0;
    for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++)
        sum += (r[j].x - o.x) * (r[i].y - o.y) - (r[i].x - o.x) * (r[j].y - o.y);
    return sum / 2;
}

bool ringHolds(std::span<const Pt> r, Pt p) {
    bool in = false;
    for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++)
        if ((r[i].y > p.y) != (r[j].y > p.y) &&
            p.x < (r[j].x - r[i].x) * (p.y - r[i].y) / (r[j].y - r[i].y) + r[i].x)
            in = !in;
    return in;
}

bool featureHolds(const Layer& l, size_t f, Pt p) {
    bool in = false;
    for (size_t k = l.firstPart(f); k < l.endPart(f); ++k) {
        if (l.kinds[k] == Part::Outer) {
            if (in) return true;
            in = ringHolds(l.part(k), p);
        } else if (l.kinds[k] == Part::Hole && in && ringHolds(l.part(k), p)) {
            in = false;
        }
    }
    return in;
}

void nestRings(Layer& out, std::vector<std::vector<Pt>> rings) {
    struct Outline {
        size_t ring;
        double area;
        Box box;
        std::vector<size_t> holes;
    };
    std::vector<Outline> outer;
    std::vector<size_t> inner;
    const auto boxOf = [](const std::vector<Pt>& r) {
        Box b;
        for (const Pt& p : r) b.add(p);
        return b;
    };
    for (size_t i = 0; i < rings.size(); ++i) {
        const double a = ringArea(rings[i]);
        if (a > 0) outer.push_back({i, a, boxOf(rings[i]), {}});
        else if (a < 0) inner.push_back(i);
    }
    std::vector<size_t> bySize(outer.size());
    for (size_t i = 0; i < bySize.size(); ++i) bySize[i] = i;
    std::sort(bySize.begin(), bySize.end(), [&](size_t a, size_t b) { return outer[a].area < outer[b].area; });
    for (const size_t h : inner) {
        const auto& ring = rings[h];
        const Box hb = boxOf(ring);
        for (const size_t o : bySize) {
            const Box& ob = outer[o].box;
            if (hb.x0 < ob.x0 || hb.x1 > ob.x1 || hb.y0 < ob.y0 || hb.y1 > ob.y1) continue;
            // A hole may touch its outline at vertices: most of its edges' middles
            // are then still inside.
            size_t in = 0, tried = 0;
            const size_t step = std::max<size_t>(1, ring.size() / 5);
            for (size_t i = 0; i < ring.size(); i += step, ++tried) {
                const Pt a = ring[i], b = ring[(i + 1) % ring.size()];
                in += ringHolds(rings[outer[o].ring], {(a.x + b.x) / 2, (a.y + b.y) / 2});
            }
            if (in * 2 > tried) {
                outer[o].holes.push_back(h);
                break;
            }
        }
    }
    for (const Outline& o : outer) {
        out.add(Part::Outer, rings[o.ring]);
        for (const size_t h : o.holes) out.add(Part::Hole, rings[h]);
    }
}

void putNumber(std::string& out, double v, int digits) {
    if (!std::isfinite(v)) {
        out += '0';
        return;
    }
    char buf[400];
    if (digits < 0) {
        int n = std::snprintf(buf, sizeof buf, "%.15g", v);
        if (std::strtod(buf, nullptr) != v) n = std::snprintf(buf, sizeof buf, "%.17g", v);
        out.append(buf, static_cast<size_t>(n));
        return;
    }
    int n = std::snprintf(buf, sizeof buf, "%.*f", std::min(digits, 17), v);
    if (digits > 0) {
        while (n > 1 && buf[n - 1] == '0') --n;
        if (buf[n - 1] == '.') --n;
    }
    if (n == 2 && buf[0] == '-' && buf[1] == '0') out += '0';
    else out.append(buf, static_cast<size_t>(n));
}

}  // namespace bro::geo
