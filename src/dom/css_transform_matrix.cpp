#include "dom/css_transform_matrix.h"

#include "dom/length_sum.h"

#include <css/math_functions.h>
#include <css/transform.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>

namespace bro::dom {

namespace {

constexpr double kPi = 3.14159265358979323846;

// What a float matrix leaves of a zero (sin(360deg) is 1.7e-7).
constexpr double kNoise = 1e-6;

// A determinant that is zero. (Of scale3d(0.0001, 0.0001, 0.0001) it is 1e-12.)
constexpr double kSingular = 1e-20;

std::string num(double v) { return htmlayout::css::cssNumber(std::abs(v) < 5e-7 ? 0.0 : v); }

// Column-major 4x4, m[col*4 + row], as htmlayout::css::Matrix3D.
using M4 = std::array<double, 16>;

M4 parse(const std::string& list, float w, float h) {
    const htmlayout::css::Matrix3D m = htmlayout::css::parseTransform3D(list, w, h);
    M4 r;
    for (size_t i = 0; i < 16; ++i) r[i] = m.m[i];
    return r;
}

M4 identity4() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; }

double at(const M4& m, int row, int col) { return m[static_cast<size_t>(col * 4 + row)]; }
void put(M4& m, int row, int col, double v) { m[static_cast<size_t>(col * 4 + row)] = v; }

M4 mul(const M4& a, const M4& b) {
    M4 r{};
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row) {
            double v = 0;
            for (int k = 0; k < 4; ++k) v += at(a, row, k) * at(b, k, c);
            put(r, row, c, v);
        }
    return r;
}

double dot3(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

void cross3(const double* a, const double* b, double* out) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

bool isFlat(const M4& m) {
    static constexpr int kThird[] = {2, 3, 6, 7, 8, 9, 11, 14};
    return std::all_of(std::begin(kThird), std::end(kThird),
                       [&](int i) { return std::abs(m[static_cast<size_t>(i)]) < kNoise; }) &&
           std::abs(m[10] - 1) < kNoise && std::abs(m[15] - 1) < kNoise;
}

// ---------------------------------------------------------------------------
// Two dimensions: T · R(angle) · [1 skew; 0 1] · S
// ---------------------------------------------------------------------------

struct Flat {
    double x = 0, y = 0;
    double sx = 1, sy = 1;
    double skew = 0;
    double degrees = 0;
};

bool takeApart(const M4& m, Flat& f) {
    const double a = m[0], b = m[1], c = m[4], d = m[5];
    const double det = a * d - b * c;
    if (std::abs(det) < kSingular) return false;
    f.x = m[12];
    f.y = m[13];
    f.sx = std::hypot(a, b);
    // One axis is flipped: the one whose unit vector the matrix moves more.
    if (det < 0 && a < d) f.sx = -f.sx;
    const double ux = a / f.sx, uy = b / f.sx;
    f.sy = det / f.sx;
    f.skew = (c * ux + d * uy) / f.sy;
    f.degrees = std::atan2(uy, ux) * 180.0 / kPi;
    return true;
}

M4 putTogether(const Flat& f) {
    const double r = f.degrees * kPi / 180.0, cs = std::cos(r), sn = std::sin(r);
    M4 m = identity4();
    m[0] = cs * f.sx;
    m[1] = sn * f.sx;
    m[4] = (cs * f.skew - sn) * f.sy;
    m[5] = (sn * f.skew + cs) * f.sy;
    m[12] = f.x;
    m[13] = f.y;
    return m;
}

Flat mix(Flat a, Flat b, double t) {
    // One flipped along x and one along y: half a turn between them, not two flips.
    if ((a.sx < 0 && b.sy < 0) || (a.sy < 0 && b.sx < 0)) {
        a.sx = -a.sx;
        a.sy = -a.sy;
        a.degrees += a.degrees < 0 ? 180 : -180;
    }
    // The short way around.
    if (a.degrees - b.degrees > 180) a.degrees -= 360;
    else if (b.degrees - a.degrees > 180) b.degrees -= 360;
    const auto l = [t](double x, double y) { return x + (y - x) * t; };
    Flat f;
    f.x = l(a.x, b.x);
    f.y = l(a.y, b.y);
    f.sx = l(a.sx, b.sx);
    f.sy = l(a.sy, b.sy);
    f.skew = l(a.skew, b.skew);
    f.degrees = l(a.degrees, b.degrees);
    return f;
}

// ---------------------------------------------------------------------------
// Three dimensions: P · T · R · K · S, P the perspective, K the skews
// ---------------------------------------------------------------------------

struct Solid {
    double translate[3] = {0, 0, 0};
    double scale[3] = {1, 1, 1};
    double skew[3] = {0, 0, 0};  // XY, XZ, YZ
    double perspective[4] = {0, 0, 0, 1};
    double quat[4] = {0, 0, 0, 1};  // x, y, z, w
};

bool takeApart(M4 m, Solid& d) {
    if (m[15] == 0) return false;
    const double w = m[15];
    for (double& v : m) v /= w;

    double col[3][3];
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r) col[c][r] = at(m, r, c);
    for (int i = 0; i < 3; ++i) d.translate[i] = at(m, i, 3);
    double across[3];
    cross3(col[1], col[2], across);
    const double det = dot3(col[0], across);
    if (std::abs(det) < kSingular) return false;

    if (m[3] != 0 || m[7] != 0 || m[11] != 0) {
        // The bottom row is p · [A t; 0 1]: p's first three are bottom · A⁻¹,
        // whose rows are the crosses of A's columns over the determinant.
        double inverse[3][3];
        cross3(col[1], col[2], inverse[0]);
        cross3(col[2], col[0], inverse[1]);
        cross3(col[0], col[1], inverse[2]);
        const double bottom[3] = {m[3], m[7], m[11]};
        for (int c = 0; c < 3; ++c) {
            d.perspective[c] = 0;
            for (int r = 0; r < 3; ++r) d.perspective[c] += bottom[r] * inverse[r][c] / det;
        }
        d.perspective[3] = 1 - dot3(d.perspective, d.translate);
    }

    const auto normalize = [](double* v) {
        const double l = std::sqrt(dot3(v, v));
        if (l != 0)
            for (int i = 0; i < 3; ++i) v[i] /= l;
        return l;
    };
    const auto takeOut = [](double* v, const double* along, double much) {
        for (int i = 0; i < 3; ++i) v[i] -= along[i] * much;
    };
    d.scale[0] = normalize(col[0]);
    d.skew[0] = dot3(col[0], col[1]);
    takeOut(col[1], col[0], d.skew[0]);
    d.scale[1] = normalize(col[1]);
    d.skew[1] = dot3(col[0], col[2]);
    takeOut(col[2], col[0], d.skew[1]);
    d.skew[2] = dot3(col[1], col[2]);
    takeOut(col[2], col[1], d.skew[2]);
    d.scale[2] = normalize(col[2]);
    if (d.scale[1] == 0 || d.scale[2] == 0) return false;
    d.skew[0] /= d.scale[1];
    d.skew[1] /= d.scale[2];
    d.skew[2] /= d.scale[2];
    // A left-handed basis is a rotation once everything is negated.
    if (det < 0)
        for (int i = 0; i < 3; ++i) {
            d.scale[i] = -d.scale[i];
            for (double& v : col[i]) v = -v;
        }
    const auto R = [&](int row, int c) { return col[c][row]; };
    d.quat[0] = 0.5 * std::sqrt(std::max(1 + R(0, 0) - R(1, 1) - R(2, 2), 0.0));
    d.quat[1] = 0.5 * std::sqrt(std::max(1 - R(0, 0) + R(1, 1) - R(2, 2), 0.0));
    d.quat[2] = 0.5 * std::sqrt(std::max(1 - R(0, 0) - R(1, 1) + R(2, 2), 0.0));
    d.quat[3] = 0.5 * std::sqrt(std::max(1 + R(0, 0) + R(1, 1) + R(2, 2), 0.0));
    if (R(2, 1) < R(1, 2)) d.quat[0] = -d.quat[0];
    if (R(0, 2) < R(2, 0)) d.quat[1] = -d.quat[1];
    if (R(1, 0) < R(0, 1)) d.quat[2] = -d.quat[2];
    return true;
}

M4 putTogether(const Solid& d) {
    M4 P = identity4();
    for (int i = 0; i < 4; ++i) put(P, 3, i, d.perspective[i]);
    M4 T = identity4();
    for (int i = 0; i < 3; ++i) put(T, i, 3, d.translate[i]);
    const double x = d.quat[0], y = d.quat[1], z = d.quat[2], w = d.quat[3];
    M4 R = identity4();
    put(R, 0, 0, 1 - 2 * (y * y + z * z));
    put(R, 0, 1, 2 * (x * y - z * w));
    put(R, 0, 2, 2 * (x * z + y * w));
    put(R, 1, 0, 2 * (x * y + z * w));
    put(R, 1, 1, 1 - 2 * (x * x + z * z));
    put(R, 1, 2, 2 * (y * z - x * w));
    put(R, 2, 0, 2 * (x * z - y * w));
    put(R, 2, 1, 2 * (y * z + x * w));
    put(R, 2, 2, 1 - 2 * (x * x + y * y));
    M4 K = identity4();
    put(K, 0, 1, d.skew[0]);
    put(K, 0, 2, d.skew[1]);
    put(K, 1, 2, d.skew[2]);
    M4 S = identity4();
    for (int i = 0; i < 3; ++i) put(S, i, i, d.scale[i]);
    return mul(mul(mul(mul(P, T), R), K), S);
}

Solid mix(const Solid& a, const Solid& b, double t) {
    const auto l = [t](double x, double y) { return x + (y - x) * t; };
    Solid r;
    for (int i = 0; i < 3; ++i) {
        r.translate[i] = l(a.translate[i], b.translate[i]);
        r.scale[i] = l(a.scale[i], b.scale[i]);
        r.skew[i] = l(a.skew[i], b.skew[i]);
    }
    for (int i = 0; i < 4; ++i) r.perspective[i] = l(a.perspective[i], b.perspective[i]);
    double product = 0;
    for (int i = 0; i < 4; ++i) product += a.quat[i] * b.quat[i];
    product = std::clamp(product, -1.0, 1.0);
    if (std::abs(product) >= 1.0) {
        for (int i = 0; i < 4; ++i) r.quat[i] = a.quat[i];
        return r;
    }
    const double theta = std::acos(product);
    const double wb = std::sin(t * theta) / std::sqrt(1 - product * product);
    const double wa = std::cos(t * theta) - product * wb;
    for (int i = 0; i < 4; ++i) r.quat[i] = a.quat[i] * wa + b.quat[i] * wb;
    return r;
}

// ---------------------------------------------------------------------------
// Percentages: only the translation can hold them, and it is linear in the
// box's two sides, so it is known for every box from three.
// ---------------------------------------------------------------------------

struct Shares {
    double ofWidth[3] = {0, 0, 0};  // of each axis, as a fraction
    double ofHeight[3] = {0, 0, 0};
    bool any = false;
};

Shares sharesOf(const std::string& list, const M4& m) {
    Shares s;
    if (list.find('%') == std::string::npos) return s;
    // (Wide enough boxes that the fractions keep their digits in a float.)
    constexpr float kSide = 1024;
    const M4 w = parse(list, kSide, 0), h = parse(list, 0, kSide);
    for (int i = 0; i < 3; ++i) {
        s.ofWidth[i] = (at(w, i, 3) - at(m, i, 3)) / static_cast<double>(kSide);
        s.ofHeight[i] = (at(h, i, 3) - at(m, i, 3)) / static_cast<double>(kSide);
        s.any = s.any || std::abs(s.ofWidth[i]) > 1e-7 || std::abs(s.ofHeight[i]) > 1e-7;
    }
    return s;
}

// The translation written ahead of the rest. A percentage is of the width
// along x and of the height along y; one that has been turned into another
// axis is written along its own and turned with it.
std::string sharedTranslation(const Shares& s, double x, double y) {
    LengthSum tx{x, s.ofWidth[0] * 100, true}, ty{y, s.ofHeight[1] * 100, true};
    std::string out = "translate(" + tx.text() + ", " + ty.text() + ")";
    const auto turned = [&](const char* turn, const std::string& move, const char* back) {
        out += std::string(" ") + turn + " " + move + " " + back;
    };
    const auto share = [](double v) { return htmlayout::css::cssNumber(v * 100) + "%"; };
    const auto there = [](double v) { return std::abs(v) > 1e-7; };
    if (there(s.ofHeight[0]) || there(s.ofWidth[1]))
        turned("rotate(90deg)", "translate(" + share(s.ofWidth[1]) + ", " + share(-s.ofHeight[0]) + ")", "rotate(-90deg)");
    if (there(s.ofWidth[2])) turned("rotateY(-90deg)", "translateX(" + share(s.ofWidth[2]) + ")", "rotateY(90deg)");
    if (there(s.ofHeight[2])) turned("rotateX(90deg)", "translateY(" + share(s.ofHeight[2]) + ")", "rotateX(-90deg)");
    return out + " ";
}

std::string written(const M4& m) {
    std::string out;
    if (isFlat(m)) {
        out = "matrix(";
        for (const size_t i : {0, 1, 4, 5, 12, 13}) out += (i ? ", " : "") + num(m[i]);
    } else {
        out = "matrix3d(";
        for (size_t i = 0; i < 16; ++i) out += (i ? ", " : "") + num(m[i]);
    }
    return out + ")";
}

}  // namespace

AxisAngle mixRotations(const AxisAngle& a, const AxisAngle& b, double t) {
    AxisAngle r = a;
    // (No turn at all has no axis of its own.)
    if (a.degrees == 0) std::copy(b.axis, b.axis + 3, r.axis);
    if (a.degrees == 0 || b.degrees == 0 || dot3(a.axis, b.axis) > 1 - 1e-6) {
        r.degrees = a.degrees + (b.degrees - a.degrees) * t;
        return r;
    }
    double q[2][4];
    const AxisAngle* ends[2] = {&a, &b};
    for (int k = 0; k < 2; ++k) {
        const double half = ends[k]->degrees * kPi / 360.0;
        for (int i = 0; i < 3; ++i) q[k][i] = ends[k]->axis[i] * std::sin(half);
        q[k][3] = std::cos(half);
    }
    double c = 0;
    for (int i = 0; i < 4; ++i) c += q[0][i] * q[1][i];
    if (c < 0) {
        c = -c;
        for (double& v : q[1]) v = -v;
    }
    const double angle = std::acos(std::min(c, 1.0)), s = std::sin(angle);
    const double wa = s > 1e-6 ? std::sin((1 - t) * angle) / s : 1 - t;
    const double wb = s > 1e-6 ? std::sin(t * angle) / s : t;
    double m[4];
    for (int i = 0; i < 4; ++i) m[i] = q[0][i] * wa + q[1][i] * wb;
    const double half = std::sqrt(dot3(m, m));
    r = AxisAngle{};
    if (half > 1e-9) {
        r.degrees = 2 * std::atan2(half, m[3]) * 180.0 / kPi;
        for (int i = 0; i < 3; ++i) r.axis[i] = m[i] / half;
    }
    return r;
}

bool mixTransformMatrices(const std::string& from, const std::string& to, double t, std::string& out) {
    const M4 ma = parse(from, 0, 0), mb = parse(to, 0, 0);
    const Shares sa = sharesOf(from, ma), sb = sharesOf(to, mb);
    M4 r;
    if (isFlat(ma) && isFlat(mb)) {
        Flat a, b;
        if (!takeApart(ma, a) || !takeApart(mb, b)) return false;
        r = putTogether(mix(a, b, t));
    } else {
        Solid a, b;
        if (!takeApart(ma, a) || !takeApart(mb, b)) return false;
        r = putTogether(mix(a, b, t));
    }
    std::string ahead;
    if (sa.any || sb.any) {
        // Under a perspective the box's share is in the bottom row as well.
        for (const int i : {3, 7, 11})
            if (std::abs(ma[static_cast<size_t>(i)]) > kNoise || std::abs(mb[static_cast<size_t>(i)]) > kNoise) return false;
        Shares s;
        for (int i = 0; i < 3; ++i) {
            s.ofWidth[i] = sa.ofWidth[i] + (sb.ofWidth[i] - sa.ofWidth[i]) * t;
            s.ofHeight[i] = sa.ofHeight[i] + (sb.ofHeight[i] - sa.ofHeight[i]) * t;
        }
        ahead = sharedTranslation(s, r[12], r[13]);
        r[12] = r[13] = 0;
    }
    out = ahead + written(r);
    return true;
}

}  // namespace bro::dom
