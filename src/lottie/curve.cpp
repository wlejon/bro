// Contours: the shapes Lottie names, and what is done to them. Each starts and
// runs as After Effects' does, for what is trimmed or dashed.

#include "lottie/model.h"

#include <algorithm>
#include <cmath>

namespace bro::lottie {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kArc = 0.5519150244935105f;   // a quarter circle's controls

void line(Curve& c, Point to) {
    const Point from = c.pts.back();
    c.pts.insert(c.pts.end(), {from, to, to});
}
void cubic(Curve& c, Point c1, Point c2, Point to) { c.pts.insert(c.pts.end(), {c1, c2, to}); }

Point on(const Point* p, float t) {
    const float u = 1 - t;
    return p[0] * (u * u * u) + p[1] * (3 * u * u * t) + p[2] * (3 * u * t * t) + p[3] * (t * t * t);
}
bool straight(const Point* p) { return p[1] == p[0] && p[2] == p[3]; }

constexpr int kSteps = 24;
/// The length up to each step of a segment.
void lengths(const Point* p, float (&out)[kSteps + 1]) {
    out[0] = 0;
    if (straight(p)) {
        const float l = (p[3] - p[0]).length();
        for (int i = 1; i <= kSteps; ++i) out[i] = l * static_cast<float>(i) / kSteps;
        return;
    }
    Point last = p[0];
    for (int i = 1; i <= kSteps; ++i) {
        const Point q = on(p, static_cast<float>(i) / kSteps);
        out[i] = out[i - 1] + (q - last).length();
        last = q;
    }
}
/// How far along the segment's own parameter `distance` is.
float reach(const float (&l)[kSteps + 1], float distance) {
    if (distance <= 0) return 0;
    if (distance >= l[kSteps]) return 1;
    int i = 1;
    while (l[i] < distance) ++i;
    const float step = l[i] - l[i - 1];
    return (static_cast<float>(i - 1) + (step > 0 ? (distance - l[i - 1]) / step : 0)) / kSteps;
}
void part(const Point* p, float a, float b, Point (&out)[4]) {
    if (straight(p)) {
        out[0] = out[1] = gfx::lerp(p[0], p[3], a);
        out[2] = out[3] = gfx::lerp(p[0], p[3], b);
        return;
    }
    const auto blossom = [&](float r, float s, float t) {
        const Point q0 = gfx::lerp(p[0], p[1], r), q1 = gfx::lerp(p[1], p[2], r), q2 = gfx::lerp(p[2], p[3], r);
        return gfx::lerp(gfx::lerp(q0, q1, s), gfx::lerp(q1, q2, s), t);
    };
    out[0] = blossom(a, a, a);
    out[1] = blossom(a, a, b);
    out[2] = blossom(a, b, b);
    out[3] = blossom(b, b, b);
}

/// A closed curve through vertices, each with the way it leaves and arrives
/// along `side`, whose length is that of both controls.
Curve around(const std::vector<Point>& at, const std::vector<Point>& side) {
    Curve c;
    c.closed = true;
    if (at.empty()) return c;
    c.pts.push_back(at[0]);
    for (size_t i = 0; i < at.size(); ++i) {
        const size_t j = (i + 1) % at.size();
        cubic(c, at[i] + side[i], at[j] - side[j], at[j]);
    }
    return c;
}

}  // namespace

Curve rectCurve(Point p, Point s, float radius) {
    const float w = std::fabs(s.x) / 2, h = std::fabs(s.y) / 2, r = std::clamp(radius, 0.0f, std::min(w, h));
    const float l = p.x - w, t = p.y - h, e = p.x + w, b = p.y + h, k = r * (1 - kArc);
    Curve c;
    c.closed = true;
    c.pts.push_back({e, t + r});
    if (r <= 0) {
        for (const Point q : {Point{e, b}, Point{l, b}, Point{l, t}, Point{e, t}}) line(c, q);
        return c;
    }
    line(c, {e, b - r});
    cubic(c, {e, b - k}, {e - k, b}, {e - r, b});
    line(c, {l + r, b});
    cubic(c, {l + k, b}, {l, b - k}, {l, b - r});
    line(c, {l, t + r});
    cubic(c, {l, t + k}, {l + k, t}, {l + r, t});
    line(c, {e - r, t});
    cubic(c, {e - k, t}, {e, t + k}, {e, t + r});
    return c;
}

Curve ellipseCurve(Point p, Point s) {
    const float w = s.x / 2, h = s.y / 2;
    return around({{p.x, p.y - h}, {p.x + w, p.y}, {p.x, p.y + h}, {p.x - w, p.y}},
                  {{w * kArc, 0}, {0, h * kArc}, {-w * kArc, 0}, {0, -h * kArc}});
}

Curve starCurve(Point p, float points, float turn, float outer, float outerRound, float inner, float innerRound) {
    const int n = std::clamp(static_cast<int>(std::floor(points)), 0, 1000) * 2;
    std::vector<Point> at, side;
    for (int i = 0; i < n; ++i) {
        const bool far = i % 2 == 0;
        const float r = far ? outer : inner, round = (far ? outerRound : innerRound) / 100;
        const float angle = -kPi / 2 + turn * kPi / 180 + 2 * kPi * static_cast<float>(i) / static_cast<float>(n);
        const Point out{std::cos(angle), std::sin(angle)};
        const float arm = 2 * kPi * r / static_cast<float>(n * 2) * round;
        at.push_back(p + out * r);
        side.push_back(Point{-out.y, out.x} * arm);
    }
    return around(at, side);
}

Curve polygonCurve(Point p, float points, float turn, float radius, float roundness) {
    const int n = std::clamp(static_cast<int>(std::floor(points)), 0, 1000);
    std::vector<Point> at, side;
    for (int i = 0; i < n; ++i) {
        const float angle = -kPi / 2 + turn * kPi / 180 + 2 * kPi * static_cast<float>(i) / static_cast<float>(n);
        const Point out{std::cos(angle), std::sin(angle)};
        at.push_back(p + out * radius);
        side.push_back(Point{-out.y, out.x} * (2 * kPi * radius / static_cast<float>(n * 4) * roundness / 100));
    }
    return around(at, side);
}

void reverse(Curve& c) { std::reverse(c.pts.begin(), c.pts.end()); }

void roundCorners(Curve& c, float radius) {
    const size_t n = c.segments();
    if (radius <= 0 || n < 2) return;
    // Each corner's two ends, where its segments leave it straight.
    struct Corner {
        bool cut = false;
        Point before, after;
    };
    std::vector<Corner> corners(n + 1);
    const auto look = [&](size_t in, size_t out, Corner& k) {
        const Point* a = &c.pts[in * 3];
        const Point* b = &c.pts[out * 3];
        const Point v = b[0];
        if (!(a[2] == a[3]) || !(b[1] == b[0])) return;
        const float la = (a[0] - v).length(), lb = (b[3] - v).length();
        if (la <= 0 || lb <= 0) return;
        k.cut = true;
        k.before = gfx::lerp(v, a[0], std::min(la / 2, radius) / la);
        k.after = gfx::lerp(v, b[3], std::min(lb / 2, radius) / lb);
    };
    for (size_t i = 1; i < n; ++i) look(i - 1, i, corners[i]);
    if (c.closed) {
        look(n - 1, 0, corners[0]);
        corners[n] = corners[0];
    }
    Curve out;
    out.closed = c.closed;
    out.pts.push_back(corners[0].cut ? corners[0].after : c.pts[0]);
    for (size_t i = 0; i < n; ++i) {
        const Point* s = &c.pts[i * 3];
        const Corner &from = corners[i], &to = corners[i + 1];
        const Point end = to.cut ? to.before : s[3];
        cubic(out, from.cut ? out.pts.back() : s[1], to.cut ? end : s[2], end);
        if (to.cut) cubic(out, gfx::lerp(to.before, s[3], kArc), gfx::lerp(to.after, s[3], kArc), to.after);
    }
    c = std::move(out);
}

void bloat(Curve& c, float amount) {
    const size_t n = c.segments();
    const float k = amount / 100;
    if (k == 0 || !n) return;
    Point middle;
    for (size_t i = 0; i < n; ++i) middle = middle + c.pts[i * 3];
    middle = middle * (1.0f / static_cast<float>(n));
    // Vertices go to the middle and the controls from it, or the other way.
    for (size_t i = 0; i < c.pts.size(); ++i) c.pts[i] = gfx::lerp(c.pts[i], middle, i % 3 == 0 ? k : -k);
}

float lengthOf(const Curve& c) {
    float sum = 0;
    for (size_t i = 0; i < c.segments(); ++i) {
        float l[kSteps + 1];
        lengths(&c.pts[i * 3], l);
        sum += l[kSteps];
    }
    return sum;
}

Curve cut(const Curve& c, float from, float to) {
    Curve out;
    const size_t n = c.segments();
    if (!n || !(to > from)) return out;
    float at = 0;
    for (int round = 0; round < (c.closed ? 2 : 1); ++round) {
        for (size_t i = 0; i < n && at < to; ++i) {
            const Point* s = &c.pts[i * 3];
            float l[kSteps + 1];
            lengths(s, l);
            const float a = from - at, b = to - at;
            at += l[kSteps];
            if (a >= l[kSteps] || l[kSteps] <= 0) continue;
            Point p[4];
            part(s, reach(l, a), reach(l, b), p);
            if (out.pts.empty()) out.pts.push_back(p[0]);
            cubic(out, p[1], p[2], p[3]);
        }
    }
    return out;
}

void append(gfx::Path& to, const Curve& c, const Matrix& m) {
    if (c.pts.empty()) return;
    const bool plain = m.isIdentity();
    const auto at = [&](Point p) { return plain ? p : m.map(p); };
    to.moveTo(at(c.pts[0]));
    const size_t n = c.segments();
    for (size_t i = 0; i < n; ++i) {
        const Point* s = &c.pts[i * 3];
        if (!straight(s)) to.cubicTo(at(s[1]), at(s[2]), at(s[3]));
        // close() draws the last side of a closed one.
        else if (!(c.closed && i + 1 == n)) to.lineTo(at(s[3]));
    }
    if (c.closed) to.close();
}

}  // namespace bro::lottie
