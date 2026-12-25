// Values over time.

#include "lottie/model.h"

#include <algorithm>
#include <cmath>

namespace bro::lottie {

float Ease::at(float t) const {
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    if (linear()) return t;
    const auto bez = [](float a, float b, float u) {
        const float v = 1 - u;
        return 3 * v * v * u * a + 3 * v * u * u * b + u * u * u;
    };
    // x never goes back: halved after a few of Newton's steps have not settled.
    float u = t;
    for (int i = 0; i < 6; ++i) {
        const float off = bez(x1, x2, u) - t;
        if (std::fabs(off) < 1e-5f) return bez(y1, y2, u);
        const float v = 1 - u;
        const float slope = 3 * v * v * x1 + 6 * v * u * (x2 - x1) + 3 * u * u * (1 - x2);
        if (std::fabs(slope) < 1e-4f) break;
        u = std::clamp(u - off / slope, 0.0f, 1.0f);
    }
    float lo = 0, hi = 1;
    for (int i = 0; i < 22; ++i) {
        u = (lo + hi) * 0.5f;
        (bez(x1, x2, u) < t ? lo : hi) = u;
    }
    return bez(y1, y2, u);
}

Span spanAt(const std::vector<KeyTime>& keys, float frame) {
    if (keys.empty() || !(frame > keys.front().t)) return {};
    if (frame >= keys.back().t) return {keys.size() - 1, 0};
    const auto after = std::upper_bound(keys.begin(), keys.end(), frame, [](float f, const KeyTime& k) { return f < k.t; });
    const size_t k = static_cast<size_t>(after - keys.begin()) - 1;
    if (keys[k].hold) return {k, 0};
    const float length = keys[k + 1].t - keys[k].t;
    return {k, length > 0 ? (frame - keys[k].t) / length : 0};
}

void Track::set(std::initializer_list<float> v) {
    *this = {};
    dims = static_cast<int>(v.size());
    from.assign(v);
}

void Track::at(float frame, float* out, int n) const {
    n = std::min(n, dims);
    if (n <= 0) return;
    const Span s = spanAt(keys, frame);
    const size_t d = static_cast<size_t>(dims), base = s.key * d;
    if (s.part <= 0) {
        std::copy_n(from.begin() + static_cast<ptrdiff_t>(base), n, out);
        return;
    }
    const size_t e0 = s.key * static_cast<size_t>(easeDims);
    if (!ways.empty() && !ways[s.key].points.empty()) {
        const auto& way = ways[s.key].points;
        const float u = ease[e0].at(s.part);
        const float along = std::clamp(u, 0.0f, 1.0f) * static_cast<float>(way.size() - 1);
        const size_t i = std::min(static_cast<size_t>(along), way.size() - 2);
        // Past the ends (an ease that overshoots) it goes straight on.
        const float over = u > 1 ? (u - 1) * static_cast<float>(way.size() - 1) : u < 0 ? u * static_cast<float>(way.size() - 1) : 0;
        const Point p = gfx::lerp(way[i], way[i + 1], along - static_cast<float>(i) + over);
        out[0] = p.x;
        if (n > 1) out[1] = p.y;
        for (int k = 2; k < n; ++k) out[k] = from[base + static_cast<size_t>(k)] + (to[base + static_cast<size_t>(k)] - from[base + static_cast<size_t>(k)]) * u;
        return;
    }
    float u = ease[e0].at(s.part);
    for (int k = 0; k < n; ++k) {
        if (k && k < easeDims) u = ease[e0 + static_cast<size_t>(k)].at(s.part);
        const float a = from[base + static_cast<size_t>(k)];
        out[k] = a + (to[base + static_cast<size_t>(k)] - a) * u;
    }
}

float Track::heading(float frame) const {
    if (keys.size() < 2 || dims < 2) return 0;
    const float lo = keys.front().t, hi = keys.back().t;
    const float a = std::clamp(frame - 0.05f, lo, std::max(lo, hi - 0.1f));
    const Point d = point(a + 0.1f) - point(a);
    return d == Point{} ? 0 : std::atan2(d.y, d.x);
}

Curve PathTrack::at(float frame) const {
    if (from.empty()) return {};
    const Span s = spanAt(keys, frame);
    const Curve& a = from[s.key];
    if (s.part <= 0) return a;
    const Curve& b = to[s.key];
    if (a.pts.size() != b.pts.size()) return a;
    const float u = ease[s.key].at(s.part);
    Curve out;
    out.closed = a.closed;
    out.pts.resize(a.pts.size());
    for (size_t i = 0; i < a.pts.size(); ++i) out.pts[i] = gfx::lerp(a.pts[i], b.pts[i], u);
    return out;
}

bool Transform::moves() const {
    for (const Track* t : {&anchor, &position, &x, &y, &scale, &rotation, &opacity, &skew, &skewAxis})
        if (t->moves()) return true;
    return false;
}

Matrix Transform::at(float frame, bool orient) const {
    constexpr float kRad = 0.017453292519943295f;
    const Point p = split ? Point{x.one(frame), y.one(frame)} : position.point(frame);
    const Point s = scale.point(frame, {100, 100});
    float turn = rotation.one(frame) * kRad;
    if (orient && !split) turn += position.heading(frame);
    Matrix m = Matrix::translate(p.x, p.y);
    if (turn != 0) m = m * Matrix::rotate(turn);
    if (const float k = skew.one(frame); k != 0) {
        const float axis = skewAxis.one(frame) * kRad;
        Matrix shear;
        shear.c = -std::tan(std::clamp(k, -89.9f, 89.9f) * kRad);
        m = m * Matrix::rotate(-axis) * shear * Matrix::rotate(axis);
    }
    if (s.x != 100 || s.y != 100) m = m * Matrix::scale(s.x / 100, s.y / 100);
    const Point a = anchor.point(frame);
    return a == Point{} ? m : m * Matrix::translate(-a.x, -a.y);
}

float Transform::alpha(float frame) const { return std::clamp(opacity.one(frame, 100) / 100, 0.0f, 1.0f); }

const Font* Animation::font(const std::string& name) const {
    for (const Font& f : fonts)
        if (f.name == name) return &f;
    return nullptr;
}

}  // namespace bro::lottie
