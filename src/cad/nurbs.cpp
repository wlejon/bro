#include "cad/nurbs.h"

namespace bro::cad {

namespace {

constexpr int kMaxDegree = 15;

size_t spanOf(const std::vector<double>& k, int p, size_t n, double t) {
    if (t >= k[n]) {
        size_t s = n - 1;
        while (s > static_cast<size_t>(p) && k[s] >= k[s + 1]) --s;
        return s;
    }
    const auto it = std::upper_bound(k.begin() + p, k.begin() + static_cast<std::ptrdiff_t>(n) + 1, t);
    const auto s = static_cast<std::ptrdiff_t>(it - k.begin()) - 1;
    return static_cast<size_t>(std::clamp<std::ptrdiff_t>(s, p, static_cast<std::ptrdiff_t>(n) - 1));
}

// The p + 1 basis functions that are not zero on the span, and their slopes.
void basis(const std::vector<double>& k, int p, size_t s, double t, double* n, double* d) {
    double left[kMaxDegree + 1], right[kMaxDegree + 1], low[kMaxDegree + 1] = {};
    n[0] = 1;
    for (int j = 1; j <= p; ++j) {
        if (j == p) std::copy(n, n + p, low);
        left[j] = t - k[s + 1 - static_cast<size_t>(j)];
        right[j] = k[s + static_cast<size_t>(j)] - t;
        double saved = 0;
        for (int r = 0; r < j; ++r) {
            const double w = right[r + 1] + left[j - r];
            const double q = w != 0 ? n[r] / w : 0;
            n[r] = saved + right[r + 1] * q;
            saved = left[j - r] * q;
        }
        n[j] = saved;
    }
    if (!d) return;
    if (p == 0) {
        d[0] = 0;
        return;
    }
    for (int i = 0; i <= p; ++i) {
        const size_t a = s - static_cast<size_t>(p) + static_cast<size_t>(i);
        double v = 0;
        if (i > 0) {
            const double w = k[a + static_cast<size_t>(p)] - k[a];
            if (w > 0) v += low[i - 1] / w;
        }
        if (i < p) {
            const double w = k[a + static_cast<size_t>(p) + 1] - k[a + 1];
            if (w > 0) v -= low[i] / w;
        }
        d[i] = v * p;
    }
}

std::vector<double> clampedKnots(const std::vector<double>& at, int p) {
    // Averaged from the parameters, so that the interpolation has one answer.
    const size_t n = at.size();
    std::vector<double> k(n + static_cast<size_t>(p) + 1);
    for (int i = 0; i <= p; ++i) {
        k[static_cast<size_t>(i)] = at.front();
        k[n + static_cast<size_t>(i)] = at.back();
    }
    for (size_t j = 1; j + static_cast<size_t>(p) < n; ++j) {
        double s = 0;
        for (size_t i = j; i < j + static_cast<size_t>(p); ++i) s += at[i];
        k[j + static_cast<size_t>(p)] = s / p;
    }
    return k;
}

// Solves the banded system N P = Q in place, for several columns of points.
void interpolate(const std::vector<double>& k, int p, const std::vector<double>& at, std::vector<V3>& q, size_t stride, size_t count) {
    const size_t n = at.size();
    std::vector<double> m(n * n, 0.0);
    double b[kMaxDegree + 1];
    for (size_t i = 0; i < n; ++i) {
        const size_t s = spanOf(k, p, n, at[i]);
        basis(k, p, s, at[i], b, nullptr);
        for (int j = 0; j <= p; ++j) m[i * n + s - static_cast<size_t>(p) + static_cast<size_t>(j)] = b[j];
    }
    const size_t band = static_cast<size_t>(p) + 1;
    for (size_t c = 0; c < n; ++c) {
        size_t best = c;
        for (size_t r = c + 1; r < std::min(n, c + band); ++r)
            if (std::abs(m[r * n + c]) > std::abs(m[best * n + c])) best = r;
        if (std::abs(m[best * n + c]) < 1e-14) fail("the points are too close together for a spline through them");
        if (best != c) {
            for (size_t j = c; j < std::min(n, c + 2 * band); ++j) std::swap(m[c * n + j], m[best * n + j]);
            for (size_t l = 0; l < count; ++l) std::swap(q[c * stride + l], q[best * stride + l]);
        }
        for (size_t r = c + 1; r < std::min(n, c + band); ++r) {
            const double f = m[r * n + c] / m[c * n + c];
            if (f == 0) continue;
            for (size_t j = c; j < std::min(n, c + 2 * band); ++j) m[r * n + j] -= f * m[c * n + j];
            for (size_t l = 0; l < count; ++l) q[r * stride + l] = q[r * stride + l] - q[c * stride + l] * f;
        }
    }
    for (size_t c = n; c-- > 0;)
        for (size_t l = 0; l < count; ++l) {
            V3 v = q[c * stride + l];
            for (size_t j = c + 1; j < std::min(n, c + 2 * band); ++j) v = v - q[j * stride + l] * m[c * n + j];
            q[c * stride + l] = v * (1 / m[c * n + c]);
        }
}

}  // namespace

V3 NurbsCurve::at(double t, V3* d1) const {
    t = std::clamp(t, from(), to());
    double n[kMaxDegree + 1], d[kMaxDegree + 1];
    const size_t s = spanOf(knots, degree, points.size(), t);
    basis(knots, degree, s, t, n, d1 ? d : nullptr);
    V3 p, q;
    double w = 0, dw = 0;
    for (int i = 0; i <= degree; ++i) {
        const size_t a = s - static_cast<size_t>(degree) + static_cast<size_t>(i);
        const double g = weights[a] * n[i];
        p += points[a] * g;
        w += g;
        if (d1) {
            q += points[a] * (weights[a] * d[i]);
            dw += weights[a] * d[i];
        }
    }
    p = p * (1 / w);
    if (d1) *d1 = (q - p * dw) * (1 / w);
    return p;
}

double NurbsCurve::nearest(V3 p) const {
    const size_t n = std::max<size_t>(16, points.size() * 6);
    double best = kInf, t = from();
    for (size_t i = 0; i <= n; ++i) {
        const double u = from() + (to() - from()) * static_cast<double>(i) / static_cast<double>(n);
        const double d = len(at(u) - p);
        if (d < best) best = d, t = u;
    }
    for (int i = 0; i < 24; ++i) {
        V3 d;
        const V3 e = at(t, &d) - p;
        const double dd = dot(d, d);
        if (dd < 1e-30) break;
        const double next = std::clamp(t - dot(e, d) / dd, from(), to());
        const double moved = std::abs(next - t);
        t = next;
        if (moved < 1e-14 * (1 + std::abs(t))) break;
    }
    return t;
}

NurbsCurve NurbsCurve::line(V3 a, V3 b) {
    NurbsCurve c;
    c.degree = 1;
    c.knots = {0, 0, 1, 1};
    c.points = {a, b};
    c.weights = {1, 1};
    return c;
}

NurbsCurve NurbsCurve::arc(const Frame& f, double r, double a0, double sweep) {
    const int pieces = std::max(1, static_cast<int>(std::ceil(std::abs(sweep) / (kPi / 2) - 1e-9)));
    const double d = sweep / pieces, w = std::cos(d / 2);
    NurbsCurve c;
    c.degree = 2;
    c.knots = {0, 0, 0};
    for (int i = 0; i <= pieces; ++i) {
        const double a = a0 + d * i;
        if (i) {
            const double m = a - d / 2;
            c.points.push_back(f.at(r * std::cos(m) / w, r * std::sin(m) / w));
            c.weights.push_back(w);
        }
        c.points.push_back(f.at(r * std::cos(a), r * std::sin(a)));
        c.weights.push_back(1);
        if (i && i < pieces) c.knots.insert(c.knots.end(), 2, static_cast<double>(i));
    }
    c.knots.insert(c.knots.end(), 3, static_cast<double>(pieces));
    return c;
}

NurbsCurve NurbsCurve::through(const std::vector<V3>& pts, const std::vector<double>* given) {
    if (pts.size() < 2) fail("a spline needs two points or more");
    std::vector<double> at;
    if (given) at = *given;
    else {
        at.push_back(0);
        for (size_t i = 1; i < pts.size(); ++i) at.push_back(at.back() + std::max(len(pts[i] - pts[i - 1]), 1e-12));
    }
    NurbsCurve c;
    c.degree = static_cast<int>(std::min<size_t>(3, pts.size() - 1));
    c.knots = clampedKnots(at, c.degree);
    c.points = pts;
    c.weights.assign(pts.size(), 1.0);
    interpolate(c.knots, c.degree, at, c.points, 1, 1);
    return c;
}

V3 NurbsSurface::at(double u, double v, V3* su, V3* sv) const {
    u = std::clamp(u, u0(), u1());
    v = std::clamp(v, v0(), v1());
    double nu_[kMaxDegree + 1], dn[kMaxDegree + 1], nv_[kMaxDegree + 1], dm[kMaxDegree + 1];
    const size_t s = spanOf(ku, du, nu, u), t = spanOf(kv, dv, nv, v);
    basis(ku, du, s, u, nu_, dn);
    basis(kv, dv, t, v, nv_, dm);
    V3 p, pu, pv;
    double w = 0, wu = 0, wv = 0;
    for (int i = 0; i <= du; ++i) {
        const size_t a = s - static_cast<size_t>(du) + static_cast<size_t>(i);
        for (int j = 0; j <= dv; ++j) {
            const size_t k = a * nv + t - static_cast<size_t>(dv) + static_cast<size_t>(j);
            const double g = weights[k];
            const double b = g * nu_[i] * nv_[j], bu = g * dn[i] * nv_[j], bv = g * nu_[i] * dm[j];
            p += points[k] * b;
            pu += points[k] * bu;
            pv += points[k] * bv;
            w += b;
            wu += bu;
            wv += bv;
        }
    }
    p = p * (1 / w);
    if (su) *su = (pu - p * wu) * (1 / w);
    if (sv) *sv = (pv - p * wv) * (1 / w);
    return p;
}

void NurbsSurface::prepare() {
    su_ = std::clamp<size_t>(nu * 3, 12, 64);
    // A long one (a spring) has many along it, or a place is taken for one on the next coil.
    sv_ = std::clamp<size_t>(nv * 3, 12, 1024);
    seeds_.resize((su_ + 1) * (sv_ + 1));
    balls_.assign(sv_ + 1, {});
    for (size_t j = 0; j <= sv_; ++j) {
        V3* row = &seeds_[j * (su_ + 1)];
        Ball& ball = balls_[j];
        for (size_t i = 0; i <= su_; ++i) {
            row[i] = at(u0() + (u1() - u0()) * static_cast<double>(i) / static_cast<double>(su_), v0() + (v1() - v0()) * static_cast<double>(j) / static_cast<double>(sv_));
            ball.o += row[i] * (1.0 / static_cast<double>(su_ + 1));
        }
        for (size_t i = 0; i <= su_; ++i) ball.r = std::max(ball.r, len(row[i] - ball.o));
    }
    roundU_ = closedU();
    roundV_ = closedV();
}

V2 NurbsSurface::nearest(V3 p) const {
    double best = kInf, u = u0(), v = v0();
    const auto look = [&](size_t j) {
        const V3* row = &seeds_[j * (su_ + 1)];
        for (size_t i = 0; i <= su_; ++i) {
            const double d = len(row[i] - p);
            if (d >= best) continue;
            best = d;
            u = u0() + (u1() - u0()) * static_cast<double>(i) / static_cast<double>(su_);
            v = v0() + (v1() - v0()) * static_cast<double>(j) / static_cast<double>(sv_);
        }
    };
    // Row by row, those left out whose ball is further away than what is found.
    size_t first = 0;
    double least = kInf;
    for (size_t j = 0; j <= sv_; ++j) {
        const double d = std::abs(len(balls_[j].o - p) - balls_[j].r);
        if (d < least) least = d, first = j;
    }
    look(first);
    for (size_t j = 0; j <= sv_; ++j)
        if (j != first && len(balls_[j].o - p) - balls_[j].r < best) look(j);
    return nearest(p, {u, v});
}

V2 NurbsSurface::nearest(V3 p, V2 from) const {
    double u = from.x, v = from.y;
    const bool cu = roundU_, cv = roundV_;
    for (int k = 0; k < 40; ++k) {
        V3 a, b;
        const V3 e = at(u, v, &a, &b) - p;
        const double aa = dot(a, a), ab = dot(a, b), bb = dot(b, b), ea = dot(e, a), eb = dot(e, b);
        const double det = aa * bb - ab * ab;
        double x = 0, y = 0;
        if (det > 1e-14 * (aa * bb + 1e-300)) x = -(ea * bb - eb * ab) / det, y = -(eb * aa - ea * ab) / det;
        else if (aa > bb) x = aa > 0 ? -ea / aa : 0;
        else y = bb > 0 ? -eb / bb : 0;
        double un = u + x, vn = v + y;
        const auto wrap = [](double t, double lo, double hi) {
            if (t < lo) return std::max(lo, t + hi - lo);
            return t > hi ? std::min(hi, t - hi + lo) : t;
        };
        un = cu ? wrap(un, u0(), u1()) : std::clamp(un, u0(), u1());
        vn = cv ? wrap(vn, v0(), v1()) : std::clamp(vn, v0(), v1());
        const double moved = std::abs(un - u) / (u1() - u0()) + std::abs(vn - v) / (v1() - v0());
        u = un;
        v = vn;
        if (moved < 1e-14) break;
    }
    return {u, v};
}

bool NurbsSurface::closedU() const {
    for (size_t j = 0; j < nv; ++j)
        if (len(points[j] - points[(nu - 1) * nv + j]) > kTol) return false;
    return true;
}
bool NurbsSurface::closedV() const {
    for (size_t i = 0; i < nu; ++i)
        if (len(points[i * nv] - points[i * nv + nv - 1]) > kTol) return false;
    return true;
}

void NurbsSurface::reverseU() {
    for (size_t i = 0; i < nu / 2; ++i)
        for (size_t j = 0; j < nv; ++j) {
            std::swap(points[i * nv + j], points[(nu - 1 - i) * nv + j]);
            std::swap(weights[i * nv + j], weights[(nu - 1 - i) * nv + j]);
        }
    const double s = ku.front() + ku.back();
    std::reverse(ku.begin(), ku.end());
    for (double& k : ku) k = s - k;
}

NurbsSurface NurbsSurface::extruded(const NurbsCurve& c, V3 by) {
    NurbsSurface s;
    s.du = c.degree;
    s.dv = 1;
    s.nu = c.points.size();
    s.nv = 2;
    s.ku = c.knots;
    s.kv = {0, 0, 1, 1};
    for (size_t i = 0; i < s.nu; ++i)
        for (const double t : {0.0, 1.0}) {
            s.points.push_back(c.points[i] + by * t);
            s.weights.push_back(c.weights[i]);
        }
    s.prepare();
    return s;
}

NurbsSurface NurbsSurface::revolved(const NurbsCurve& c, V3 o, V3 axis, double sweep) {
    // Each point goes round on the same arc, scaled to its own radius.
    NurbsSurface s;
    s.du = c.degree;
    s.dv = 2;
    s.nu = c.points.size();
    s.ku = c.knots;
    const NurbsCurve unit = NurbsCurve::arc(Frame{}, 1, 0, sweep);
    s.nv = unit.points.size();
    s.kv = unit.knots;
    for (size_t i = 0; i < s.nu; ++i) {
        const V3 centre = o + axis * dot(c.points[i] - o, axis), r = c.points[i] - centre, q = cross(axis, r);
        for (size_t j = 0; j < s.nv; ++j) {
            s.points.push_back(centre + r * unit.points[j].x + q * unit.points[j].y);
            s.weights.push_back(c.weights[i] * unit.weights[j]);
        }
    }
    s.prepare();
    return s;
}

NurbsSurface NurbsSurface::through(const std::vector<V3>& grid, size_t rows, size_t cols, const std::vector<double>& us, const std::vector<double>& vs) {
    NurbsSurface s;
    s.nu = rows;
    s.nv = cols;
    s.du = static_cast<int>(std::min<size_t>(3, rows - 1));
    s.dv = static_cast<int>(std::min<size_t>(3, cols - 1));
    s.ku = clampedKnots(us, s.du);
    s.kv = clampedKnots(vs, s.dv);
    s.points = grid;
    s.weights.assign(grid.size(), 1.0);
    interpolate(s.ku, s.du, us, s.points, cols, cols);
    // Along the other way each row is a system of its own.
    std::vector<V3> turned(grid.size());
    for (size_t i = 0; i < rows; ++i)
        for (size_t j = 0; j < cols; ++j) turned[j * rows + i] = s.points[i * cols + j];
    interpolate(s.kv, s.dv, vs, turned, rows, rows);
    for (size_t i = 0; i < rows; ++i)
        for (size_t j = 0; j < cols; ++j) s.points[i * cols + j] = turned[j * rows + i];
    s.prepare();
    return s;
}

}  // namespace bro::cad
