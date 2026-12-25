#include "geo/labels.h"

#include <algorithm>

namespace bro::geo {

namespace {

template <class F>
bool overCells(const Box& b, double cell, F&& f) {
    for (auto y = static_cast<int32_t>(std::floor(b.y0 / cell)); y <= static_cast<int32_t>(std::floor(b.y1 / cell)); ++y)
        for (auto x = static_cast<int32_t>(std::floor(b.x0 / cell)); x <= static_cast<int32_t>(std::floor(b.x1 / cell)); ++x)
            if (f(uint64_t{static_cast<uint32_t>(y)} << 32 | static_cast<uint32_t>(x))) return true;
    return false;
}

struct Way {
    std::vector<Pt> p;
    std::vector<double> at;  // how far along each is

    void measure() {
        at.assign(1, 0);
        for (size_t i = 1; i < p.size(); ++i) at.push_back(at.back() + std::hypot(p[i].x - p[i - 1].x, p[i].y - p[i - 1].y));
    }
    double length() const { return at.back(); }
    Pt place(double d) const {
        const auto it = std::upper_bound(at.begin(), at.end(), d);
        const size_t i = std::clamp<size_t>(static_cast<size_t>(it - at.begin()), 1, p.size() - 1);
        const double k = at[i] > at[i - 1] ? std::clamp((d - at[i - 1]) / (at[i] - at[i - 1]), 0.0, 1.0) : 0;
        return {p[i - 1].x + (p[i].x - p[i - 1].x) * k, p[i - 1].y + (p[i].y - p[i - 1].y) * k};
    }
};

// Lines that end where another begins, as one.
std::vector<Way> chained(const Paths& runs) {
    std::vector<std::vector<Pt>> left;
    for (size_t i = 0; i < runs.size(); ++i)
        if (runs.kind[i] == Paths::Line && runs.run(i).size() > 1) left.emplace_back(runs.run(i).begin(), runs.run(i).end());
    const auto near = [](Pt a, Pt b) { return std::fabs(a.x - b.x) < 0.3 && std::fabs(a.y - b.y) < 0.3; };
    // How far a joint would bend, in radians.
    const auto bend = [](Pt a, Pt m, Pt b) { return std::fabs(std::remainder(std::atan2(b.y - m.y, b.x - m.x) - std::atan2(m.y - a.y, m.x - a.x), 2 * kPi)); };
    std::vector<Way> out;
    while (!left.empty()) {
        std::vector<Pt> w = std::move(left.back());
        left.pop_back();
        for (int side = 0; side < 2 && left.size() < 4000; ++side) {
            for (bool grown = true; grown;) {
                grown = false;
                size_t best = left.size();
                bool turned = false;
                double least = 0.9;
                for (size_t i = 0; i < left.size(); ++i)
                    for (const bool back : {false, true}) {
                        const auto& o = left[i];
                        const Pt from = back ? o.back() : o.front(), next = back ? o[o.size() - 2] : o[1];
                        if (!near(w.back(), from)) continue;
                        if (const double b = bend(w[w.size() - 2], w.back(), next); b < least) least = b, best = i, turned = back;
                    }
                if (best == left.size()) break;
                auto o = std::move(left[best]);
                left[best] = std::move(left.back());
                left.pop_back();
                if (turned) std::reverse(o.begin(), o.end());
                w.insert(w.end(), o.begin() + 1, o.end());
                grown = true;
            }
            std::reverse(w.begin(), w.end());
        }
        Way& way = out.emplace_back();
        way.p = std::move(w);
        way.measure();
    }
    std::sort(out.begin(), out.end(), [](const Way& a, const Way& b) { return a.length() > b.length(); });
    return out;
}

}  // namespace

bool LabelPlacer::free(const Box& b) const {
    return !overCells(b, kCell, [&](uint64_t key) {
        const auto it = cells_.find(key);
        if (it == cells_.end()) return false;
        return std::any_of(it->second.begin(), it->second.end(), [&](uint32_t i) {
            const Box& o = taken_[i];
            return b.x0 < o.x1 && o.x0 < b.x1 && b.y0 < o.y1 && o.y0 < b.y1;
        });
    });
}

void LabelPlacer::keep(const Box& b) {
    if (b.empty() || !(b.x1 - b.x0 < 1e5) || !(b.y1 - b.y0 < 1e5)) return;
    const auto n = static_cast<uint32_t>(taken_.size());
    taken_.push_back(b);
    overCells(b, kCell, [&](uint64_t key) {
        cells_[key].push_back(n);
        return false;
    });
}

bool LabelPlacer::take(const Box& b) {
    const Box wide{b.x0 - pad_, b.y0 - pad_, b.x1 + pad_, b.y1 + pad_};
    if (b.empty() || b.x0 < sheet_.x0 || b.y0 < sheet_.y0 || b.x1 > sheet_.x1 || b.y1 > sheet_.y1 || !free(wide)) return false;
    keep(b);
    return true;
}

std::vector<std::vector<LabelPlacer::Glyph>> LabelPlacer::along(const Paths& runs, const LineAsk& ask) {
    std::vector<std::vector<Glyph>> out;
    double width = 0;
    for (const float a : ask.advances) width += a;
    if (!(width > 0)) return out;
    struct Try {
        double at, cost;
    };
    for (const Way& w : chained(runs)) {
        const double room = w.length() - width - ask.height;
        if (room < 0) break;  // the rest are shorter still
        const auto glyphs = [&](double from, bool turned, double* cost) {
            std::vector<Glyph> g;
            double d = 0, last = 0, sum = 0;
            for (size_t i = 0; i < ask.advances.size(); ++i) {
                const double a = ask.advances[i], u = d + a / 2, reach = std::max<double>(a / 2, ask.height * 0.3);
                const double at = turned ? from + width - u : from + u;
                const Pt p = w.place(at - reach), q = w.place(at + reach), m = w.place(at);
                double angle = std::atan2(q.y - p.y, q.x - p.x);
                if (turned) angle = std::remainder(angle + kPi, 2 * kPi);
                if (i) {
                    const double t = std::fabs(std::remainder(angle - last, 2 * kPi));
                    if (t > ask.turn) return std::vector<Glyph>();
                    sum += t;
                }
                // Between the line and its chord, so that letters do not jump at corners.
                g.push_back({(m.x + (p.x + q.x) / 2) / 2, (m.y + (p.y + q.y) / 2) / 2, angle});
                last = angle;
                d += a;
            }
            if (cost) *cost = sum;
            return g;
        };
        // Where a name would be the straightest, nearer the middle first.
        const double step = std::max(ask.height, w.length() / 200);
        std::vector<Try> tries;
        for (double at = ask.height / 2 + std::fmod(room, step) / 2; at <= room + ask.height / 2; at += step) {
            double cost = 0;
            if (glyphs(at, false, &cost).empty()) continue;
            const double off = std::fabs(at + width / 2 - w.length() / 2) / w.length();
            tries.push_back({at, cost + off * (ask.repeat > 0 ? 0.3 : 1.2)});
        }
        std::sort(tries.begin(), tries.end(), [](const Try& a, const Try& b) { return a.cost < b.cost; });
        std::vector<double> placed;
        for (const Try& t : tries) {
            if (std::any_of(placed.begin(), placed.end(), [&](double o) { return std::fabs(o - t.at) < width + ask.repeat; })) continue;
            const Pt a = w.place(t.at), b = w.place(t.at + width);
            std::vector<Glyph> g = glyphs(t.at, b.x < a.x, nullptr);
            std::vector<Box> boxes;
            bool ok = !g.empty();
            for (size_t i = 0; i < g.size() && ok; ++i) {
                const double c = std::fabs(std::cos(g[i].angle)), s = std::fabs(std::sin(g[i].angle)), aw = ask.advances[i] / 2.0, ah = ask.height / 2;
                const double hx = aw * c + ah * s, hy = aw * s + ah * c;
                const Box one{g[i].x - hx, g[i].y - hy, g[i].x + hx, g[i].y + hy};
                ok = one.x0 >= sheet_.x0 && one.y0 >= sheet_.y0 && one.x1 <= sheet_.x1 && one.y1 <= sheet_.y1 && free({one.x0 - pad_, one.y0 - pad_, one.x1 + pad_, one.y1 + pad_});
                boxes.push_back(one);
            }
            if (!ok) continue;
            for (const Box& one : boxes) keep(one);
            placed.push_back(t.at);
            out.push_back(std::move(g));
            if (ask.repeat <= 0) return out;
        }
        if (ask.repeat <= 0 && !out.empty()) return out;
    }
    return out;
}

std::optional<LabelPlacer::AreaPut> LabelPlacer::within(const Paths& runs, std::span<const Size> sizes) {
    // Where a level line is inside, by the crossings of all rings.
    const auto spans = [&](double y) {
        std::vector<double> x;
        for (size_t i = 0; i < runs.size(); ++i) {
            if (runs.kind[i] != Paths::Ring) continue;
            const auto r = runs.run(i);
            for (size_t k = 0, j = r.size() - 1; k < r.size(); j = k++)
                if ((r[j].y > y) != (r[k].y > y)) x.push_back(r[j].x + (r[k].x - r[j].x) * (y - r[j].y) / (r[k].y - r[j].y));
        }
        std::sort(x.begin(), x.end());
        if (x.size() % 2) x.pop_back();
        return x;
    };
    const auto common = [](const std::vector<double>& a, const std::vector<double>& b) {
        std::vector<double> out;
        for (size_t i = 0, j = 0; i + 1 < a.size() && j + 1 < b.size();) {
            const double from = std::max(a[i], b[j]), to = std::min(a[i + 1], b[j + 1]);
            if (from < to) out.push_back(from), out.push_back(to);
            if (a[i + 1] < b[j + 1]) i += 2;
            else j += 2;
        }
        return out;
    };
    Box all;
    for (size_t i = 0; i < runs.size(); ++i)
        if (runs.kind[i] == Paths::Ring)
            for (const Pt& p : runs.run(i)) all.add(p);
    if (all.empty()) return std::nullopt;
    const Box b{std::max(all.x0, sheet_.x0), std::max(all.y0, sheet_.y0), std::min(all.x1, sheet_.x1), std::min(all.y1, sheet_.y1)};
    const Pt heart = runs.middle();
    struct Try {
        Pt at;
        double worth;
    };
    for (size_t s = 0; s < sizes.size(); ++s) {
        const auto [w, h] = sizes[s];
        if (!(b.y1 - b.y0 >= h) || !(b.x1 - b.x0 >= w)) continue;
        std::vector<Try> tries;
        const int rows = static_cast<int>(std::clamp((b.y1 - b.y0 - h) / 3, 1.0, 40.0));
        for (int k = 0; k <= rows; ++k) {
            const double y = b.y0 + h / 2 + (b.y1 - b.y0 - h) * k / rows;
            const auto in = common(common(spans(y - h / 2), spans(y)), spans(y + h / 2));
            for (size_t i = 0; i + 1 < in.size(); i += 2) {
                const double from = std::max(in[i], b.x0), to = std::min(in[i + 1], b.x1);
                if (to - from < w) continue;
                // Room to breathe is worth something, and so is being in the middle.
                const double x = std::isnan(heart.x) ? (from + to) / 2 : std::clamp(heart.x, std::max(from + w / 2, (from * 2 + to) / 3), std::max(std::max(from + w / 2, (from * 2 + to) / 3), std::min(to - w / 2, (from + to * 2) / 3)));
                const double at = std::clamp(x, from + w / 2, to - w / 2);
                const double off = std::isnan(heart.x) ? 0 : std::hypot((at - heart.x) / (b.x1 - b.x0), (y - heart.y) / (b.y1 - b.y0));
                tries.push_back({{at, y}, std::min((to - from) / w, 3.0) - off * 4});
            }
        }
        std::sort(tries.begin(), tries.end(), [](const Try& a, const Try& c) { return a.worth > c.worth; });
        for (const Try& t : tries)
            if (take({t.at.x - w / 2, t.at.y - h / 2, t.at.x + w / 2, t.at.y + h / 2})) return AreaPut{t.at, s};
    }
    return std::nullopt;
}

}  // namespace bro::geo
