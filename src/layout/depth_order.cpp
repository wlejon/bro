#include "layout/depth_order.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::layout {

namespace {

using Polygon = std::vector<render::PointF>;

// How far off a plane, in px, still counts as on it (as htmlayout's hit test
// has it: kSamePlane).
constexpr double kOnPlane = 0.01;
// How near the eye a point may be to be seen.
constexpr double kEye = 1e-3;
// How far past its rectangle a cut plane's content (a shadow, what overflows
// it) is kept.
constexpr float kSpill = 1000.0f;

// a x + b y + c over a plane's own coordinates.
struct Line {
    double a = 0, b = 0, c = 0;
    double at(const render::PointF& p) const { return a * p.x + b * p.y + c; }
    Line operator-() const { return {-a, -b, -c}; }
};

// x X + y Y + z Z + w W = 0, a plane in the space it is seen in, its normal
// towards the viewer and one long.
struct Seen {
    double x = 0, y = 0, z = 0, w = 0;
};

bool seenPlane(const htmlayout::css::Matrix3D& t, Seen& out) {
    // The plane through what the matrix makes of the x and y axes and the
    // origin: the cofactors of its columns 0, 1 and 3.
    const auto minor = [&t](int r0, int r1, int r2) {
        const auto m = [&t](int row, int col) { return static_cast<double>(t.m[col * 4 + row]); };
        return m(r0, 0) * (m(r1, 1) * m(r2, 3) - m(r2, 1) * m(r1, 3)) -
               m(r0, 1) * (m(r1, 0) * m(r2, 3) - m(r2, 0) * m(r1, 3)) +
               m(r0, 3) * (m(r1, 0) * m(r2, 1) - m(r2, 0) * m(r1, 1));
    };
    out = {minor(1, 2, 3), -minor(0, 2, 3), minor(0, 1, 3), -minor(0, 1, 2)};
    const double length = std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    if (!(length > 1e-12)) return false;
    const double k = (out.z < 0 ? -1.0 : 1.0) / length;
    out = {out.x * k, out.y * k, out.z * k, out.w * k};
    return true;
}

// What a point of `t`'s plane is worth in `s`, times its own w.
Line across(const Seen& s, const htmlayout::css::Matrix3D& t) {
    const auto dot = [&](int col) {
        const float* c = t.m + col * 4;
        return s.x * c[0] + s.y * c[1] + s.z * c[2] + s.w * c[3];
    };
    return {dot(0), dot(1), dot(3)};
}

Line depthOf(const htmlayout::css::Matrix3D& t) { return {t.m[3], t.m[7], t.m[15]}; }

// The part of `p` where `l` is no less than zero.
Polygon cut(const Polygon& p, const Line& l) {
    Polygon out;
    for (size_t i = 0; i < p.size(); ++i) {
        const render::PointF &a = p[i], &b = p[(i + 1) % p.size()];
        const double da = l.at(a), db = l.at(b);
        if (da >= 0) out.push_back(a);
        if ((da >= 0) != (db >= 0)) {
            const double t = da / (da - db);
            out.push_back({static_cast<float>(a.x + (b.x - a.x) * t), static_cast<float>(a.y + (b.y - a.y) * t)});
        }
    }
    return out;
}

Polygon rect(float x, float y, float w, float h) { return {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}; }

struct Part {
    size_t plane;
    Polygon shape;
    Polygon clip;  // empty: whole
};

class Sorter {
public:
    explicit Sorter(const std::vector<DepthPlane>& planes) : planes_(planes), seen_(planes.size()) {}

    std::vector<DepthPiece> run() {
        std::vector<Part> parts;
        for (size_t i = 0; i < planes_.size(); ++i) {
            const DepthPlane& p = planes_[i];
            if (!seenPlane(p.at, seen_[i])) continue;
            Polygon shape = cut(rect(p.x, p.y, p.w, p.h), beforeEye(p.at));
            if (!shape.empty()) parts.push_back({i, std::move(shape), {}});
        }
        order(std::move(parts));
        return std::move(out_);
    }

private:
    static Line beforeEye(const htmlayout::css::Matrix3D& t) {
        Line l = depthOf(t);
        l.c -= kEye;
        return l;
    }

    void order(std::vector<Part> parts) {
        if (parts.empty()) return;
        if (parts.size() == 1) return emit(std::move(parts.front()));
        const Seen& by = seen_[parts.front().plane];
        std::vector<Part> behind, before, same;
        same.push_back(std::move(parts.front()));
        for (size_t i = 1; i < parts.size(); ++i) {
            Part& p = parts[i];
            const htmlayout::css::Matrix3D& at = planes_[p.plane].at;
            const Line side = across(by, at), depth = depthOf(at);
            double low = 0, high = 0;
            for (const render::PointF& v : p.shape) {
                const double d = side.at(v) / depth.at(v);
                low = std::min(low, d);
                high = std::max(high, d);
            }
            if (low >= -kOnPlane) (high <= kOnPlane ? same : before).push_back(std::move(p));
            else if (high <= kOnPlane) behind.push_back(std::move(p));
            else {
                const DepthPlane& whole = planes_[p.plane];
                if (p.clip.empty())
                    p.clip = cut(rect(whole.x - kSpill, whole.y - kSpill, whole.w + 2 * kSpill, whole.h + 2 * kSpill),
                                 beforeEye(at));
                // (The part behind goes half a pixel under the other, so that
                // no seam shows between the two.)
                Line under = -side;
                under.c += 0.5 * std::hypot(side.a, side.b);
                behind.push_back({p.plane, cut(p.shape, -side), cut(p.clip, under)});
                before.push_back({p.plane, cut(p.shape, side), cut(p.clip, side)});
            }
        }
        parts.clear();
        order(std::move(behind));
        std::stable_sort(same.begin(), same.end(), [](const Part& a, const Part& b) { return a.plane < b.plane; });
        for (Part& p : same) emit(std::move(p));
        order(std::move(before));
    }

    void emit(Part p) { out_.push_back({p.plane, std::move(p.clip)}); }

    const std::vector<DepthPlane>& planes_;
    std::vector<Seen> seen_;
    std::vector<DepthPiece> out_;
};

}  // namespace

std::vector<DepthPiece> orderByDepth(const std::vector<DepthPlane>& planes) { return Sorter(planes).run(); }

}  // namespace bro::layout
