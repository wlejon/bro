#include "gfx/coverage.h"

#include "util/parallel.h"

#include <cstring>

namespace bro::gfx {

class CoverageBuilder {
public:
    CoverageBuilder(int top, int bottom) {
        c_.bounds_ = {INT32_MAX, top, INT32_MIN, bottom};
        c_.rows_.clear();
        c_.rows_.reserve(static_cast<size_t>(bottom - top) + 1);
    }
    void beginRow() { c_.rows_.push_back(static_cast<uint32_t>(c_.runs_.size())); }

    void put(int x, int len, uint8_t a) {
        if (a == 0 || len <= 0) return;
        if (a == 255 && len >= 1) {
            if (Coverage::Run* r = open(x); r && r->at == Coverage::kSolid) {
                r->len += len;
            } else {
                c_.runs_.push_back({x, uint32_t(len), Coverage::kSolid});
            }
            return;
        }
        std::memset(bytes(x, len), a, static_cast<size_t>(len));
    }
    /// Room for `len` values from x on.
    uint8_t* bytes(int x, int len) {
        const size_t at = c_.alpha_.size();
        c_.alpha_.resize(at + static_cast<size_t>(len));
        if (Coverage::Run* r = open(x); r && r->at != Coverage::kSolid) {
            r->len += len;
        } else {
            c_.runs_.push_back({x, uint32_t(len), uint32_t(at)});
        }
        return c_.alpha_.data() + at;
    }

    /// The rows from `y` down to `bottom`, as `c` has them.
    void rows(const Coverage& c, int y, int bottom) {
        const uint32_t from = static_cast<uint32_t>(c_.alpha_.size());
        c_.alpha_.insert(c_.alpha_.end(), c.alpha_.begin(), c.alpha_.end());
        for (; y < bottom; ++y) {
            beginRow();
            if (c.empty() || y < c.bounds_.top || y >= c.bounds_.bottom) continue;
            for (Coverage::Run r : c.row(y)) {
                if (r.at != Coverage::kSolid) r.at += from;
                c_.runs_.push_back(r);
            }
        }
    }

    Coverage finish() {
        c_.rows_.push_back(static_cast<uint32_t>(c_.runs_.size()));
        IRect& b = c_.bounds_;
        for (const Coverage::Run& r : c_.runs_) {
            b.left = std::min(b.left, r.x);
            b.right = std::max(b.right, r.x + int(r.len));
        }
        if (c_.runs_.empty()) return {};
        // Without the empty rows above and below.
        size_t first = 0, last = c_.rows_.size() - 1;
        while (c_.rows_[first + 1] == 0) ++first;
        while (c_.rows_[last - 1] == c_.runs_.size()) --last;
        b.bottom = b.top + int(last);
        b.top += int(first);
        c_.rows_.resize(last + 1);
        c_.rows_.erase(c_.rows_.begin(), c_.rows_.begin() + static_cast<ptrdiff_t>(first));
        return std::move(c_);
    }

private:
    // The run of this row that ends at x.
    Coverage::Run* open(int x) {
        if (c_.runs_.size() <= c_.rows_.back()) return nullptr;
        Coverage::Run& r = c_.runs_.back();
        return r.x + int(r.len) == x ? &r : nullptr;
    }
    Coverage c_;
};

namespace {

struct Edge {
    double x0, y0, x1, y1;   // y0 < y1
    int winding;
    double slope = 0;   // set once its ends are final
    double at(double y) const { return y >= y1 ? x1 : y <= y0 ? x0 : x0 + (y - y0) * slope; }
};

struct Cell {
    int x;
    float cover, area;   // how far down the edge runs in it, and that times how far right of its left side
};

// The rows of what `edges` (in order of their tops) enclose.
class Sweep {
public:
    Sweep(const std::vector<Edge>& edges, const IRect& clip, FillRule rule) : edges_(edges), clip_(clip), rule_(rule) {}

    Coverage run(int y0, int y1) {
        CoverageBuilder out(y0, y1);
        size_t next = 0;
        while (next < edges_.size() && edges_[next].y0 < y0) {
            if (edges_[next].y1 > y0) active_.push_back(static_cast<uint32_t>(next));
            ++next;
        }
        for (int y = y0; y < y1; ++y) {
            out.beginRow();
            std::erase_if(active_, [&](uint32_t k) { return edges_[k].y1 <= y; });
            while (next < edges_.size() && edges_[next].y0 < y + 1) active_.push_back(static_cast<uint32_t>(next++));
            if (active_.empty()) continue;
            cells_.clear();
            row(y);
            emit(out);
        }
        return out.finish();
    }

private:
    // The edges of a row fall into groups that share no x. Along each side of a
    // group the winding is one number the whole way down the row, as contours
    // are closed, so each is worked out by itself.
    struct Span {
        double left, right;
        uint32_t edge;
    };

    void row(int y) {
        spans_.clear();
        for (uint32_t k : active_) {
            const Edge& e = edges_[k];
            const double a = e.winding ? e.at(y) : e.x0, b = e.winding ? e.at(y + 1) : e.x1;
            spans_.push_back({std::min(a, b), std::max(a, b), k});
        }
        const auto before = [](const Span& a, const Span& b) { return a.left < b.left; };
        if (!std::is_sorted(spans_.begin(), spans_.end(), before)) std::sort(spans_.begin(), spans_.end(), before);
        for (size_t k = 0; k < spans_.size(); ++k) active_[k] = spans_[k].edge;

        int winding = 0;
        for (size_t from = 0, to; from < spans_.size(); from = to) {
            double right = spans_[from].right, down = 0, turn = 0;
            for (to = from; to < spans_.size() && spans_[to].left <= right + 1e-9; ++to) {
                right = std::max(right, spans_[to].right);
                const Edge& e = edges_[spans_[to].edge];
                const double dy = std::min(e.y1, y + 1.0) - std::max(e.y0, double(y));
                down += dy;
                turn += dy * e.winding;
            }
            group_ = std::span<Span>(spans_).subspan(from, to - from);
            start_ = winding;
            const int by = static_cast<int>(std::lround(turn));
            winding += by;
            if (by != 0 && down < 1 + 1e-6 && std::fabs(turn) > down - 1e-6) {
                // One line down the row, however many edges make it.
                const bool was = inside(start_), is = inside(winding);
                if (was == is) continue;
                for (const Span& s : group_) {
                    const Edge& e = edges_[s.edge];
                    const double y0 = std::max(e.y0, double(y)), y1 = std::min(e.y1, y + 1.0);
                    if (y1 > y0) edge(e.at(y0), e.at(y1), y1 - y0, is ? 1.0 : -1.0);
                }
                continue;
            }
            breaks_.assign({double(y), double(y + 1)});
            for (const Span& s : group_) {
                const Edge& e = edges_[s.edge];
                if (e.y0 > y) breaks_.push_back(e.y0);
                if (e.y1 < y + 1) breaks_.push_back(e.y1);
            }
            std::sort(breaks_.begin(), breaks_.end());
            std::sort(group_.begin(), group_.end(),
                      [this](const Span& a, const Span& b) { return edges_[a.edge].y0 < edges_[b.edge].y0; });
            live_.clear();
            size_t next = 0;
            // Between any two of these no edge begins or ends. A group with
            // very many is cut no finer than can be seen.
            const double finest = breaks_.size() > 48 ? 1.0 / 64 : 1e-9;
            const int splits = group_.size() > 24 ? 0 : 4;
            double top = y;
            for (size_t k = 1; k < breaks_.size(); ++k) {
                if (breaks_[k] - top < finest && k + 1 < breaks_.size()) continue;
                if (breaks_[k] <= top) continue;
                const double mid = (top + breaks_[k]) * 0.5;
                std::erase_if(live_, [&](const Edge* e) { return e->y1 <= mid; });
                for (; next < group_.size() && edges_[group_[next].edge].y0 <= mid; ++next) {
                    const Edge& e = edges_[group_[next].edge];
                    if (e.y1 > mid) live_.push_back(&e);
                }
                band(top, breaks_[k], splits);
                top = breaks_[k];
            }
        }
    }

    bool inside(int winding) const { return rule_ == FillRule::EvenOdd ? (winding & 1) != 0 : winding != 0; }

    struct Crossing {
        double a, b;   // x at the top and the bottom of the band
        int winding;
    };

    void band(double y0, double y1, int splits) {
        std::vector<Crossing>& line = lines_;
        line.clear();
        for (const Edge* e : live_) line.push_back({e->at(y0), e->at(y1), e->winding});
        if (line.empty()) return;
        for (size_t k = 1; k < line.size(); ++k) {   // nearly in order already
            const Crossing v = line[k];
            size_t j = k;
            for (; j > 0 && line[j - 1].a + line[j - 1].b > v.a + v.b; --j) line[j] = line[j - 1];
            line[j] = v;
        }
        for (size_t k = 1; splits >= 0 && k < line.size(); ++k) {
            const double top = line[k].a - line[k - 1].a, low = line[k].b - line[k - 1].b;
            if (!((top < -1e-3 && low > 1e-3) || (top > 1e-3 && low < -1e-3))) continue;
            if (splits > 0) {
                const double y = y0 + (y1 - y0) * (top / (top - low));
                band(y0, y, splits - 1);
                band(y, y1, splits - 1);
                return;
            }
            // Too many crossings to cut at each: slices too thin for them to show.
            const int n = static_cast<int>(std::ceil((y1 - y0) * 64));
            if (n < 2) break;
            for (int j = 0; j < n; ++j) band(y0 + (y1 - y0) * j / n, y0 + (y1 - y0) * (j + 1) / n, -1);
            return;
        }
        int winding = start_;
        for (const Crossing& c : line) {
            const bool before = inside(winding);
            winding += c.winding;
            const bool after = inside(winding);
            if (before != after) edge(c.a, c.b, y1 - y0, after ? 1.0 : -1.0);
        }
    }

    void edge(double a, double b, double dy, double sign) {
        if (a > b) std::swap(a, b);
        int x = static_cast<int>(std::floor(a));
        const int last = static_cast<int>(std::floor(b));
        if (x == last || b - a < 1e-9) {
            cells_.push_back({x, float(dy * sign), float(dy * sign * ((a + b) * 0.5 - x))});
            return;
        }
        const double slope = dy * sign / (b - a);
        for (double from = a; x <= last; ++x) {
            const double to = std::min(b, double(x + 1));
            const double d = (to - from) * slope;
            if (d != 0) cells_.push_back({x, float(d), float(d * ((from + to) * 0.5 - x))});
            from = to;
        }
    }

    void emit(CoverageBuilder& out) {
        if (cells_.empty()) return;
        if (cells_.size() < 24) {
            for (size_t k = 1; k < cells_.size(); ++k) {
                const Cell v = cells_[k];
                size_t j = k;
                for (; j > 0 && cells_[j - 1].x > v.x; --j) cells_[j] = cells_[j - 1];
                cells_[j] = v;
            }
        } else if (const auto before = [](const Cell& a, const Cell& b) { return a.x < b.x; };
                   !std::is_sorted(cells_.begin(), cells_.end(), before)) {
            std::sort(cells_.begin(), cells_.end(), before);
        }
        auto level = [](float v) { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        float cover = 0;
        for (size_t k = 0; k < cells_.size();) {
            const int x = cells_[k].x;
            float area = 0, full = 0;
            for (; k < cells_.size() && cells_[k].x == x; ++k) full += cells_[k].cover, area += cells_[k].area;
            if (x < clip_.right) out.put(x, 1, level(cover + full - area));
            cover += full;
            // What is still inside after the last edge goes on to the clip's side.
            const int to = k < cells_.size() ? cells_[k].x : clip_.right;
            if (to > x + 1) out.put(x + 1, std::min(to, clip_.right) - x - 1, level(cover));
        }
    }

    const std::vector<Edge>& edges_;
    const IRect clip_;
    const FillRule rule_;
    std::vector<uint32_t> active_;
    std::vector<Span> spans_;
    std::span<Span> group_;           // being worked out,
    int start_ = 0;                   // with this winding to its left,
    std::vector<const Edge*> live_;   // and its edges in the band at hand
    std::vector<double> breaks_;
    std::vector<Crossing> lines_;
    std::vector<Cell> cells_;
};

class Filler {
public:
    Filler(const IRect& clip, FillRule rule) : clip_(clip), rule_(rule) {}

    void add(Point a, Point b) {
        if (!std::isfinite(a.x + a.y + b.x + b.y)) return;
        if (a.y == b.y) {
            // It covers nothing, but joins what is at its ends within its row.
            if (a.y > clip_.top && a.y < clip_.bottom && a.y != std::floor(a.y)) {
                const auto in = [&](double x) { return std::clamp(x, double(clip_.left), double(clip_.right)); };
                edges_.push_back({in(a.x), a.y, in(b.x), a.y, 0});
            }
            return;
        }
        Edge e{a.x, a.y, b.x, b.y, 1};
        if (e.y0 > e.y1) std::swap(e.x0, e.x1), std::swap(e.y0, e.y1), e.winding = -1;
        e.slope = (e.x1 - e.x0) / (e.y1 - e.y0);
        if (e.y1 <= clip_.top || e.y0 >= clip_.bottom) return;
        if (e.y0 < clip_.top) e.x0 = e.at(clip_.top), e.y0 = clip_.top;
        if (e.y1 > clip_.bottom) e.x1 = e.at(clip_.bottom), e.y1 = clip_.bottom;
        // What passes beyond the sides runs down them: to the left it still
        // counts for the winding of everything after it.
        const double lo = clip_.left, hi = clip_.right;
        double cut[4] = {e.y0, e.y1, e.y1, e.y1};
        int n = 1;
        for (double side : {lo, hi}) {
            if ((e.x0 < side) != (e.x1 < side) && e.x0 != e.x1) {
                const double y = e.y0 + (side - e.x0) / (e.x1 - e.x0) * (e.y1 - e.y0);
                if (y > e.y0 && y < e.y1) cut[n++] = y;
            }
        }
        if (n == 3 && cut[1] > cut[2]) std::swap(cut[1], cut[2]);
        cut[n] = e.y1;
        for (int k = 0; k < n; ++k) {
            Edge p{std::clamp(e.at(cut[k]), lo, hi), cut[k], std::clamp(e.at(cut[k + 1]), lo, hi), cut[k + 1], e.winding};
            if (n > 1) {
                // A piece lies wholly on one side.
                const double mid = e.at((cut[k] + cut[k + 1]) * 0.5);
                if (mid < lo) p.x0 = p.x1 = lo;
                if (mid > hi) p.x0 = p.x1 = hi;
            }
            if (p.y1 > p.y0 && p.x0 + p.x1 < 2 * hi) {
                p.slope = (p.x1 - p.x0) / (p.y1 - p.y0);
                edges_.push_back(p);
            }
        }
    }

    void reserve(size_t edges) { edges_.reserve(edges); }

    Coverage run() {
        if (edges_.empty()) return {};
        std::sort(edges_.begin(), edges_.end(), [](const Edge& a, const Edge& b) { return a.y0 < b.y0; });
        double bottom = clip_.top;
        for (const Edge& e : edges_) bottom = std::max(bottom, e.y1);
        const int y0 = static_cast<int>(std::floor(edges_[0].y0)), y1 = static_cast<int>(std::ceil(bottom));
        constexpr int kRows = 16;
        if (edges_.size() < 2000 || y1 - y0 < 2 * kRows) return Sweep(edges_, clip_, rule_).run(y0, y1);
        std::vector<Coverage> parts(static_cast<size_t>((y1 - y0 + kRows - 1) / kRows));
        util::parallelFor(parts.size(), 1, [&](size_t k) {
            const int top = y0 + int(k) * kRows;
            parts[k] = Sweep(edges_, clip_, rule_).run(top, std::min(y1, top + kRows));
        });
        CoverageBuilder out(y0, y1);
        for (size_t k = 0; k < parts.size(); ++k) {
            const int top = y0 + int(k) * kRows;
            out.rows(parts[k], top, std::min(y1, top + kRows));
        }
        return out.finish();
    }

private:
    const IRect clip_;
    const FillRule rule_;
    std::vector<Edge> edges_;
};
} // namespace

Coverage Coverage::fill(const Path& p, const Matrix& m, const IRect& clip) {
    if (clip.empty() || p.empty()) return {};
    Filler f(clip, p.rule);
    const std::vector<Polyline> lines = flatten(p, m, kFlat);
    size_t points = 0;
    for (const Polyline& l : lines) points += l.points.size();
    f.reserve(points + 8);
    for (const Polyline& l : lines) {
        for (size_t k = 0; k < l.points.size(); ++k) f.add(l.points[k], l.points[(k + 1) % l.points.size()]);
    }
    return f.run();
}

Coverage Coverage::rect(const Rect& r, const IRect& clip) {
    Path p;
    p.addRect(r);
    return fill(p, {}, clip);
}

Coverage Coverage::mask(const uint8_t* alpha, size_t stride, const IRect& at, const IRect& clip) {
    const IRect r = at.intersect(clip);
    if (r.empty()) return {};
    CoverageBuilder out(r.top, r.bottom);
    for (int y = r.top; y < r.bottom; ++y) {
        out.beginRow();
        const uint8_t* from = alpha + size_t(y - at.top) * stride + (r.left - at.left);
        const int w = r.width();
        for (int x = 0; x < w;) {
            if (from[x] == 0) {
                ++x;
                continue;
            }
            int end = x;
            while (end < w && from[end] != 0) ++end;
            std::memcpy(out.bytes(r.left + x, end - x), from + x, size_t(end - x));
            x = end;
        }
    }
    return out.finish();
}

Coverage Coverage::intersect(const Coverage& o) const {
    const IRect b = bounds_.intersect(o.bounds_);
    if (empty() || o.empty() || b.empty()) return {};
    CoverageBuilder out(b.top, b.bottom);
    for (int y = b.top; y < b.bottom; ++y) {
        out.beginRow();
        const std::span<const Run> p = row(y), q = o.row(y);
        for (size_t i = 0, j = 0; i < p.size() && j < q.size();) {
            const int pe = p[i].x + int(p[i].len), qe = q[j].x + int(q[j].len);
            const int from = std::max(p[i].x, q[j].x), to = std::min(pe, qe);
            if (from < to) {
                const uint8_t* a = p[i].at == kSolid ? nullptr : alpha_.data() + p[i].at + (from - p[i].x);
                const uint8_t* c = q[j].at == kSolid ? nullptr : o.alpha_.data() + q[j].at + (from - q[j].x);
                if (!a && !c) {
                    out.put(from, to - from, 255);
                } else {
                    uint8_t* d = out.bytes(from, to - from);
                    for (int k = 0; k < to - from; ++k) {
                        const unsigned v = (a ? a[k] : 255u) * (c ? c[k] : 255u) + 128;
                        d[k] = static_cast<uint8_t>((v + (v >> 8)) >> 8);
                    }
                }
            }
            (pe <= qe) ? ++i : ++j;
        }
    }
    return out.finish();
}

Coverage Coverage::intersect(const IRect& r) const {
    if (empty()) return {};
    if (r.contains(bounds_)) return *this;
    const IRect b = bounds_.intersect(r);
    if (b.empty()) return {};
    CoverageBuilder out(b.top, b.bottom);
    for (int y = b.top; y < b.bottom; ++y) {
        out.beginRow();
        for (const Run& n : row(y)) {
            const int from = std::max(n.x, b.left), to = std::min(n.x + int(n.len), b.right);
            if (from >= to) continue;
            if (n.at == kSolid) {
                out.put(from, to - from, 255);
            } else {
                std::memcpy(out.bytes(from, to - from), alpha_.data() + n.at + (from - n.x), size_t(to - from));
            }
        }
    }
    return out.finish();
}

Coverage Coverage::inverse(const IRect& within) const {
    if (within.empty()) return {};
    CoverageBuilder out(within.top, within.bottom);
    for (int y = within.top; y < within.bottom; ++y) {
        out.beginRow();
        int x = within.left;
        if (!empty() && y >= bounds_.top && y < bounds_.bottom) {
            for (const Run& n : row(y)) {
                const int from = std::max(n.x, within.left), to = std::min(n.x + int(n.len), within.right);
                if (from >= to) continue;
                out.put(x, from - x, 255);
                if (n.at != kSolid) {
                    uint8_t* d = out.bytes(from, to - from);
                    const uint8_t* a = alpha_.data() + n.at + (from - n.x);
                    for (int k = 0; k < to - from; ++k) d[k] = static_cast<uint8_t>(255 - a[k]);
                }
                x = to;
            }
        }
        out.put(x, within.right - x, 255);
    }
    return out.finish();
}

void Coverage::writeTo(uint8_t* out, size_t stride, const IRect& at) const {
    const IRect b = bounds_.intersect(at);
    if (empty() || b.empty()) return;
    for (int y = b.top; y < b.bottom; ++y) {
        uint8_t* to = out + size_t(y - at.top) * stride;
        for (const Run& n : row(y)) {
            const int from = std::max(n.x, at.left), end = std::min(n.x + int(n.len), at.right);
            if (from >= end) continue;
            if (n.at == kSolid) {
                std::memset(to + (from - at.left), 255, size_t(end - from));
            } else {
                std::memcpy(to + (from - at.left), alpha_.data() + n.at + (from - n.x), size_t(end - from));
            }
        }
    }
}

} // namespace bro::gfx
