// Vectors and symmetric matrices, in doubles, for the thin things and the water.
#pragma once

#include "box3d/math_functions.h"

#include <cmath>

namespace bro::dynamics::thin_detail {

struct D3 {
    double x = 0, y = 0, z = 0;
};
inline D3 operator+(D3 a, D3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline D3 operator-(D3 a, D3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline D3 operator*(D3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline D3& operator+=(D3& a, D3 b) { return a = a + b; }
inline double dot(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline D3 cross(D3 a, D3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double length(D3 a) { return std::sqrt(dot(a, a)); }
inline D3 of(const double* p) { return {p[0], p[1], p[2]}; }
inline D3 of(b3Vec3 p) { return {p.x, p.y, p.z}; }
inline b3Vec3 toB3(D3 a) { return {static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z)}; }

// How far `r` goes as it turns about `by` (its length the angle). In a series, not by the
// library's sine, which is not the same on every machine.
inline D3 turnedBy(D3 by, D3 r) {
    const double q = dot(by, by), whole = 6.283185307179586;
    if (q > 9.9) {  // more than half way round: as it is with whole turns left out
        const double a = std::sqrt(q), left = a - whole * std::round(a / whole);
        return turnedBy(by * (left / a), r);
    }
    double s = 0, c = 0;  // sin(a) / a and (1 - cos(a)) / a^2
    for (int i = q < 1e-3 ? 4 : 12; i > 0; i--) {   // (as many as a double can tell)
        s = 1 - s * q / ((2.0 * i) * (2.0 * i + 1));
        c = 1 - c * q / ((2.0 * i + 1) * (2.0 * i + 2));
    }
    const D3 side = cross(by, r);
    return side * s + cross(by, side) * (0.5 * c);
}

// A symmetric 3 x 3.
struct S3 {
    double xx = 0, xy = 0, xz = 0, yy = 0, yz = 0, zz = 0;
    D3 operator*(D3 v) const { return {xx * v.x + xy * v.y + xz * v.z, xy * v.x + yy * v.y + yz * v.z, xz * v.x + yz * v.y + zz * v.z}; }
    S3& operator+=(const S3& o) {
        xx += o.xx; xy += o.xy; xz += o.xz; yy += o.yy; yz += o.yz; zz += o.zz;
        return *this;
    }
    S3 operator*(double s) const { return {xx * s, xy * s, xz * s, yy * s, yz * s, zz * s}; }
    // `along` in the direction n (of length 1) and `across` in every other.
    static S3 about(D3 n, double along, double across) {
        const double d = along - across;
        return {across + d * n.x * n.x, d * n.x * n.y, d * n.x * n.z, across + d * n.y * n.y, d * n.y * n.z, across + d * n.z * n.z};
    }
    S3 inverse() const {
        const double a = yy * zz - yz * yz, b = xz * yz - xy * zz, c = xy * yz - xz * yy, i = 1 / (xx * a + xy * b + xz * c);
        return {a * i, b * i, c * i, (xx * zz - xz * xz) * i, (xy * xz - xx * yz) * i, (xx * yy - xy * xy) * i};
    }
};

// L D L^T of an S3: what solves by it stays right where one direction is stiffer than the others
// by more than the square root of what a double tells apart, which its inverse does not.
struct F3 {
    double a = 0, b = 0, c = 0, i0 = 0, i1 = 0, i2 = 0;  // L's three, D's three over one
    F3() = default;
    explicit F3(const S3& s) {
        i0 = 1 / s.xx;
        a = s.xy * i0;
        b = s.xz * i0;
        i1 = 1 / (s.yy - a * s.xy);
        const double t = s.yz - a * s.xz;
        c = t * i1;
        i2 = 1 / (s.zz - b * s.xz - c * t);
    }
    D3 solve(D3 v) const {
        const double y = v.y - a * v.x, z = (v.z - b * v.x - c * y) * i2, w = y * i1 - c * z;
        return {v.x * i0 - a * w - b * z, w, z};
    }
};

}  // namespace bro::dynamics::thin_detail
