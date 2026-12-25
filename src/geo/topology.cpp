#include "geo/topology.h"

#include <algorithm>
#include <bit>
#include <functional>
#include <initializer_list>
#include <queue>

namespace bro::geo {

namespace {

struct PtHash {
    size_t operator()(const Pt& p) const {
        uint64_t h = std::bit_cast<uint64_t>(p.x + 0.0) * 0x9E3779B97F4A7C15ull;
        h ^= (h >> 32) ^ (std::bit_cast<uint64_t>(p.y + 0.0) * 0xC2B2AE3D27D4EB4Full);
        h *= 0xFF51AFD7ED558CCDull;
        return static_cast<size_t>(h ^ (h >> 33));
    }
};

constexpr uint32_t kNone = 0xFFFFFFFFu;

using Ids = std::vector<uint32_t>;

// Arcs by what they run through, whichever way.
class ArcStore {
public:
    explicit ArcStore(Topology& t, const std::vector<Pt>& places) : t_(t), places_(places) {}

    int32_t add(Ids arc) {
        Ids back(arc.rbegin(), arc.rend());
        const bool turned = back < arc;
        const Ids& key = turned ? back : arc;
        uint64_t h = key.size();
        for (const uint32_t id : key) h = (h ^ id) * 0x100000001B3ull;
        auto& bucket = byHash_[h];
        for (const int32_t a : bucket)
            if (ids_[static_cast<size_t>(a)] == key) return turned ? ~a : a;
        const auto a = static_cast<int32_t>(ids_.size());
        bucket.push_back(a);
        std::vector<Pt> pts;
        pts.reserve(key.size());
        for (const uint32_t id : key) pts.push_back(places_[id]);
        t_.arcs.push_back(std::move(pts));
        ids_.push_back(key);
        return turned ? ~a : a;
    }

private:
    Topology& t_;
    const std::vector<Pt>& places_;
    std::vector<Ids> ids_;
    std::unordered_map<uint64_t, std::vector<int32_t>> byHash_;
};

}  // namespace

Topology topologyOf(const Layer& l) {
    std::unordered_map<Pt, uint32_t, PtHash> known;
    known.reserve(l.pts.size());
    std::vector<Pt> places;
    Ids id(l.pts.size());
    for (size_t i = 0; i < l.pts.size(); ++i) {
        const auto [it, added] = known.try_emplace(l.pts[i], static_cast<uint32_t>(places.size()));
        if (added) places.push_back(l.pts[i]);
        id[i] = it->second;
    }
    // A vertex where lines part has different neighbours in different lines.
    struct Beside {
        uint32_t a = kNone, b = kNone;
    };
    std::vector<Beside> beside(places.size());
    std::vector<uint8_t> joint(places.size(), 0);
    for (size_t p = 0; p < l.kinds.size(); ++p) {
        if (l.kinds[p] == Part::Points) continue;
        const uint32_t from = l.partAt[p], to = l.partAt[p + 1];
        const bool ring = l.kinds[p] != Part::Line;
        for (uint32_t i = from; i < to; ++i) {
            if (!ring && (i == from || i + 1 == to)) {
                joint[id[i]] = 1;
                continue;
            }
            uint32_t a = id[i == from ? to - 1 : i - 1], b = id[i + 1 == to ? from : i + 1];
            if (a > b) std::swap(a, b);
            Beside& s = beside[id[i]];
            if (s.a == kNone) s = {a, b};
            else if (s.a != a || s.b != b) joint[id[i]] = 1;
        }
    }
    Topology t;
    t.parts.resize(l.kinds.size());
    ArcStore store(t, places);
    for (size_t p = 0; p < l.kinds.size(); ++p) {
        if (l.kinds[p] == Part::Points) continue;
        Ids run(id.begin() + l.partAt[p], id.begin() + l.partAt[p + 1]);
        if (l.kinds[p] != Part::Line) {
            // Begun at a joint, or when it has none where its twin will begin too.
            size_t at = 0;
            while (at < run.size() && !joint[run[at]]) ++at;
            if (at == run.size()) at = static_cast<size_t>(std::min_element(run.begin(), run.end()) - run.begin());
            std::rotate(run.begin(), run.begin() + static_cast<std::ptrdiff_t>(at), run.end());
            run.push_back(run.front());
        }
        size_t from = 0;
        for (size_t i = 1; i < run.size(); ++i)
            if (joint[run[i]] || i + 1 == run.size()) {
                t.parts[p].push_back(store.add(Ids(run.begin() + static_cast<std::ptrdiff_t>(from),
                                                   run.begin() + static_cast<std::ptrdiff_t>(i) + 1)));
                from = i;
            }
    }
    return t;
}

namespace {

// The area of the triangle a vertex makes with its neighbours when all that make
// less have gone; the ends' is infinite.
std::vector<double> weigh(const std::vector<Pt>& arc, bool geographic) {
    const size_t n = arc.size();
    std::vector<double> w(n, kInf);
    if (n < 3) return w;
    std::vector<uint32_t> prev(n), next(n);
    const double unit = geographic ? kEarth * kRad : 1.0;
    const auto area = [&](size_t i) {
        const Pt a = arc[prev[i]], b = arc[i], c = arc[next[i]];
        const double k = geographic ? unit * unit * std::cos(b.y * kRad) : 1.0;
        return std::fabs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) / 2 * k;
    };
    using Item = std::pair<double, uint32_t>;
    std::priority_queue<Item, std::vector<Item>, std::greater<>> heap;
    std::vector<double> now(n, kInf);
    for (size_t i = 0; i < n; ++i) {
        prev[i] = static_cast<uint32_t>(i ? i - 1 : 0);
        next[i] = static_cast<uint32_t>(std::min(i + 1, n - 1));
    }
    for (size_t i = 1; i + 1 < n; ++i) heap.push({now[i] = area(i), static_cast<uint32_t>(i)});
    double most = 0;
    while (!heap.empty()) {
        const auto [a, i] = heap.top();
        heap.pop();
        if (a != now[i] || w[i] != kInf) continue;
        most = std::max(most, a);
        w[i] = most;
        const uint32_t p = prev[i], q = next[i];
        next[p] = q;
        prev[q] = p;
        for (const uint32_t j : {p, q})
            if (j > 0 && j + 1 < n) heap.push({now[j] = area(j), j});
    }
    return w;
}

void appendArc(std::vector<Pt>& out, const std::vector<Pt>& arc, bool back) {
    const size_t skip = out.empty() ? 0 : 1;
    if (back) out.insert(out.end(), arc.rbegin() + static_cast<std::ptrdiff_t>(skip), arc.rend());
    else out.insert(out.end(), arc.begin() + static_cast<std::ptrdiff_t>(skip), arc.end());
}

// The four outermost vertices of a ring too small to keep more of.
std::vector<Pt> stub(std::span<const Pt> r) {
    size_t e[4] = {0, 0, 0, 0};
    for (size_t i = 1; i < r.size(); ++i) {
        if (r[i].x < r[e[0]].x) e[0] = i;
        if (r[i].x > r[e[1]].x) e[1] = i;
        if (r[i].y < r[e[2]].y) e[2] = i;
        if (r[i].y > r[e[3]].y) e[3] = i;
    }
    std::sort(e, e + 4);
    std::vector<Pt> out;
    for (size_t i = 0; i < 4; ++i)
        if (!i || e[i] != e[i - 1]) out.push_back(r[e[i]]);
    return out.size() < 3 ? std::vector<Pt>(r.begin(), r.end()) : out;
}

}  // namespace

Layer simplify(const Layer& l, const SimplifyOptions& o) {
    Topology t = topologyOf(l);
    std::vector<std::vector<double>> weights;
    weights.reserve(t.arcs.size());
    for (const auto& arc : t.arcs) weights.push_back(weigh(arc, l.geographic()));
    double least = o.tolerance * o.tolerance;
    if (o.keep >= 0) {
        std::vector<double> all;
        for (const auto& w : weights)
            for (const double v : w)
                if (v != kInf) all.push_back(v);
        const auto gone = static_cast<size_t>((1 - std::min(o.keep, 1.0)) * static_cast<double>(all.size()));
        least = 0;
        if (gone > 0 && gone >= all.size()) least = kInf;
        else if (gone > 0) {
            std::nth_element(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(gone), all.end());
            least = all[gone];
        }
    }
    for (size_t a = 0; a < t.arcs.size(); ++a) {
        size_t n = 0;
        for (size_t i = 0; i < t.arcs[a].size(); ++i)
            if (weights[a][i] >= least) t.arcs[a][n++] = t.arcs[a][i];
        t.arcs[a].resize(n);
    }
    Layer out = l.shell();
    std::vector<Pt> run;
    for (size_t f = 0; f < l.size(); ++f) {
        bool area = false, outline = false;
        size_t largest = kNone;
        double most = -1;
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
            const Part kind = l.kinds[p];
            if (kind == Part::Points) {
                out.copyPart(l, p);
                continue;
            }
            if (kind == Part::Hole && !outline) continue;  // its outline has gone
            run.clear();
            for (const int32_t a : t.parts[p]) appendArc(run, t.arcs[static_cast<size_t>(a < 0 ? ~a : a)], a < 0);
            const bool kept = (kind == Part::Line || ringArea(run) != 0) && (out.points(run), out.closePart(kind));
            if (kind != Part::Outer) continue;
            outline = kept;
            area = area || kept;
            if (const double size = std::fabs(ringArea(l.part(p))); size > most) {
                most = size;
                largest = p;
            }
        }
        if (!area && largest != kNone) out.add(Part::Outer, stub(l.part(largest)));
        out.copyCells(l, f);
        out.closeFeature();
    }
    return out;
}

Layer borders(const Layer& l, Borders which) {
    const Topology t = topologyOf(l);
    struct Use {
        uint32_t a = kNone, b = kNone;
    };
    std::vector<Use> uses(t.arcs.size());
    for (size_t f = 0; f < l.size(); ++f)
        for (size_t p = l.firstPart(f); p < l.endPart(f); ++p)
            for (const int32_t a : t.parts[p]) {
                Use& u = uses[static_cast<size_t>(a < 0 ? ~a : a)];
                if (u.a == kNone) u.a = static_cast<uint32_t>(f);
                else if (u.a != f && u.b == kNone) u.b = static_cast<uint32_t>(f);
            }
    Layer out;
    out.name = l.name;
    out.epsg = l.epsg;
    for (size_t i = 0; i < t.arcs.size(); ++i) {
        const bool inner = uses[i].b != kNone;
        if (which != Borders::All && inner != (which == Borders::Inner)) continue;
        out.add(Part::Line, t.arcs[i]);
        out.cell("a", Cell::number(uses[i].a));
        out.cell("b", inner ? Cell::number(uses[i].b) : Cell{});
        out.closeFeature();
    }
    return out;
}

}  // namespace bro::geo
