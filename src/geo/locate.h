#pragma once

// Which features' polygons a point is in, for many points: a tree finds the
// features, and a feature of many vertices has its edges sorted into bands of y
// when it is first asked about.

#include "geo/index.h"

namespace bro::geo {

class Locator {
public:
    explicit Locator(const Layer& l) : l_(l), tree_(featureTree(l)), bands_(l.size()) {}

    const BoxTree& tree() const { return tree_; }

    bool holds(size_t f, Pt p) {
        const uint32_t first = l_.partAt[l_.firstPart(f)], end = l_.partAt[l_.endPart(f)];
        if (end - first < 64) return featureHolds(l_, f, p);
        Bands& b = bands_[f];
        if (b.at.empty()) build(b, f, end - first);
        const double k = (p.y - b.y0) * b.scale;  // from 0 to the number of bands, at the very top
        if (!(k >= 0) || k > static_cast<double>(b.at.size() - 1)) return false;
        const size_t band = std::min(static_cast<size_t>(k), b.at.size() - 2);
        bool in = false;
        for (uint32_t i = b.at[band]; i < b.at[band + 1]; ++i) {
            const Pt u = l_.pts[b.edges[i].first], v = l_.pts[b.edges[i].second];
            if ((u.y > p.y) != (v.y > p.y) && p.x < (v.x - u.x) * (p.y - u.y) / (v.y - u.y) + u.x) in = !in;
        }
        return in;
    }

    /// `f(feature)` for each whose polygons hold the point.
    template <class F>
    void at(Pt p, F&& f) {
        tree_.query({p.x, p.y, p.x, p.y}, [&](uint32_t i) {
            if (holds(i, p)) f(i);
        });
    }

private:
    struct Bands {
        double y0 = 0, scale = 0;
        std::vector<uint32_t> at;
        std::vector<std::pair<uint32_t, uint32_t>> edges;
    };

    void build(Bands& b, size_t f, uint32_t vertices) {
        const Box box = l_.box(f);
        const size_t n = vertices / 8;
        b.y0 = box.y0;
        b.scale = box.y1 > box.y0 ? static_cast<double>(n) / (box.y1 - box.y0) : 0;
        b.at.assign(n + 1, 0);
        const auto band = [&](double y) { return std::min(static_cast<size_t>(std::max(0.0, (y - b.y0) * b.scale)), n - 1); };
        const auto each = [&](auto&& take) {
            for (size_t p = l_.firstPart(f); p < l_.endPart(f); ++p) {
                if (l_.kinds[p] < Part::Outer) continue;
                for (uint32_t i = l_.partAt[p], j = l_.partAt[p + 1] - 1; i < l_.partAt[p + 1]; j = i++) {
                    const double u = l_.pts[i].y, v = l_.pts[j].y;
                    if (u == v) continue;
                    for (size_t k = band(std::min(u, v)), e = band(std::max(u, v)); k <= e; ++k) take(k, i, j);
                }
            }
        };
        each([&](size_t k, uint32_t, uint32_t) { ++b.at[k + 1]; });
        for (size_t k = 1; k <= n; ++k) b.at[k] += b.at[k - 1];
        b.edges.resize(b.at[n]);
        std::vector<uint32_t> next(b.at.begin(), b.at.end() - 1);
        each([&](size_t k, uint32_t i, uint32_t j) { b.edges[next[k]++] = {i, j}; });
    }

    const Layer& l_;
    BoxTree tree_;
    std::vector<Bands> bands_;
};

}  // namespace bro::geo
