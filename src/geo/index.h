#pragma once

// Boxes packed into a tree once, in the order of a Hilbert curve through their
// middles, sixteen to a node.

#include "geo/features.h"

#include <algorithm>
#include <functional>
#include <numeric>
#include <queue>

namespace bro::geo {

/// The place along a Hilbert curve through a 2^order grid.
inline uint64_t hilbert(uint32_t order, uint32_t x, uint32_t y) {
    uint64_t d = 0;
    for (uint32_t s = order; s-- > 0;) {
        const uint32_t rx = (x >> s) & 1u, ry = (y >> s) & 1u;
        d = (d << 2) | ((3u * rx) ^ ry);
        if (!ry) {
            if (rx) {
                x = ~x;
                y = ~y;
            }
            std::swap(x, y);
        }
    }
    return d;
}

class BoxTree {
public:
    BoxTree() = default;
    explicit BoxTree(const std::vector<Box>& items) : count_(items.size()) {
        Box all;
        for (const Box& b : items) all.add(b);
        const double w = all.x1 > all.x0 ? 65535 / (all.x1 - all.x0) : 0, h = all.y1 > all.y0 ? 65535 / (all.y1 - all.y0) : 0;
        std::vector<uint64_t> key(count_);
        for (size_t i = 0; i < count_; ++i) {
            if (items[i].empty()) continue;
            const Pt m = items[i].middle();
            key[i] = hilbert(16, static_cast<uint32_t>((m.x - all.x0) * w), static_cast<uint32_t>((m.y - all.y0) * h));
        }
        id_.resize(count_);
        std::iota(id_.begin(), id_.end(), 0u);
        std::sort(id_.begin(), id_.end(), [&](uint32_t a, uint32_t b) { return key[a] < key[b]; });
        box_.reserve(count_ + count_ / 12 + 4);
        for (const uint32_t i : id_) box_.push_back(items[i]);
        levels_.push_back(0);
        for (size_t from = 0, to = count_; to - from > 1;) {
            levels_.push_back(to);
            for (size_t i = from; i < to; i += kFan) {
                Box b;
                for (size_t k = i; k < std::min(i + kFan, to); ++k) b.add(box_[k]);
                box_.push_back(b);
            }
            from = to;
            to = box_.size();
        }
    }

    size_t size() const { return count_; }

    /// `f(item)` for every box that meets `b`, in no order.
    template <class F>
    void query(const Box& b, F&& f) const {
        if (!count_) return;
        walk(levels_.size() - 1, 0, b, f);
    }

    /// Items by distance, nearest first, until `take(item, distance)` answers
    /// false. `toBox` is a distance no item in the box is nearer than.
    template <class ToBox, class ToItem, class Take>
    void nearest(ToBox&& toBox, ToItem&& toItem, Take&& take) const {
        if (!count_) return;
        struct Entry {
            double d;
            size_t level, at;
            bool item;
            bool operator<(const Entry& o) const { return d > o.d; }
        };
        std::priority_queue<Entry> open;
        open.push({0, levels_.size() - 1, 0, false});
        while (!open.empty()) {
            const Entry e = open.top();
            open.pop();
            if (e.item) {
                if (!take(id_[e.at], e.d)) return;
                continue;
            }
            if (e.level == 0) {  // a box on its own: now the thing itself
                open.push({toItem(id_[e.at]), 0, e.at, true});
                continue;
            }
            const size_t from = levels_[e.level - 1], to = levels_[e.level];
            for (size_t k = from + e.at * kFan; k < std::min(from + (e.at + 1) * kFan, to); ++k)
                if (!box_[k].empty()) open.push({toBox(box_[k]), e.level - 1, k - from, false});
        }
    }

private:
    static constexpr size_t kFan = 16;

    template <class F>
    void walk(size_t level, size_t at, const Box& b, F& f) const {
        if (!box_[levels_[level] + at].meets(b)) return;
        if (level == 0) {
            f(id_[at]);
            return;
        }
        const size_t n = levels_[level] - levels_[level - 1];
        for (size_t k = at * kFan; k < std::min((at + 1) * kFan, n); ++k) walk(level - 1, k, b, f);
    }

    size_t count_ = 0;
    std::vector<Box> box_;       // the items' in order, then each level's of the one below
    std::vector<uint32_t> id_;
    std::vector<size_t> levels_;  // where each begins in box_
};

/// The boxes of a layer's features, for joins and searches.
inline BoxTree featureTree(const Layer& l) {
    std::vector<Box> b(l.size());
    for (size_t f = 0; f < b.size(); ++f) b[f] = l.box(f);
    return BoxTree(b);
}

}  // namespace bro::geo
