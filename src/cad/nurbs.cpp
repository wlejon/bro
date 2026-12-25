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

V3 NurbsSurface::at(double u, double v, V3* su, V3* sv) const { return beyond(std::clamp(u, u0(), u1()), std::clamp(v, v0(), v1()), su, sv); }

V3 NurbsSurface::beyond(double u, double v, V3* su, V3* sv) const {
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
    Bounds all;
    for (const V3& p : points) all.add(p);
    const double gap = std::max(kTol, 1e-3 * all.size());
    roundU_ = closedU(gap);
    roundV_ = closedV(gap);
    reach_.assign(sv_ + 1, 0);
    for (size_t j = 0; j <= sv_; ++j) {
        const V3* row = &seeds_[j * (su_ + 1)];
        double across = 0, along = 0;
        for (size_t i = 0; i <= su_; ++i) {
            if (i < su_) across = std::max(across, len(row[i + 1] - row[i]));
            if (j > 0) along = std::max(along, len(row[i] - (row - (su_ + 1))[i]));
            if (j < sv_) along = std::max(along, len(row[i + (su_ + 1)] - row[i]));
        }
        reach_[j] = 0.55 * (across + along);
    }
}

NurbsSurface NurbsSurface::moved(const Motion& m) const {
    NurbsSurface t = *this;
    for (V3& p : t.points) p = m.point(p);
    if (m.mirrored()) t.reverseU();
    if (seeds_.empty() || !m.rigid()) {
        t.prepare();
        return t;
    }
    // Lengths stay, so only the places have to go along.
    for (V3& p : t.seeds_) p = m.point(p);
    for (Ball& b : t.balls_) b.o = m.point(b.o);
    return t;
}

V2 NurbsSurface::nearest(V3 p) const { return nearest(p, nullptr); }

V2 NurbsSurface::nearest(V3 p, const V3* way) const {
    struct Start {
        double d;
        size_t i, j;
    };
    std::array<Start, 8> starts{};
    size_t n = 0;
    double best = kInf;
    std::array<double, 65> buffer[3];
    // How far the seeds of a row are, or nothing for a row that is out of the question.
    const auto look = [&](size_t j, std::array<double, 65>& to) -> const double* {
        if (len(balls_[j].o - p) - balls_[j].r > best + reach_[j]) return nullptr;
        const V3* row = &seeds_[j * (su_ + 1)];
        for (size_t i = 0; i <= su_; ++i) best = std::min(best, to[i] = len(row[i] - p));
        return to.data();
    };
    size_t first = 0;
    double least = kInf;
    for (size_t j = 0; j <= sv_; ++j) {
        const double d = std::abs(len(balls_[j].o - p) - balls_[j].r);
        if (d < least) least = d, first = j;
    }
    look(first, buffer[0]);
    // The seeds that are nearer than those beside them. Where a surface passes by
    // several times each pass has one, and the nearest seed need not be on the
    // nearest pass.
    const double *before = nullptr, *now = look(0, buffer[0]);
    for (size_t j = 0; j <= sv_; ++j) {
        const double* next = j < sv_ ? look(j + 1, buffer[(j + 1) % 3]) : nullptr;
        for (size_t i = 0; now && i <= su_; ++i) {
            const double d = now[i];
            if (d > best + reach_[j] || (i > 0 && now[i - 1] <= d) || (i < su_ && now[i + 1] < d) || (before && before[i] <= d) || (next && next[i] < d)) continue;
            if (n < starts.size()) {
                starts[n++] = {d, i, j};
                continue;
            }
            Start& worst = *std::max_element(starts.begin(), starts.end(), [](const Start& a, const Start& b) { return a.d < b.d; });
            if (d < worst.d) worst = {d, i, j};
        }
        before = now;
        now = next;
    }
    if (n == 0) return nearest(p, V2{u0(), v0()});
    std::sort(starts.begin(), starts.begin() + static_cast<std::ptrdiff_t>(n), [](const Start& a, const Start& b) { return a.d < b.d; });
    const auto from = [&](const Start& s) {
        return V2{u0() + (u1() - u0()) * static_cast<double>(s.i) / static_cast<double>(su_), v0() + (v1() - v0()) * static_cast<double>(s.j) / static_cast<double>(sv_)};
    };
    if (n == 1) return nearest(p, from(starts[0]));
    V2 any{}, facing{};
    double toAny = kInf, toFacing = kInf;
    for (size_t k = 0; k < n; ++k) {
        if (starts[k].d - reach_[starts[k].j] > (way ? toFacing : toAny)) continue;
        const V2 q = nearest(p, from(starts[k]));
        V3 a, b;
        const double d = len(at(q.x, q.y, &a, &b) - p);
        if (d < toAny - 1e-13) toAny = d, any = q;
        if (way && d < toFacing - 1e-13 && dot(cross(a, b), *way) > 0) toFacing = d, facing = q;
    }
    return toFacing < kInf ? facing : any;
}

V2 NurbsSurface::nearest(V3 p, V2 from) const {
    double u = from.x, v = from.y;
    const bool cu = roundU_, cv = roundV_;
    const auto put = [](double t, double lo, double hi, bool round) {
        if (!round) return std::clamp(t, lo, hi);
        if (t < lo) return std::max(lo, t + hi - lo);
        return t > hi ? std::min(hi, t - hi + lo) : t;
    };
    const auto leaves = [](double t, double by, double lo, double hi, bool round) { return !round && ((t <= lo && by < 0) || (t >= hi && by > 0)); };
    double x = 0, y = 0, ub = u, vb = v, last = kInf, share = 1;
    for (int k = 0; k < 60; ++k) {
        V3 a, b;
        const V3 e = at(u, v, &a, &b) - p;
        const double dd = dot(e, e);
        // A step that led further away is taken back, and half of it tried.
        if (dd > last * (1 + 1e-12) + 1e-26) {
            share *= 0.5;
            if (share < 1e-3) {
                u = ub, v = vb;
                break;
            }
            u = put(ub + x * share, u0(), u1(), cu);
            v = put(vb + y * share, v0(), v1(), cv);
            continue;
        }
        last = dd, ub = u, vb = v, share = 1;
        const double aa = dot(a, a), ab = dot(a, b), bb = dot(b, b), ea = dot(e, a), eb = dot(e, b);
        const double det = aa * bb - ab * ab;
        x = 0, y = 0;
        if (det > 1e-14 * (aa * bb + 1e-300)) x = -(ea * bb - eb * ab) / det, y = -(eb * aa - ea * ab) / det;
        else if (aa > bb) x = aa > 0 ? -ea / aa : 0;
        else y = bb > 0 ? -eb / bb : 0;
        // At a border that the step would cross, only along it.
        if (leaves(v, y, v0(), v1(), cv)) {
            y = 0, x = aa > 0 ? -ea / aa : 0;
            if (leaves(u, x, u0(), u1(), cu)) x = 0;
        } else if (leaves(u, x, u0(), u1(), cu)) {
            x = 0, y = bb > 0 ? -eb / bb : 0;
            if (leaves(v, y, v0(), v1(), cv)) y = 0;
        }
        const double un = put(u + x, u0(), u1(), cu), vn = put(v + y, v0(), v1(), cv);
        const double moved = std::abs(un - u) / (u1() - u0()) + std::abs(vn - v) / (v1() - v0());
        u = un;
        v = vn;
        if (moved < 1e-14) break;
    }
    return {u, v};
}

bool NurbsSurface::closedU(double gap) const {
    for (size_t j = 0; j < nv; ++j)
        if (len(points[j] - points[(nu - 1) * nv + j]) > gap) return false;
    return true;
}
bool NurbsSurface::closedV(double gap) const {
    for (size_t i = 0; i < nu; ++i)
        if (len(points[i * nv] - points[i * nv + nv - 1]) > gap) return false;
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

NurbsSurface NurbsSurface::offset(double by, double good) const {
    // What lies beside it moves as well, and may meet it past its border.
    try {
        return laid(by, good, true);
    } catch (const std::runtime_error&) {
        return laid(by, good, false);
    }
}

NurbsSurface NurbsSurface::laid(double by, double good, bool longer) const {
    // How far each parameter goes on past its ends: three times the distance.
    double pu[2] = {0, 0}, pv[2] = {0, 0};
    for (int end = 0; longer && end < 2; ++end) {
        double fu = kInf, fv = kInf;
        for (int i = 0; i <= 8; ++i) {
            V3 a, b;
            at(end ? u1() : u0(), v0() + (v1() - v0()) * i / 8, &a, nullptr);
            at(u0() + (u1() - u0()) * i / 8, end ? v1() : v0(), nullptr, &b);
            fu = std::min(fu, len(a));
            fv = std::min(fv, len(b));
        }
        if (!closedU() && fu > 0) pu[end] = std::min(3 * std::abs(by) / fu, 0.3 * (u1() - u0()));
        if (!closedV() && fv > 0) pv[end] = std::min(3 * std::abs(by) / fv, 0.3 * (v1() - v0()));
    }
    // Each stretch between two knots in as many parts, and six or more in all.
    const auto places = [](const std::vector<double>& k, double from, double to, const double* past, size_t parts) {
        const double lo = from - past[0], hi = to + past[1];
        std::vector<double> ends{lo};
        for (const double t : k)
            if (t > ends.back() + 1e-9 * (hi - lo) && t < hi - 1e-9 * (hi - lo)) ends.push_back(t);
        ends.push_back(hi);
        const size_t spans = ends.size() - 1, each = parts * std::max<size_t>(1, (6 + spans - 1) / spans);
        std::vector<double> r;
        for (size_t i = 0; i < spans; ++i)
            for (size_t j = 0; j < each; ++j) r.push_back(ends[i] + (ends[i + 1] - ends[i]) * static_cast<double>(j) / static_cast<double>(each));
        r.push_back(hi);
        return r;
    };
    const auto normalAt = [&](double u, double v, V3& p) {
        V3 a, b;
        p = beyond(u, v, &a, &b);
        const V3 n = cross(a, b);
        if (!(len(n) > 1e-12 * (dot(a, a) + dot(b, b)))) fail("a spline face that is drawn together in a point has no offset");
        return norm(n);
    };
    NurbsSurface s;
    for (size_t parts = 1;; parts *= 2) {
        const std::vector<double> us = places(ku, u0(), u1(), pu, parts), vs = places(kv, v0(), v1(), pv, parts);
        if (us.size() > 700 || vs.size() > 700) break;
        std::vector<V3> grid;
        V3 p;
        for (const double u : us)
            for (const double v : vs) {
                const V3 n = normalAt(u, v, p);
                grid.push_back(p + n * by);
            }
        s = through(grid, us.size(), vs.size(), us, vs);
        s.off = 0;
        for (size_t i = 0; i + 1 < us.size(); ++i)
            for (size_t j = 0; j + 1 < vs.size(); ++j) {
                const double u = (us[i] + us[i + 1]) / 2, v = (vs[j] + vs[j + 1]) / 2;
                const V3 n = normalAt(u, v, p);
                V3 a, b;
                const V3 q = s.at(u, v, &a, &b);
                if (dot(cross(a, b), n) <= 0) fail("the offset is as much as a spline face is bent");
                s.off = std::max(s.off, len(q - p - n * by));
            }
        if (s.off <= good) {
            s.off += off;
            return s;
        }
    }
    fail("a spline face has no smooth offset; shell or offset the part before that face is made");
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
