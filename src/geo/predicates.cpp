#include "geo/predicates.h"

#include <cmath>

// A product joined to the sum after it would be rounded once, not twice, and the
// parts below would no longer add up. (CMake sets the flag too, where there is one.)
#if defined(_MSC_VER) && !defined(__clang__)
#pragma fp_contract(off)
#elif defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

namespace bro::geo {

namespace {

/// A number as a sum of at most N doubles that do not overlap, the smallest first.
template <int N>
struct Parts {
    int n = 0;
    double v[N];
    void put(double x) {
        if (x != 0) v[n++] = x;
    }
    double sign() const { return n ? v[n - 1] : 0; }  // the largest part decides
};

inline void twoSum(double a, double b, double& s, double& e) {
    s = a + b;
    const double t = s - a;
    e = (a - (s - t)) + (b - t);
}
inline void twoProduct(double a, double b, double& p, double& e) {
    p = a * b;
    e = std::fma(a, b, -p);
}

Parts<2> less(double a, double b) {
    double s, e;
    twoSum(a, -b, s, e);
    Parts<2> out;
    out.put(e);
    out.put(s);
    return out;
}

template <int N, int M>
Parts<N + M> plus(const Parts<N>& a, const Parts<M>& b, double sign = 1) {
    Parts<N + M> out;
    int i = 0, j = 0;
    double sum = 0, e = 0;
    bool any = false;
    while (i < a.n || j < b.n) {
        const bool first = j == b.n || (i < a.n && std::fabs(a.v[i]) < std::fabs(b.v[j]));
        const double next = first ? a.v[i++] : sign * b.v[j++];
        if (!any) {
            sum = next, any = true;
            continue;
        }
        twoSum(sum, next, sum, e);
        out.put(e);
    }
    out.put(sum);
    return out;
}

template <int N>
Parts<2 * N> times(const Parts<N>& a, double b) {
    Parts<2 * N> out;
    if (!a.n) return out;
    double sum, e;
    twoProduct(a.v[0], b, sum, e);
    out.put(e);
    for (int i = 1; i < a.n; ++i) {
        double p, q;
        twoProduct(a.v[i], b, p, q);
        twoSum(sum, q, sum, e);
        out.put(e);
        twoSum(p, sum, sum, e);
        out.put(e);
    }
    out.put(sum);
    return out;
}

template <int N, int M>
Parts<2 * N * M> product(const Parts<N>& a, const Parts<M>& b) {
    Parts<2 * N * M> out;
    for (int j = 0; j < b.n; ++j) {
        const auto more = plus(out, times(a, b.v[j]));
        out.n = 0;
        for (int k = 0; k < more.n; ++k) out.put(more.v[k]);
    }
    return out;
}

/// ax by - ay bx
Parts<16> cross(const Parts<2>& ax, const Parts<2>& ay, const Parts<2>& bx, const Parts<2>& by) { return plus(product(ax, by), product(ay, bx), -1); }

double orientExactly(Pt a, Pt b, Pt c) { return cross(less(a.x, c.x), less(a.y, c.y), less(b.x, c.x), less(b.y, c.y)).sign(); }

double inCircleExactly(Pt a, Pt b, Pt c, Pt d) {
    const Parts<2> ax = less(a.x, d.x), ay = less(a.y, d.y), bx = less(b.x, d.x), by = less(b.y, d.y), cx = less(c.x, d.x), cy = less(c.y, d.y);
    const auto lift = [](const Parts<2>& x, const Parts<2>& y) { return plus(product(x, x), product(y, y)); };
    const auto one = product(cross(bx, by, cx, cy), lift(ax, ay)), two = product(cross(cx, cy, ax, ay), lift(bx, by)), three = product(cross(ax, ay, bx, by), lift(cx, cy));
    return plus(plus(one, two), three).sign();
}

}  // namespace

double exactOrient(Pt a, Pt b, Pt c) {
    const double l = (a.x - c.x) * (b.y - c.y), r = (a.y - c.y) * (b.x - c.x), d = l - r;
    if (std::fabs(d) > 3.3306690738754716e-16 * (std::fabs(l) + std::fabs(r))) return d;
    return orientExactly(a, b, c);
}

double exactInCircle(Pt a, Pt b, Pt c, Pt d) {
    const double ax = a.x - d.x, ay = a.y - d.y, bx = b.x - d.x, by = b.y - d.y, cx = c.x - d.x, cy = c.y - d.y;
    const double bc = bx * cy, cb = cx * by, ca = cx * ay, ac = ax * cy, ab = ax * by, ba = bx * ay;
    const double al = ax * ax + ay * ay, bl = bx * bx + by * by, cl = cx * cx + cy * cy;
    const double det = al * (bc - cb) + bl * (ca - ac) + cl * (ab - ba);
    const double size = al * (std::fabs(bc) + std::fabs(cb)) + bl * (std::fabs(ca) + std::fabs(ac)) + cl * (std::fabs(ab) + std::fabs(ba));
    if (std::fabs(det) > 1.1102230246251577e-15 * size) return det;
    return inCircleExactly(a, b, c, d);
}

}  // namespace bro::geo
