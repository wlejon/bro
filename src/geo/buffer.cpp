// Buffers: a curve beside each ring, which crosses itself where it turns inward,
// and then the part of the plane it winds around more than zero times.

#include "geo/measure.h"
#include "geo/overlay.h"

#include <algorithm>

namespace bro::geo {

namespace {

class Offset {
public:
    Offset(double d, int quarter, bool geographic) : d_(d), step_(kPi / 2 / std::clamp(quarter, 1, 90)), sphere_(geographic) {}

    Rings curves;

    /// The curve on the right of a closed way.
    void ring(std::vector<Pt> r) {
        thin(r);
        if (r.size() == 1) circle(r[0]);
        if (r.size() < 2) return;
        if (sphere_) subdivide(r);
        std::vector<Pt> out;
        const size_t n = r.size();
        for (size_t i = 0; i < n; ++i) {
            const Pt prev = r[(i + n - 1) % n], v = r[i], next = r[(i + 1) % n];
            const double in = angle(v, prev) + kPi, go = angle(v, next);
            const double turn = std::remainder(go - in, 2 * kPi);
            const double from = in - kPi / 2;  // the right of the way in
            if (turn >= 0 || turn < -kPi + 1e-9) {
                const double sweep = turn >= 0 ? turn : kPi;
                const int steps = std::max(1, static_cast<int>(std::ceil(sweep / step_ - 1e-9)));
                if (sweep > 1e-9)
                    for (int k = 0; k < steps; ++k) out.push_back(at(v, from + sweep * k / steps));
                out.push_back(at(v, from + sweep));
            } else {
                out.push_back(at(v, from));
                if (turn < -1e-3) out.push_back(v);
                out.push_back(at(v, from + turn));
            }
        }
        curves.push_back(std::move(out));
    }
    void line(std::span<const Pt> l) {  // there and back, with round ends
        std::vector<Pt> r(l.begin(), l.end());
        for (size_t i = l.size() - 1; i-- > 1;) r.push_back(l[i]);
        ring(std::move(r));
    }
    void circle(Pt p) {
        std::vector<Pt> out;
        const int n = static_cast<int>(std::lround(2 * kPi / step_));
        for (int k = 0; k < n; ++k) out.push_back(at(p, 2 * kPi * k / n));
        curves.push_back(std::move(out));
    }

private:
    /// Counterclockwise from east.
    double angle(Pt a, Pt b) const { return sphere_ ? (90 - bearing(a, b)) * kRad : std::atan2(b.y - a.y, b.x - a.x); }
    Pt at(Pt v, double angle) const {
        if (sphere_) return destination(v, 90 - angle * kDeg, d_);
        return {v.x + d_ * std::cos(angle), v.y + d_ * std::sin(angle)};
    }
    double apart(Pt a, Pt b) const { return sphere_ ? distance(a, b) : std::hypot(b.x - a.x, b.y - a.y); }

    /// Without detail far smaller than the distance, which cannot be told in the
    /// result and makes the curve cross itself without end.
    void thin(std::vector<Pt>& r) const {
        std::vector<Pt> out;
        for (const Pt& p : r)
            if (out.empty() || apart(out.back(), p) > d_ * 0.005) out.push_back(p);
        while (out.size() > 1 && apart(out.back(), out.front()) <= d_ * 0.005) out.pop_back();
        r = std::move(out);
    }
    /// Edges straight in degrees curve on the ground: in pieces of half a degree
    /// they do not matter.
    static void subdivide(std::vector<Pt>& r) {
        std::vector<Pt> out;
        for (size_t i = 0; i < r.size(); ++i) {
            const Pt a = r[i], b = r[(i + 1) % r.size()];
            const int n = std::clamp(static_cast<int>(std::ceil(std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y)) * 2)), 1, 1440);
            for (int k = 0; k < n; ++k) out.push_back({a.x + (b.x - a.x) * k / n, a.y + (b.y - a.y) * k / n});
        }
        r = std::move(out);
    }

    double d_, step_;
    bool sphere_;
};

}  // namespace

Layer buffer(const Layer& l, double distance, int quarter) {
    if (!std::isfinite(distance)) fail("the distance of a buffer must be a number");
    const bool sphere = l.geographic();
    if (sphere && std::fabs(distance) > 5e6) fail("a buffer on the globe is of up to 5000 km");
    Layer out = l.shell();
    for (size_t f = 0; f < l.size(); ++f) {
        Rings result;
        const Rings own = ringsOf(l, f);
        if (distance == 0) {
            if (!own.empty()) result = combine(own, {}, Op::Union);
        } else if (distance > 0) {
            // The curves alone are not the whole: where a hole is smaller than the
            // distance they turn inside out. The polygons themselves are added.
            Offset o(distance, quarter, sphere);
            for (const auto& r : own) o.ring(r);
            for (size_t p = l.firstPart(f); p < l.endPart(f); ++p) {
                if (l.kinds[p] == Part::Points) for (const Pt& q : l.part(p)) o.circle(q);
                else if (l.kinds[p] == Part::Line) o.line(l.part(p));
            }
            result = combine(o.curves, own, Op::Union, Fill::Positive);
        } else if (!own.empty()) {
            // What is within the distance of the outside, taken away.
            Offset o(-distance, quarter, sphere);
            for (auto r : own) {
                std::reverse(r.begin(), r.end());
                o.ring(std::move(r));
            }
            Box b = l.box(f);
            for (const auto& c : o.curves)
                for (const Pt& p : c) b.add(p);
            const double pad = std::max(b.x1 - b.x0, b.y1 - b.y0) * 0.01;
            o.curves.push_back({{b.x0 - pad, b.y0 - pad}, {b.x1 + pad, b.y0 - pad}, {b.x1 + pad, b.y1 + pad}, {b.x0 - pad, b.y1 + pad}});
            result = combine(own, combine(o.curves, {}, Op::Union, Fill::Positive), Op::Difference);
        }
        if (result.empty()) continue;
        nestRings(out, std::move(result));
        out.copyCells(l, f);
        out.closeFeature();
    }
    return out;
}

}  // namespace bro::geo
