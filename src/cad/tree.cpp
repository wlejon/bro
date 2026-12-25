#include "cad/tree.h"

#include <numeric>

namespace bro::cad {

V3 nearestOn(V3 p, V3 a, V3 b, V3 c) {
    // By which of the triangle's corners, sides or face the point is opposite.
    const V3 ab = b - a, ac = c - a, ap = p - a;
    const double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return a;
    const V3 bp = p - b;
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return b;
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return a + ab * (d1 / std::max(d1 - d3, 1e-300));
    const V3 cp = p - c;
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return c;
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return a + ac * (d2 / std::max(d2 - d6, 1e-300));
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) return b + (c - b) * ((d4 - d3) / std::max(d4 - d3 + d5 - d6, 1e-300));
    const double k = va + vb + vc;
    return k > 0 ? a + ab * (vb / k) + ac * (vc / k) : a;
}

namespace {

double boxDistance(const Bounds& b, V3 p) {
    const double x = std::max({b.lo.x - p.x, 0.0, p.x - b.hi.x}), y = std::max({b.lo.y - p.y, 0.0, p.y - b.hi.y}), z = std::max({b.lo.z - p.z, 0.0, p.z - b.hi.z});
    return std::sqrt(x * x + y * y + z * z);
}
double boxDistance(const Bounds& a, const Bounds& b) {
    const double x = std::max({a.lo.x - b.hi.x, 0.0, b.lo.x - a.hi.x}), y = std::max({a.lo.y - b.hi.y, 0.0, b.lo.y - a.hi.y}), z = std::max({a.lo.z - b.hi.z, 0.0, b.lo.z - a.hi.z});
    return std::sqrt(x * x + y * y + z * z);
}

// The nearest points of two segments.
void segments(V3 p, V3 q, V3 r, V3 s, Apart& best) {
    const V3 u = q - p, v = s - r, w = p - r;
    const double a = dot(u, u), b = dot(u, v), c = dot(v, v), d = dot(u, w), e = dot(v, w), k = a * c - b * b;
    double x = k > 1e-14 * a * c ? std::clamp((b * e - c * d) / k, 0.0, 1.0) : 0;
    double y = c > 0 ? (b * x + e) / c : 0;
    if (y < 0 || y > 1) {
        y = std::clamp(y, 0.0, 1.0);
        x = a > 0 ? std::clamp((b * y - d) / a, 0.0, 1.0) : 0;
    }
    const V3 m = p + u * x, n = r + v * y;
    const double l = len(m - n);
    if (l < best.d) best.d = l, best.a = m, best.b = n;
}

}  // namespace

Tree::Tree(Skin s) : s_(std::move(s)) {
    order_.resize(s_.tri.size());
    std::iota(order_.begin(), order_.end(), 0u);
    std::vector<V3> mid;
    mid.reserve(order_.size());
    for (const auto& t : s_.tri) mid.push_back((s_.p[t[0]] + s_.p[t[1]] + s_.p[t[2]]) * (1.0 / 3));
    nodes_.emplace_back();
    make(0, 0, static_cast<uint32_t>(order_.size()), mid);
}

void Tree::make(uint32_t node, uint32_t from, uint32_t to, const std::vector<V3>& mid) {
    Bounds b, m;
    for (uint32_t i = from; i < to; ++i) {
        for (const uint32_t v : s_.tri[order_[i]]) b.add(s_.p[v]);
        m.add(mid[order_[i]]);
    }
    nodes_[node].box = b;
    if (to - from <= 4) {
        nodes_[node].first = from;
        nodes_[node].count = to - from;
        return;
    }
    const V3 e = m.hi - m.lo;
    const auto key = [&](uint32_t t) { return e.x >= e.y && e.x >= e.z ? mid[t].x : e.y >= e.z ? mid[t].y : mid[t].z; };
    const uint32_t half = (from + to) / 2;
    std::nth_element(order_.begin() + from, order_.begin() + half, order_.begin() + to, [&](uint32_t i, uint32_t j) { return key(i) < key(j); });
    const auto kids = static_cast<uint32_t>(nodes_.size());
    nodes_.emplace_back();
    nodes_.emplace_back();
    nodes_[node].first = kids;
    nodes_[node].count = 0;
    make(kids, from, half, mid);
    make(kids + 1, half, to, mid);
}

bool Tree::crosses(const Bounds& b, V3 o, V3 inv, double from, double to) {
    const auto way = [&](double lo, double hi, double p, double i) {
        if (std::isinf(i)) return p >= lo && p <= hi;
        double a = (lo - p) * i, z = (hi - p) * i;
        if (a > z) std::swap(a, z);
        from = std::max(from, a - 1e-9 * (1 + std::abs(a)));
        to = std::min(to, z + 1e-9 * (1 + std::abs(z)));
        return from <= to;
    };
    return way(b.lo.x, b.hi.x, o.x, inv.x) && way(b.lo.y, b.hi.y, o.y, inv.y) && way(b.lo.z, b.hi.z, o.z, inv.z);
}

double Tree::through(uint32_t t, V3 o, V3 d) const {
    const V3 a = s_.p[s_.tri[t][0]], e = s_.p[s_.tri[t][1]] - a, f = s_.p[s_.tri[t][2]] - a, p = cross(d, f);
    const double det = dot(e, p);
    if (std::abs(det) < 1e-300) return -kInf;
    const V3 s = o - a, q = cross(s, e);
    const double u = dot(s, p) / det, v = dot(d, q) / det;
    if (u < -1e-10 || v < -1e-10 || u + v > 1 + 1e-10) return -kInf;
    return dot(f, q) / det;
}

V3 Tree::normal(uint32_t t) const {
    const auto& v = s_.tri[t];
    return norm(cross(s_.p[v[1]] - s_.p[v[0]], s_.p[v[2]] - s_.p[v[0]]));
}

Near Tree::nearest(V3 p, double within) const {
    Near r;
    r.d = within;
    if (order_.empty()) return r;
    uint32_t stack[64];
    int n = 0;
    stack[n++] = 0;
    while (n) {
        const Node& k = nodes_[stack[--n]];
        if (boxDistance(k.box, p) >= r.d) continue;
        if (k.count) {
            for (uint32_t i = k.first; i < k.first + k.count; ++i) {
                const auto& v = s_.tri[order_[i]];
                const V3 q = nearestOn(p, s_.p[v[0]], s_.p[v[1]], s_.p[v[2]]);
                const double d = len(q - p);
                if (d < r.d) r.d = d, r.at = q, r.tri = order_[i];
            }
        } else if (n < 62) {
            const bool first = boxDistance(nodes_[k.first].box, p) < boxDistance(nodes_[k.first + 1].box, p);
            stack[n++] = k.first + (first ? 1 : 0);
            stack[n++] = k.first + (first ? 0 : 1);
        }
    }
    return r;
}

bool Tree::inside(V3 p) const {
    // By the crossings of three rays that go along nothing in particular.
    int in = 0;
    for (const V3 d : {V3{0.5773, 0.6121, 0.5405}, V3{-0.6911, 0.3137, 0.6512}, V3{0.2713, -0.8519, -0.4481}}) {
        int crossings = 0;
        double from = 0;
        for (int i = 0; i < 1000; ++i) {
            const Hit h = ray(p, d, from);
            if (!h) break;
            crossings += dot(normal(h.tri), d) > 0 ? 1 : -1;
            from = h.t + 1e-9 * (1 + h.t);
        }
        in += crossings > 0;
    }
    return in >= 2;
}

Apart Tree::apart(const Tree& o, double within) const {
    Apart best;
    best.d = within;
    if (order_.empty() || o.order_.empty()) return best;
    std::vector<std::pair<uint32_t, uint32_t>> stack{{0, 0}};
    while (!stack.empty() && best.d > 0) {
        const auto [i, j] = stack.back();
        stack.pop_back();
        const Node &a = nodes_[i], &b = o.nodes_[j];
        if (boxDistance(a.box, b.box) >= best.d) continue;
        if (a.count && b.count) {
            for (uint32_t x = a.first; x < a.first + a.count; ++x)
                for (uint32_t y = b.first; y < b.first + b.count; ++y) {
                    const uint32_t ta = order_[x], tb = o.order_[y];
                    V3 p[3], q[3];
                    for (size_t k = 0; k < 3; ++k) p[k] = s_.p[s_.tri[ta][k]], q[k] = o.s_.p[o.s_.tri[tb][k]];
                    const double before = best.d;
                    for (size_t k = 0; k < 3; ++k) {
                        const V3 m = nearestOn(p[k], q[0], q[1], q[2]), n = nearestOn(q[k], p[0], p[1], p[2]);
                        if (len(m - p[k]) < best.d) best.d = len(m - p[k]), best.a = p[k], best.b = m;
                        if (len(n - q[k]) < best.d) best.d = len(n - q[k]), best.a = n, best.b = q[k];
                        for (size_t l = 0; l < 3; ++l) segments(p[k], p[(k + 1) % 3], q[l], q[(l + 1) % 3], best);
                    }
                    // An edge of one through the other's face.
                    for (size_t k = 0; k < 3 && best.d > 0; ++k) {
                        const V3 dp = p[(k + 1) % 3] - p[k], dq = q[(k + 1) % 3] - q[k];
                        const double tp = o.through(tb, p[k], dp), tq = through(ta, q[k], dq);
                        if (tp >= 0 && tp <= 1) best.d = 0, best.a = best.b = p[k] + dp * tp;
                        else if (tq >= 0 && tq <= 1) best.d = 0, best.a = best.b = q[k] + dq * tq;
                    }
                    if (best.d < before) best.ta = ta, best.tb = tb;
                }
        } else if (b.count || (!a.count && a.box.size() > b.box.size())) {
            stack.push_back({a.first, j});
            stack.push_back({a.first + 1, j});
        } else {
            stack.push_back({i, b.first});
            stack.push_back({i, b.first + 1});
        }
    }
    return best;
}

}  // namespace bro::cad
