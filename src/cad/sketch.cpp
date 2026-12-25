#include "cad/sketch.h"

#include <numeric>

namespace bro::cad {

namespace {

// Which of two ways a constraint is meant, taken from the drawing as it is.
struct Meant {
    double side = 1;
    bool inside = false;
};

struct System {
    const std::vector<Constraint>& c;
    std::vector<Meant> meant;
    double scale = 1;

    V2 pt(const std::vector<double>& v, int i) const { return {v[static_cast<size_t>(i)], v[static_cast<size_t>(i) + 1]}; }

    static double off(V2 p, V2 a, V2 b) { return cross(norm(b - a), p - a); }

    System(const std::vector<Constraint>& all, const std::vector<double>& v) : c(all) {
        double lo = kInf, hi = -kInf;
        for (const double x : v) lo = std::min(lo, x), hi = std::max(hi, x);
        scale = std::max(v.empty() ? 1 : hi - lo, 1e-3);
        for (const Constraint& k : c) {
            Meant m;
            const auto p = [&](size_t i) { return pt(v, k.at[i]); };
            if (k.rule == Rule::LineDistance) m.side = off(p(0), p(1), p(2)) < 0 ? -1 : 1;
            if (k.rule == Rule::TangentLine) m.side = off(p(2), p(0), p(1)) < 0 ? -1 : 1;
            if (k.rule == Rule::TangentCircles) {
                const double r = v[static_cast<size_t>(k.at[1])], s = v[static_cast<size_t>(k.at[3])], d = len(p(0) - p(2));
                m.inside = std::abs(d - std::abs(r - s)) < std::abs(d - (r + s));
                m.side = r < s ? -1 : 1;
            }
            meant.push_back(m);
        }
    }

    // What is wrong with one constraint, as lengths: how many numbers, and which.
    int wrong(size_t i, const std::vector<double>& v, double* out) const {
        const Constraint& k = c[i];
        const auto p = [&](size_t j) { return pt(v, k.at[j]); };
        const auto n = [&](size_t j) { return v[static_cast<size_t>(k.at[j])]; };
        const auto dir = [&](size_t j) { return norm(p(j + 1) - p(j)); };
        switch (k.rule) {
            case Rule::Coincident: out[0] = p(1).x - p(0).x; out[1] = p(1).y - p(0).y; return 2;
            case Rule::Horizontal: out[0] = p(1).y - p(0).y; return 1;
            case Rule::Vertical: out[0] = p(1).x - p(0).x; return 1;
            case Rule::Distance: out[0] = len(p(1) - p(0)) - k.value; return 1;
            case Rule::DistanceX: out[0] = p(1).x - p(0).x - k.value; return 1;
            case Rule::DistanceY: out[0] = p(1).y - p(0).y - k.value; return 1;
            case Rule::LineDistance: out[0] = off(p(0), p(1), p(2)) - meant[i].side * k.value; return 1;
            case Rule::Parallel: out[0] = cross(dir(0), dir(2)) * scale; return 1;
            case Rule::Perpendicular: out[0] = dot(dir(0), dir(2)) * scale; return 1;
            case Rule::Angle: {
                const V2 a = dir(0), b = dir(2);
                out[0] = (turnFrom(std::atan2(cross(a, b), dot(a, b)) - k.value, -kPi)) * scale;
                return 1;
            }
            case Rule::EqualLength: out[0] = len(p(1) - p(0)) - len(p(3) - p(2)); return 1;
            case Rule::Same: out[0] = n(0) - n(1); return 1;
            case Rule::Value: out[0] = n(0) - k.value; return 1;
            case Rule::TangentLine: out[0] = off(p(2), p(0), p(1)) - meant[i].side * n(3); return 1;
            case Rule::TangentCircles: out[0] = len(p(0) - p(2)) - (meant[i].inside ? meant[i].side * (n(1) - n(3)) : n(1) + n(3)); return 1;
            case Rule::TangentAt: out[0] = dot(norm(p(0) - p(3)), norm(p(2) - p(1))) * scale; return 1;
            case Rule::TangentArcs: out[0] = cross(norm(p(0) - p(1)), norm(p(0) - p(2))) * scale; return 1;
            case Rule::OnLine: out[0] = off(p(0), p(1), p(2)); return 1;
            case Rule::OnCircle: out[0] = len(p(0) - p(1)) - n(2); return 1;
            case Rule::Symmetric: {
                const V2 d = dir(2);
                out[0] = off((p(0) + p(1)) * 0.5, p(2), p(3));
                out[1] = dot(p(1) - p(0), d);
                return 2;
            }
            case Rule::Middle: out[0] = p(0).x - (p(1).x + p(2).x) / 2; out[1] = p(0).y - (p(1).y + p(2).y) / 2; return 2;
        }
        return 0;
    }

    // The numbers a constraint looks at: x and y of its points, or a radius alone.
    std::vector<int> reads(size_t i) const {
        const Constraint& k = c[i];
        std::vector<int> r;
        for (size_t j = 0; j < k.at.size(); ++j) {
            const bool radius = k.rule == Rule::Same || k.rule == Rule::Value || (k.rule == Rule::TangentLine && j == 3) || (k.rule == Rule::TangentCircles && j % 2 == 1) ||
                                (k.rule == Rule::OnCircle && j == 2);
            for (int d = 0; d < (radius ? 1 : 2); ++d)
                if (std::find(r.begin(), r.end(), k.at[j] + d) == r.end()) r.push_back(k.at[j] + d);
        }
        return r;
    }
};

struct Rows {
    std::vector<std::vector<double>> j;
    std::vector<double> e;
    std::vector<int> of;  // the constraint of each row
};

Rows rowsOf(const System& s, const std::vector<char>& use, std::vector<double>& v, const std::vector<char>& held, bool slopes) {
    Rows r;
    double a[2], b[2], e[2];
    for (size_t i = 0; i < s.c.size(); ++i) {
        if (!use[i]) continue;
        const int n = s.wrong(i, v, e);
        const size_t first = r.e.size();
        for (int k = 0; k < n; ++k) {
            r.e.push_back(e[k]);
            r.of.push_back(static_cast<int>(i));
        }
        if (!slopes) continue;
        for (int k = 0; k < n; ++k) r.j.emplace_back(v.size(), 0.0);
        for (const int at : s.reads(i)) {
            const auto x = static_cast<size_t>(at);
            if (held[x]) continue;
            const double was = v[x], h = 1e-6 * s.scale;
            v[x] = was + h;
            s.wrong(i, v, a);
            v[x] = was - h;
            s.wrong(i, v, b);
            v[x] = was;
            for (int k = 0; k < n; ++k) r.j[first + static_cast<size_t>(k)][x] = (a[k] - b[k]) / (2 * h);
        }
    }
    return r;
}

double sumOf(const std::vector<double>& e) { return std::inner_product(e.begin(), e.end(), e.begin(), 0.0); }

// Solves the symmetric a x = b in place; false when it has no answer.
bool cholesky(std::vector<double>& a, std::vector<double>& b, size_t n) {
    for (size_t i = 0; i < n; ++i)
        for (size_t j = 0; j <= i; ++j) {
            double s = a[i * n + j];
            for (size_t k = 0; k < j; ++k) s -= a[i * n + k] * a[j * n + k];
            if (i == j) {
                if (!(s > 0)) return false;
                a[i * n + i] = std::sqrt(s);
            } else {
                a[i * n + j] = s / a[j * n + j];
            }
        }
    for (size_t i = 0; i < n; ++i) {
        for (size_t k = 0; k < i; ++k) b[i] -= a[i * n + k] * b[k];
        b[i] /= a[i * n + i];
    }
    for (size_t i = n; i-- > 0;) {
        for (size_t k = i + 1; k < n; ++k) b[i] -= a[k * n + i] * b[k];
        b[i] /= a[i * n + i];
    }
    return true;
}

// Levenberg and Marquardt's way down. True when all that are used hold.
bool descend(const System& s, const std::vector<char>& use, std::vector<double>& v, const std::vector<char>& held, double& worst) {
    std::vector<size_t> at;
    for (size_t i = 0; i < v.size(); ++i)
        if (!held[i]) at.push_back(i);
    const size_t n = at.size();
    const double good = 1e-10 * s.scale;
    const auto most = [](const std::vector<double>& e) {
        double m = 0;
        for (const double x : e) m = std::max(m, std::abs(x));
        return m;
    };
    double damp = 1e-4;
    for (int round = 0; round < 120; ++round) {
        const Rows r = rowsOf(s, use, v, held, true);
        worst = most(r.e);
        if (worst < good || n == 0) break;
        std::vector<double> a(n * n, 0), g(n, 0);
        for (size_t k = 0; k < r.e.size(); ++k)
            for (size_t i = 0; i < n; ++i) {
                const double x = r.j[k][at[i]];
                if (x == 0) continue;
                g[i] -= x * r.e[k];
                for (size_t j = 0; j <= i; ++j) a[i * n + j] += x * r.j[k][at[j]];
            }
        const double was = sumOf(r.e);
        bool better = false;
        for (int tries = 0; tries < 12 && !better; ++tries) {
            std::vector<double> m = a, d = g, to = v;
            for (size_t i = 0; i < n; ++i) m[i * n + i] += damp * (a[i * n + i] + 1e-6);
            if (cholesky(m, d, n)) {
                for (size_t i = 0; i < n; ++i) to[at[i]] += d[i];
                const double now = sumOf(rowsOf(s, use, to, held, false).e);
                if (std::isfinite(now) && now < was) {
                    better = true;
                    const bool still = was - now < 1e-14 * was;
                    v = to;
                    damp = std::max(damp * 0.2, 1e-14);
                    if (still) round = 1000;
                    continue;
                }
            }
            damp = std::min(damp * 8, 1e12);
        }
        if (!better) break;
    }
    worst = most(rowsOf(s, use, v, held, false).e);
    return worst < 1e-7 * s.scale;
}

}  // namespace

Solved solveSketch(const std::vector<double>& start, const std::vector<char>& held, const std::vector<Constraint>& c) {
    static constexpr std::array<size_t, 21> count{2, 2, 2, 2, 2, 2, 3, 4, 4, 4, 4, 2, 1, 4, 4, 4, 3, 3, 3, 4, 3};
    for (const Constraint& k : c) {
        if (static_cast<size_t>(k.rule) >= count.size() || k.at.size() != count[static_cast<size_t>(k.rule)]) fail("a constraint of the sketch names the wrong number of things");
        for (const int i : k.at)
            if (i < 0 || static_cast<size_t>(i) >= start.size()) fail("a constraint of the sketch names a point that is not there");
    }
    const System s(c, start);
    Solved r;
    r.v = start;
    std::vector<char> use(c.size(), 1);
    r.ok = descend(s, use, r.v, held, r.worst);
    // Which rows say something new, and out of which others the rest are made: rows
    // made square to all before, each with what it was put together from.
    const Rows rows = rowsOf(s, use, r.v, held, true);
    std::vector<std::vector<double>> base, from;
    std::vector<char> fresh(rows.e.size(), 0);
    std::vector<std::vector<int>> made(c.size());
    for (size_t i = 0; i < rows.e.size(); ++i) {
        std::vector<double> q = rows.j[i], w(rows.e.size(), 0.0);
        w[i] = 1;
        const double size = std::sqrt(sumOf(q));
        for (int twice = 0; twice < 2; ++twice)
            for (size_t k = 0; k < base.size(); ++k) {
                const double d = std::inner_product(q.begin(), q.end(), base[k].begin(), 0.0);
                for (size_t x = 0; x < q.size(); ++x) q[x] -= d * base[k][x];
                for (size_t x = 0; x < w.size(); ++x) w[x] -= d * from[k][x];
            }
        const double left = std::sqrt(sumOf(q));
        if (left > 1e-6 * std::max(size, 1e-6)) {
            for (double& x : q) x /= left;
            for (double& x : w) x /= left;
            base.push_back(std::move(q));
            from.push_back(std::move(w));
            fresh[i] = 1;
            continue;
        }
        for (size_t k = 0; k < i; ++k)
            if (std::abs(w[k]) > 1e-5 && rows.of[k] != rows.of[i]) made[static_cast<size_t>(rows.of[i])].push_back(rows.of[k]);
    }
    int open = 0;
    r.loose.assign(start.size(), 0);
    for (size_t x = 0; x < start.size(); ++x) {
        if (held[x]) continue;
        ++open;
        double in = 0;
        for (const auto& q : base) in += q[x] * q[x];
        r.loose[x] = in < 1 - 1e-7;
    }
    r.freedom = open - static_cast<int>(base.size());
    if (r.ok) {
        for (size_t i = 0; i < c.size(); ++i) {
            bool any = false;
            for (size_t k = 0; k < rows.of.size(); ++k) any = any || (rows.of[k] == static_cast<int>(i) && fresh[k]);
            if (any) continue;
            auto& m = made[i];
            std::sort(m.begin(), m.end());
            m.erase(std::unique(m.begin(), m.end()), m.end());
            r.spare.emplace_back(static_cast<int>(i), m);
        }
        return r;
    }
    // Each constraint left out for good if the rest still cannot hold.
    for (size_t i = 0; i < c.size(); ++i) {
        use[i] = 0;
        std::vector<double> v = start;
        double worst = 0;
        if (descend(s, use, v, held, worst)) use[i] = 1;
    }
    for (size_t i = 0; i < c.size(); ++i)
        if (use[i]) r.conflict.push_back(static_cast<int>(i));
    return r;
}

}  // namespace bro::cad
