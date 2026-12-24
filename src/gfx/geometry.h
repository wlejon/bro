#pragma once

// Points, rectangles, rounded rectangles and 3x3 matrices for 2D drawing.
// y points down. A Rect is its four edges; one whose right is not beyond its
// left (or bottom beyond its top) is empty.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::gfx {

struct Point {
    float x = 0, y = 0;
    bool operator==(const Point&) const = default;
    Point operator+(Point o) const { return {x + o.x, y + o.y}; }
    Point operator-(Point o) const { return {x - o.x, y - o.y}; }
    Point operator*(float s) const { return {x * s, y * s}; }
    Point operator-() const { return {-x, -y}; }
    float length() const { return std::hypot(x, y); }
};
inline float dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
inline float cross(Point a, Point b) { return a.x * b.y - a.y * b.x; }
inline Point lerp(Point a, Point b, float t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t}; }

struct IRect {
    int left = 0, top = 0, right = 0, bottom = 0;
    bool operator==(const IRect&) const = default;
    static IRect xywh(int x, int y, int w, int h) { return {x, y, x + w, y + h}; }
    int width() const { return right - left; }
    int height() const { return bottom - top; }
    bool empty() const { return right <= left || bottom <= top; }
    bool contains(const IRect& o) const {
        return left <= o.left && top <= o.top && right >= o.right && bottom >= o.bottom;
    }
    IRect intersect(const IRect& o) const {
        return {std::max(left, o.left), std::max(top, o.top), std::min(right, o.right), std::min(bottom, o.bottom)};
    }
    IRect join(const IRect& o) const {
        if (empty()) return o;
        if (o.empty()) return *this;
        return {std::min(left, o.left), std::min(top, o.top), std::max(right, o.right), std::max(bottom, o.bottom)};
    }
    IRect outset(int d) const { return {left - d, top - d, right + d, bottom + d}; }
};

struct Rect {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool operator==(const Rect&) const = default;
    static Rect xywh(float x, float y, float w, float h) { return {x, y, x + w, y + h}; }
    static Rect of(const IRect& r) { return {float(r.left), float(r.top), float(r.right), float(r.bottom)}; }
    float width() const { return right - left; }
    float height() const { return bottom - top; }
    Point center() const { return {(left + right) * 0.5f, (top + bottom) * 0.5f}; }
    // Written so that a NaN edge makes it empty.
    bool empty() const { return !(right > left && bottom > top); }
    bool finite() const {
        return std::isfinite(left) && std::isfinite(top) && std::isfinite(right) && std::isfinite(bottom);
    }
    bool contains(const Rect& o) const {
        return left <= o.left && top <= o.top && right >= o.right && bottom >= o.bottom;
    }
    bool contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
    Rect sorted() const {
        return {std::min(left, right), std::min(top, bottom), std::max(left, right), std::max(top, bottom)};
    }
    Rect intersect(const Rect& o) const {
        return {std::max(left, o.left), std::max(top, o.top), std::min(right, o.right), std::min(bottom, o.bottom)};
    }
    Rect join(const Rect& o) const {
        if (empty()) return o;
        if (o.empty()) return *this;
        return {std::min(left, o.left), std::min(top, o.top), std::max(right, o.right), std::max(bottom, o.bottom)};
    }
    Rect outset(float dx, float dy) const { return {left - dx, top - dy, right + dx, bottom + dy}; }
    Rect offset(float dx, float dy) const { return {left + dx, top + dy, right + dx, bottom + dy}; }

    /// The whole pixels it touches, held to what an int can hold.
    IRect roundOut() const {
        return {toInt(std::floor(left)), toInt(std::floor(top)), toInt(std::ceil(right)), toInt(std::ceil(bottom))};
    }
    /// The pixels whose centres are in it, the left and top edges with it.
    IRect round() const {
        return {toInt(std::ceil(left - 0.5f)), toInt(std::ceil(top - 0.5f)), toInt(std::ceil(right - 0.5f)),
                toInt(std::ceil(bottom - 0.5f))};
    }

private:
    static int toInt(float v) {
        constexpr float kMax = 1.0e9f;
        return std::isnan(v) ? 0 : static_cast<int>(std::clamp(v, -kMax, kMax));
    }
};

/// Corners in the order top-left, top-right, bottom-right, bottom-left.
struct RRect {
    Rect rect;
    Point radii[4];
    bool operator==(const RRect&) const = default;

    /// `rect` with the radii held to it: none negative, and all scaled down
    /// together where two along a side come to more than the side (CSS
    /// Backgrounds 3, 5.5).
    static RRect make(const Rect& rect, const Point (&radii)[4]);
    static RRect make(const Rect& rect, float rx, float ry) { return make(rect, {{rx, ry}, {rx, ry}, {rx, ry}, {rx, ry}}); }
    static RRect of(const Rect& rect) { return {rect, {}}; }

    bool isRect() const {
        return radii[0] == Point{} && radii[1] == Point{} && radii[2] == Point{} && radii[3] == Point{};
    }
};

/// x' = (a x + c y + e) / w, y' = (b x + d y + f) / w, w = g x + h y + i.
/// a..f are CSS's matrix(a, b, c, d, e, f).
struct Matrix {
    float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    float g = 0, h = 0, i = 1;
    bool operator==(const Matrix&) const = default;

    static Matrix translate(float x, float y) { return {1, 0, 0, 1, x, y}; }
    static Matrix scale(float x, float y) { return {x, 0, 0, y, 0, 0}; }
    static Matrix rotate(float radians) {
        const float s = std::sin(radians), k = std::cos(radians);
        return {k, s, -s, k, 0, 0};
    }
    /// The 2D part of a 4x4 (column-major), acting on the z = 0 plane.
    static Matrix from4x4(const float m[16]) { return {m[0], m[1], m[4], m[5], m[12], m[13], m[3], m[7], m[15]}; }

    bool perspective() const { return g != 0 || h != 0 || i != 1; }
    bool isTranslate() const { return a == 1 && b == 0 && c == 0 && d == 1 && !perspective(); }
    bool isIdentity() const { return isTranslate() && e == 0 && f == 0; }
    /// Rectangles stay rectangles: scale and translation, or those with a
    /// quarter turn.
    bool isScaleTranslate() const { return b == 0 && c == 0 && !perspective(); }
    bool keepsRects() const { return ((b == 0 && c == 0) || (a == 0 && d == 0)) && !perspective(); }
    float determinant() const {
        return a * (d * i - f * h) - c * (b * i - f * g) + e * (b * h - d * g);
    }
    /// How much lengths grow, on average.
    float meanScale() const { return std::sqrt(std::fabs(a * d - b * c)); }
    /// How much the most stretched direction grows.
    float maxScale() const;

    /// `this` applied after `m`.
    Matrix operator*(const Matrix& m) const;
    /// The identity when it has no inverse; `ok` says which.
    Matrix inverse(bool* ok = nullptr) const;

    Point map(Point p) const {
        const float x = a * p.x + c * p.y + e, y = b * p.x + d * p.y + f;
        if (!perspective()) return {x, y};
        const float w = g * p.x + h * p.y + i;
        const float k = w != 0 ? 1.0f / w : 0.0f;
        return {x * k, y * k};
    }
    Point mapVector(Point p) const { return {a * p.x + c * p.y, b * p.x + d * p.y}; }
    /// The bounds of the mapped rectangle (of what lies before the eye, for a
    /// perspective).
    Rect map(const Rect& r) const;
};

} // namespace bro::gfx
