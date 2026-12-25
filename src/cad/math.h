#pragma once

// Vectors, frames and motions of the solid modeller, in doubles. Lengths are in
// the model's unit (millimetres in the files that name one), angles in radians.
// Errors in this module are std::runtime_error with a sentence to show.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace bro::cad {

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kTau = 2 * kPi;
inline constexpr double kInf = std::numeric_limits<double>::infinity();
/// Surfaces and points nearer than this are the same one.
inline constexpr double kTol = 1e-6;
/// Facets of a full turn. The same for every radius and counted from the same
/// direction about an axis, so that cylinders that coincide have the same facets.
inline constexpr int kTurn = 72;
inline constexpr double kStep = kTau / kTurn;

[[noreturn]] inline void fail(const std::string& why) { throw std::runtime_error(why); }

struct V2 {
    double x = 0, y = 0;
};
inline V2 operator+(V2 a, V2 b) { return {a.x + b.x, a.y + b.y}; }
inline V2 operator-(V2 a, V2 b) { return {a.x - b.x, a.y - b.y}; }
inline V2 operator*(V2 a, double s) { return {a.x * s, a.y * s}; }
inline double dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }
inline double cross(V2 a, V2 b) { return a.x * b.y - a.y * b.x; }
inline double len(V2 a) { return std::sqrt(dot(a, a)); }
inline V2 norm(V2 a) {
    const double l = len(a);
    return l > 0 ? V2{a.x / l, a.y / l} : V2{};
}

struct V3 {
    double x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator-(V3 a) { return {-a.x, -a.y, -a.z}; }
inline V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline V3& operator+=(V3& a, V3 b) { return a = a + b; }
inline double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double len(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 norm(V3 a) {
    const double l = len(a);
    return l > 0 ? a * (1 / l) : V3{};
}
inline V3 lerp(V3 a, V3 b, double t) { return a * (1 - t) + b * t; }
inline bool finite(V3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

/// The direction square to `z` that angles about it are counted from: one and
/// the same for z and -z.
inline V3 square(V3 z) {
    const V3 e = std::abs(z.x) < 0.9 ? V3{1, 0, 0} : V3{0, 1, 0};
    return norm(e - z * dot(z, e));
}

/// A right-handed place in space.
struct Frame {
    V3 o, x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
    V3 at(double u, double v, double w = 0) const { return o + x * u + y * v + z * w; }
    V3 dir(double u, double v, double w = 0) const { return x * u + y * v + z * w; }
    V3 local(V3 p) const {
        const V3 d = p - o;
        return {dot(d, x), dot(d, y), dot(d, z)};
    }
    static Frame axis(V3 o, V3 z) {
        Frame f;
        f.o = o;
        f.z = norm(z);
        f.x = square(f.z);
        f.y = cross(f.z, f.x);
        return f;
    }
    static Frame make(V3 o, V3 x, V3 z) {
        Frame f;
        f.o = o;
        f.z = norm(z);
        f.x = norm(x - f.z * dot(x, f.z));
        if (len(f.x) < 0.5) f.x = square(f.z);
        f.y = cross(f.z, f.x);
        return f;
    }
};

/// Turned about a line.
inline V3 turned(V3 v, V3 axis, double a) {
    const double c = std::cos(a), s = std::sin(a);
    return v * c + cross(axis, v) * s + axis * (dot(axis, v) * (1 - c));
}
inline V3 turnedAbout(V3 p, V3 o, V3 axis, double a) { return o + turned(p - o, axis, a); }

/// A motion, with one scale for all directions, and perhaps a reflection.
struct Motion {
    V3 x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1}, t;
    V3 point(V3 p) const { return x * p.x + y * p.y + z * p.z + t; }
    V3 dir(V3 d) const { return x * d.x + y * d.y + z * d.z; }
    double scale() const { return len(x); }
    bool mirrored() const { return dot(cross(x, y), z) < 0; }
    /// Moved and turned, with every length as it was.
    bool rigid() const { return valid() && std::abs(scale() - 1) < 1e-12 && !mirrored(); }
    bool valid() const {
        const double s = len(x);
        return s > 1e-9 && std::abs(len(y) - s) < 1e-9 * s && std::abs(len(z) - s) < 1e-9 * s && std::abs(dot(x, y)) < 1e-9 * s * s &&
               std::abs(dot(y, z)) < 1e-9 * s * s && std::abs(dot(x, z)) < 1e-9 * s * s;
    }
};
/// `a`, and `b` after it.
inline Motion then(const Motion& a, const Motion& b) { return {b.dir(a.x), b.dir(a.y), b.dir(a.z), b.point(a.t)}; }
/// The way back.
inline Motion inverse(const Motion& m) {
    const double k = 1 / dot(m.x, m.x);
    Motion r{V3{m.x.x, m.y.x, m.z.x} * k, V3{m.x.y, m.y.y, m.z.y} * k, V3{m.x.z, m.y.z, m.z.z} * k, {}};
    r.t = r.dir(m.t) * -1;
    return r;
}

struct Bounds {
    V3 lo{kInf, kInf, kInf}, hi{-kInf, -kInf, -kInf};
    void add(V3 p) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    bool empty() const { return !(lo.x <= hi.x); }
    double size() const { return empty() ? 0 : len(hi - lo); }
    bool meets(const Bounds& b, double by = 0) const {
        return lo.x <= b.hi.x + by && b.lo.x <= hi.x + by && lo.y <= b.hi.y + by && b.lo.y <= hi.y + by && lo.z <= b.hi.z + by && b.lo.z <= hi.z + by;
    }
};

/// An angle brought to [from, from + a turn).
inline double turnFrom(double a, double from) {
    a = std::fmod(a - from, kTau);
    if (a < 0) a += kTau;
    return from + a;
}

/// The shortest x with sum over rows of (n.x + d)^2 least: what steps a point onto
/// several surfaces at once. Directions the rows hardly speak of are left alone.
class LeastStep {
public:
    void row(V3 n, double d) {
        const double v[3] = {n.x, n.y, n.z};
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) a_[i][j] += v[i] * v[j];
            b_[i] -= v[i] * d;
        }
    }
    V3 solve(double cut = 1e-10) const {
        // Jacobi's rotations make the 3 x 3 diagonal.
        double a[3][3], q[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        std::copy(&a_[0][0], &a_[0][0] + 9, &a[0][0]);
        for (int sweep = 0; sweep < 24; ++sweep) {
            const double off = a[0][1] * a[0][1] + a[0][2] * a[0][2] + a[1][2] * a[1][2];
            if (off < 1e-30) break;
            for (int i = 0; i < 2; ++i)
                for (int j = i + 1; j < 3; ++j) {
                    if (std::abs(a[i][j]) < 1e-300) continue;
                    const double th = (a[j][j] - a[i][i]) / (2 * a[i][j]);
                    const double t = (th >= 0 ? 1.0 : -1.0) / (std::abs(th) + std::sqrt(th * th + 1));
                    const double c = 1 / std::sqrt(t * t + 1), s = t * c;
                    for (int k = 0; k < 3; ++k) {
                        const double p = a[k][i], r = a[k][j];
                        a[k][i] = c * p - s * r;
                        a[k][j] = s * p + c * r;
                    }
                    for (int k = 0; k < 3; ++k) {
                        const double p = a[i][k], r = a[j][k];
                        a[i][k] = c * p - s * r;
                        a[j][k] = s * p + c * r;
                    }
                    for (int k = 0; k < 3; ++k) {
                        const double p = q[k][i], r = q[k][j];
                        q[k][i] = c * p - s * r;
                        q[k][j] = s * p + c * r;
                    }
                }
        }
        const double most = std::max({a[0][0], a[1][1], a[2][2]});
        double x[3] = {0, 0, 0};
        for (int k = 0; k < 3; ++k) {
            if (!(a[k][k] > most * cut)) continue;
            const double w = (q[0][k] * b_[0] + q[1][k] * b_[1] + q[2][k] * b_[2]) / a[k][k];
            for (int i = 0; i < 3; ++i) x[i] += q[i][k] * w;
        }
        return {x[0], x[1], x[2]};
    }

private:
    double a_[3][3] = {}, b_[3] = {};
};

}  // namespace bro::cad
