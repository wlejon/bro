#include "cad/slice.h"

#include "cad/infill.h"
#include "geo/overlay.h"

#ifdef BRO_CAD_MANIFOLD
#include <manifold/manifold.h>
#endif

#include <charconv>

namespace bro::cad {

namespace {

using geo::Pt;
using geo::Rings;

double area(const Rings& r) {
    double s = 0;
    for (const auto& p : r)
        for (size_t i = 0; i < p.size(); ++i) s += p[i].x * p[(i + 1) % p.size()].y - p[(i + 1) % p.size()].x * p[i].y;
    return s / 2;
}

Rings grown(const Rings& r, double by) {
    if (r.empty()) return {};
    geo::Layer l;
    l.epsg = 0;
    geo::nestRings(l, r);
    l.closeFeature();
    const geo::Layer g = geo::buffer(l, by, 6);
    Rings out;
    for (size_t f = 0; f + 1 < g.featAt.size(); ++f)
        for (auto& k : geo::ringsOf(g, f)) out.push_back(std::move(k));
    return out;
}
Rings both(const Rings& a, const Rings& b) { return a.empty() || b.empty() ? Rings{} : geo::combine(a, b, geo::Op::Intersection); }
Rings less(const Rings& a, const Rings& b) { return a.empty() || b.empty() ? a : geo::combine(a, b, geo::Op::Difference); }
Rings with(const Rings& a, const Rings& b) { return a.empty() ? b : b.empty() ? a : geo::combine(a, b, geo::Op::Union); }
// Without what is narrower than `w`.
Rings opened(const Rings& a, double w) { return both(grown(grown(a, -w / 2), w / 2 + 1e-3), a); }

// The outline of the part, moved by `move`, in the middle of each layer.
#ifdef BRO_CAD_MANIFOLD
std::vector<Rings> cutLayers(const Skin& s, V3 move, size_t count, double height) {
    manifold::MeshGL64 m;
    m.numProp = 3;
    for (const V3& p : s.p) {
        const V3 q = p + move;
        m.vertProperties.insert(m.vertProperties.end(), {q.x, q.y, q.z});
    }
    for (const auto& t : s.tri)
        for (const uint32_t v : t) m.triVerts.push_back(v);
    const manifold::Manifold solid(m);
    if (solid.Status() != manifold::Manifold::Error::NoError) fail("slice: the part's mesh is not closed");
    std::vector<Rings> out(count);
    for (size_t i = 0; i < count; ++i)
        for (const auto& ring : solid.Slice((static_cast<double>(i) + 0.5) * height)) {
            std::vector<Pt> r;
            for (const auto& p : ring) r.push_back({p.x, p.y});
            if (r.size() > 2) out[i].push_back(std::move(r));
        }
    return out;
}
#else
std::vector<Rings> cutLayers(const Skin&, V3, size_t, double) { fail(kNoManifold); }
#endif

// Lines `gap` apart at an angle, within the rings; every other one goes back.
std::vector<std::vector<V2>> hatch(const Rings& r, double angle, double gap) {
    std::vector<std::vector<V2>> out;
    const double c = std::cos(angle), s = std::sin(angle);
    const auto turn = [&](Pt p) { return V2{p.x * c + p.y * s, -p.x * s + p.y * c}; };
    double lo = kInf, hi = -kInf;
    for (const auto& k : r)
        for (const Pt& p : k) lo = std::min(lo, turn(p).y), hi = std::max(hi, turn(p).y);
    if (!(lo < hi) || !(gap > 0)) return out;
    for (double k = std::ceil(lo / gap); k * gap < hi; ++k) {
        const double y = k * gap + 1e-7;
        std::vector<double> x;
        for (const auto& ring : r)
            for (size_t i = 0; i < ring.size(); ++i) {
                const V2 a = turn(ring[i]), b = turn(ring[(i + 1) % ring.size()]);
                if ((a.y > y) != (b.y > y)) x.push_back(a.x + (b.x - a.x) * (y - a.y) / (b.y - a.y));
            }
        std::sort(x.begin(), x.end());
        const bool back = static_cast<int64_t>(k) % 2 != 0;
        std::vector<std::vector<V2>> row;
        for (size_t i = 0; i + 1 < x.size(); i += 2) {
            if (x[i + 1] - x[i] < 0.2) continue;
            const V2 a{x[i] * c - y * s, x[i] * s + y * c}, b{x[i + 1] * c - y * s, x[i + 1] * s + y * c};
            row.push_back(back ? std::vector<V2>{b, a} : std::vector<V2>{a, b});
        }
        if (back) std::reverse(row.begin(), row.end());
        for (auto& l : row) out.push_back(std::move(l));
    }
    return out;
}

class Writer {
public:
    Writer(const SliceOptions& o, Sliced& out) : o_(o), out_(out) {}

    void line(const std::string& s) { out_.gcode += s + "\n"; }
    static std::string num(double v, int digits) {
        char s[48];
        const auto r = std::to_chars(s, s + sizeof s, v, std::chars_format::fixed, digits);
        return std::string(s, r.ptr);
    }
    void layer(int i, double z, double h) {
        layer_ = i;
        h_ = h;
        line(";LAYER:" + std::to_string(i));
        line("G1 Z" + num(z, 3) + " F600");
        out_.stats.seconds += 0.3;
    }
    void lay(Bead bead, std::vector<V2> p, bool closed) {
        if (p.size() < 2) return;
        if (closed) {
            // Begun nearest to where the nozzle is.
            size_t best = 0;
            for (size_t i = 1; i < p.size(); ++i)
                if (len(p[i] - at_) < len(p[best] - at_)) best = i;
            std::rotate(p.begin(), p.begin() + static_cast<std::ptrdiff_t>(best), p.end());
        }
        Path path{bead, layer_, closed, p};
        if (closed) p.push_back(p.front());
        const double far = len(p[0] - at_);
        if (far > 0.05) {
            const bool pull = far > 2 && o_.retract > 0;
            if (pull) line("G1 E-" + num(o_.retract, 3) + " F" + num(o_.retractSpeed * 60, 0));
            line("G0 X" + num(p[0].x, 3) + " Y" + num(p[0].y, 3) + " F" + num(o_.travel * 60, 0));
            if (pull) line("G1 E" + num(o_.retract, 3) + " F" + num(o_.retractSpeed * 60, 0));
            out_.stats.seconds += far / o_.travel + (pull ? 2 * o_.retract / o_.retractSpeed : 0);
        }
        static const char* names[] = {"WALL-OUTER", "WALL-INNER", "SKIN", "FILL", "SUPPORT", "SKIRT"};
        if (bead != last_ || !any_) line(std::string(";TYPE:") + names[static_cast<size_t>(bead)]);
        last_ = bead;
        any_ = true;
        const double speed = layer_ == 0 ? o_.firstSpeed : bead == Bead::Outer ? o_.wallSpeed : o_.speed;
        // A bead with round sides: as wide as it is meant, less the corners.
        const double through = (o_.width - h_) * h_ + kPi * h_ * h_ / 4, feed = through / (kPi * o_.filament * o_.filament / 4);
        std::string f = " F" + num(speed * 60, 0);
        for (size_t i = 1; i < p.size(); ++i) {
            const double l = len(p[i] - p[i - 1]);
            if (l < 1e-4) continue;
            line("G1 X" + num(p[i].x, 3) + " Y" + num(p[i].y, 3) + " E" + num(l * feed, 5) + f);
            f.clear();
            out_.stats.filament += l * feed;
            out_.stats.volume += l * through;
            out_.stats.seconds += l / speed;
        }
        at_ = p.back();
        out_.paths.push_back(std::move(path));
    }
    void rings(Bead bead, const Rings& r) {
        for (const auto& k : r) {
            std::vector<V2> p;
            for (const Pt& q : k) p.push_back({q.x, q.y});
            lay(bead, std::move(p), true);
        }
    }
    void lines(Bead bead, const std::vector<std::vector<V2>>& l) {
        for (const auto& k : l) lay(bead, k, false);
    }
    // Each time the one that begins or ends nearest to where the nozzle is.
    void nearest(Bead bead, std::vector<std::vector<V2>> l) {
        while (!l.empty()) {
            size_t best = 0;
            double far = kInf;
            for (size_t i = 0; i < l.size(); ++i) {
                const double d = std::min(len(l[i].front() - at_), len(l[i].back() - at_));
                if (d < far) far = d, best = i;
            }
            std::vector<V2> p = std::move(l[best]);
            if (best + 1 != l.size()) l[best] = std::move(l.back());
            l.pop_back();
            if (len(p.back() - at_) < len(p.front() - at_)) std::reverse(p.begin(), p.end());
            lay(bead, std::move(p), false);
        }
    }

private:
    const SliceOptions& o_;
    Sliced& out_;
    V2 at_;
    int layer_ = 0;
    double h_ = 0.2;
    Bead last_ = Bead::Outer;
    bool any_ = false;
};

}  // namespace

Sliced slice(const Body& b, const SliceOptions& o) {
    if (!(o.layer > 0.02 && o.width > o.layer && o.nozzle > 0 && o.filament > 0)) fail("slice: the bead must be wider than the layer is high, and both above nothing");
    if (o.walls < 1 || !(o.speed > 0 && o.wallSpeed > 0 && o.firstSpeed > 0 && o.travel > 0 && o.retractSpeed > 0)) fail("slice: there must be a wall or more, and speeds above nothing");
    const Skin s = skin(b, std::min(0.02, 1e-3 * b.scale()));
    Bounds box;
    for (const V3& p : s.p) box.add(p);
    const double tall = box.hi.z - box.lo.z;
    const int layers = static_cast<int>(std::floor(tall / o.layer + 0.5));
    if (layers < 1) fail("slice: the part is lower than one layer");
    if (layers > 20000) fail("slice: the part has more than 20000 layers");
    Sliced out;
    const V3 move{o.x - (box.lo.x + box.hi.x) / 2, o.y - (box.lo.y + box.hi.y) / 2, -box.lo.z};
    if (box.hi.x - box.lo.x > o.bedX || box.hi.y - box.lo.y > o.bedY) out.stats.warnings.push_back("the part is larger than the bed");
    if (tall > o.height) out.stats.warnings.push_back("the part is taller than the printer reaches");

    const auto count = static_cast<size_t>(layers);
    const std::vector<Rings> shape = cutLayers(s, move, count, o.layer);
    std::vector<Rings> inner(count);
    std::vector<std::vector<Rings>> wall(count);
    for (size_t i = 0; i < count; ++i) {
        Rings now = shape[i];
        for (int w = 0; w < o.walls && !now.empty(); ++w) {
            now = grown(shape[i], -o.width * (w + 0.5));
            if (!now.empty()) wall[i].push_back(now);
        }
        inner[i] = grown(shape[i], -o.width * (o.walls - 0.15));
        if (wall[i].empty() && std::abs(area(shape[i])) > 0.05 && out.stats.warnings.size() < 8)
            out.stats.warnings.push_back("at height " + Writer::num((static_cast<double>(i) + 0.5) * o.layer, 2) + " the part is thinner than one bead and is left out");
    }

    // Held up from the bed or the part: what hangs, on every layer below it.
    std::vector<Rings> under(count);
    if (o.supports) {
        const double reach = o.layer * std::tan(o.supportAngle);
        Rings carried;
        for (size_t i = count - 1; i-- > 0;) {
            const Rings hang = opened(less(shape[i + 1], grown(shape[i], std::max(reach, 0.01))), 0.3);
            carried = less(with(carried, hang), shape[i]);
            const bool gap = i + 1 < count && !both(carried, hang).empty();
            under[i] = less(carried, grown(shape[i], o.supportGap));
            // One layer free under what is held, so that it comes off.
            if (gap) under[i] = less(under[i], grown(hang, 0.05));
        }
    }

    Writer w(o, out);
    w.line("; bro.cad");
    w.line("; layer " + Writer::num(o.layer, 3) + " bead " + Writer::num(o.width, 3) + " walls " + std::to_string(o.walls) + " infill " + Writer::num(o.infill * 100, 0) + "%");
    w.line("M140 S" + Writer::num(o.bed, 0));
    w.line("M104 S" + Writer::num(o.hot, 0));
    w.line("M190 S" + Writer::num(o.bed, 0));
    w.line("M109 S" + Writer::num(o.hot, 0));
    w.line("G28");
    w.line("G90");
    w.line("M83");
    w.line("G92 E0");
    w.line("M107");
    for (size_t i = 0; i < count; ++i) {
        w.layer(static_cast<int>(i), (static_cast<double>(i) + 1) * o.layer, o.layer);
        if (i == 1 && o.fan > 0) w.line("M106 S" + std::to_string(std::clamp(o.fan, 0, 255)));
        if (i == 0)
            for (int k = o.skirt; k > 0; --k) {
                Rings r = grown(with(shape[0], under[0]), 4 + k * o.width);
                std::erase_if(r, [](const std::vector<Pt>& p) { return area({p}) < 0; });
                w.rings(Bead::Skirt, r);
            }
        // What is solid here: whatever is not covered by as many layers above and
        // below as the top and the bottom have.
        Rings covered = inner[i];
        for (int k = 1; k <= std::max(o.top, o.bottom) && !covered.empty(); ++k) {
            if (k <= o.top) covered = i + static_cast<size_t>(k) < count ? both(covered, shape[i + static_cast<size_t>(k)]) : Rings{};
            if (k <= o.bottom) covered = i >= static_cast<size_t>(k) ? both(covered, shape[i - static_cast<size_t>(k)]) : Rings{};
        }
        if (o.infill >= 0.99) covered.clear();
        Rings solidPart = opened(less(inner[i], covered), o.width);
        // Solid a little way into the filling, to hold on to it.
        solidPart = both(grown(solidPart, 2 * o.width), inner[i]);
        const Rings sparse = less(inner[i], solidPart);
        for (size_t k = wall[i].size(); k-- > 1;) w.rings(Bead::Inner, wall[i][k]);
        if (!wall[i].empty()) w.rings(Bead::Outer, wall[i][0]);
        const double way = i % 2 ? kPi / 4 : -kPi / 4;
        w.lines(Bead::Solid, hatch(solidPart, way, o.width));
        if (o.infill > 0 && o.pattern == Pattern::Concentric) {
            const double gap = o.width / std::min(o.infill, 1.0);
            for (Rings r = grown(sparse, -gap / 2); !r.empty(); r = grown(r, -gap)) w.rings(Bead::Sparse, r);
        } else if (o.infill > 0) {
            // The beads that join the ends lie beside the wall, not on it.
            w.nearest(Bead::Sparse, infill(grown(sparse, -0.35 * o.width), o.pattern, o.infill, o.width, static_cast<int>(i), (static_cast<double>(i) + 0.5) * o.layer));
        }
        if (!under[i].empty()) w.lines(Bead::Support, hatch(under[i], 0, i == 0 ? 2 * o.width : 5 * o.width));
    }
    w.line("M107");
    w.line("G1 E-2 F1800");
    w.line("G91");
    w.line("G1 Z10 F600");
    w.line("G90");
    w.line("G0 X0 Y" + Writer::num(o.bedY, 0));
    w.line("M104 S0");
    w.line("M140 S0");
    w.line("M84");
    out.stats.layers = layers;
    return out;
}

}  // namespace bro::cad
