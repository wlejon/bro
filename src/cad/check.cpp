// Walls, clashes, draft, overhangs and what a cutter reaches.

#include "cad/check.h"

#include <map>

namespace bro::cad {

namespace {

struct Sample {
    V3 p, n;
    double area = 0;
    uint32_t tri = 0;
};

// Points over the skin, each standing for as much of it as `every`.
std::vector<Sample> samplesOf(const Tree& t, double every) {
    std::vector<Sample> r;
    const Skin& s = t.skin();
    for (uint32_t i = 0; i < s.tri.size(); ++i) {
        const V3 a = s.p[s.tri[i][0]], e = s.p[s.tri[i][1]] - a, f = s.p[s.tri[i][2]] - a, c = cross(e, f);
        const double area = len(c) / 2;
        if (area < 1e-14) continue;
        const int n = std::clamp(static_cast<int>(std::ceil(std::sqrt(area / every))), 1, 200);
        // The middles of the n * n triangles that this one is divided into.
        for (int j = 0; j < n; ++j)
            for (int k = 0; k < n - j; ++k)
                for (int up = 0; up < (k + 1 < n - j ? 2 : 1); ++up) {
                    const double u = (j + (up ? 2.0 : 1.0) / 3) / n, v = (k + (up ? 2.0 : 1.0) / 3) / n;
                    r.push_back({a + e * u + f * v, norm(c), area / (n * n), i});
                }
    }
    return r;
}

double chordOf(const Body& b) { return 2e-4 * b.scale(); }

}  // namespace

std::vector<Thin> walls(const Body& b, double least, int samples) {
    const Tree t(skin(b, chordOf(b)));
    const double size = b.scale(), lift = 1e-7 * size;
    double area = 0;
    for (const Sample& s : samplesOf(t, kInf)) area += s.area;
    std::map<std::pair<int, int>, Thin> by;
    Thin thinnest;
    for (const Sample& s : samplesOf(t, area / std::max(samples, 1))) {
        const Hit h = t.ray(s.p - s.n * lift, -s.n);
        if (!h || dot(t.normal(h.tri), s.n) > -0.72) continue;  // the far side leans by 45 degrees or so: an edge, and no wall
        const Thin w{h.t + lift, s.p, s.p - s.n * (h.t + lift), static_cast<int>(t.skin().of[s.tri]), static_cast<int>(t.skin().of[h.tri])};
        if (w.thick < thinnest.thick) thinnest = w;
        if (w.thick >= least) continue;
        Thin& k = by[{std::min(w.face, w.other), std::max(w.face, w.other)}];
        if (w.thick < k.thick) k = w;
    }
    std::vector<Thin> r;
    for (const auto& [k, w] : by) r.push_back(w);
    if (r.empty() && thinnest.face >= 0) r.push_back(thinnest);
    std::sort(r.begin(), r.end(), [](const Thin& x, const Thin& y) { return x.thick < y.thick; });
    return r;
}

Clash interference(const Body& a, const Body& b) {
    Clash c;
    if (!a.box().meets(b.box())) return c;
    Body in;
    try {
        in = combine(a, b, Op::Intersect);
    } catch (const std::runtime_error& e) {
        // Nothing in both is an answer; anything else that goes wrong is not.
        if (std::string(e.what()).find("nothing is left") != std::string::npos) return c;
        throw;
    }
    const Mass m = massOf(in);
    c.volume = std::max(m.volume, 0.0);
    c.centre = m.centre;
    c.box = boxOf(in);
    return c;
}

std::vector<Pull> pulled(const Body& b, V3 pull) {
    pull = norm(pull);
    if (len(pull) < 0.5) fail("the pull has no direction");
    const Tree t(skin(b, chordOf(b)));
    std::vector<Pull> r(b.faces.size(), Pull{kInf, -kInf, 0});
    std::vector<double> area(b.faces.size(), 0);
    const double size = b.scale(), lift = 1e-6 * size;
    double all = 0;
    for (const Sample& s : samplesOf(t, kInf)) all += s.area;
    for (const Sample& s : samplesOf(t, all / 20000)) {
        const uint32_t f = t.skin().of[s.tri];
        const V3 n = b.exact ? b.faces[f].out(s.p) : s.n;
        const double a = std::asin(std::clamp(dot(n, pull), -1.0, 1.0));
        r[f].least = std::min(r[f].least, a);
        r[f].most = std::max(r[f].most, a);
        area[f] += s.area;
        const V3 from = s.p + n * (50 * lift) + n * chordOf(b);
        const bool up = a > -1e-4 && !t.ray(from, pull), down = a < 1e-4 && !t.ray(from, -pull);
        if (!up && !down) r[f].undercut += s.area;
    }
    for (size_t f = 0; f < r.size(); ++f)
        if (area[f] > 0) r[f].undercut /= area[f];
    return r;
}

std::vector<Hang> overhangs(const Body& b, V3 up, double limit) {
    up = norm(up);
    if (len(up) < 0.5) fail("the way up has no direction");
    const Tree t(skin(b, chordOf(b)));
    const Skin& s = t.skin();
    double bed = kInf, all = 0;
    for (const V3& p : s.p) bed = std::min(bed, dot(p, up));
    const double size = b.scale(), eps = 1e-5 * size;
    for (const Sample& k : samplesOf(t, kInf)) all += k.area;
    std::map<uint32_t, Hang> by;
    std::map<uint32_t, double> lowest;
    const Frame f = Frame::axis({}, up);
    for (const Sample& k : samplesOf(t, all / 8000)) {
        const double down = -dot(k.n, up), angle = std::asin(std::clamp(down, -1.0, 1.0));
        if (angle <= limit + 1e-6 || dot(k.p, up) < bed + eps) continue;
        const uint32_t face = s.of[k.tri];
        Hang& h = by[face];
        h.face = static_cast<int>(face);
        h.area += k.area;
        h.at += k.p * k.area;
        h.angle = std::max(h.angle, angle);
        // Flat underneath: what holds it to its sides, looked for in eight ways.
        if (down < 0.999) continue;
        double bridge = kInf, arm = kInf;
        const V3 from = k.p - up * (10 * eps), in = k.p + up * (10 * eps);
        for (int i = 0; i < 8; ++i) {
            const V3 d = f.dir(std::cos(i * kPi / 8), std::sin(i * kPi / 8));
            double reach[2];
            for (int j = 0; j < 2; ++j) {
                const V3 w = j ? -d : d;
                // Material stands in the way just below: that is a support, unless
                // the part ends before it does.
                const Hit below = t.ray(from, w), end = t.ray(in, w);
                reach[j] = below && (!end || below.t <= end.t + 20 * eps) ? below.t : kInf;
            }
            bridge = std::min(bridge, reach[0] + reach[1]);
            arm = std::min({arm, reach[0], reach[1]});
        }
        if (std::isfinite(bridge)) h.bridge = std::max(h.bridge, bridge);
        else h.cantilever = std::max(h.cantilever, std::isfinite(arm) ? arm : size);
    }
    std::vector<Hang> r;
    for (auto& [face, h] : by) {
        h.at = h.at * (1 / h.area);
        r.push_back(h);
    }
    return r;
}

std::vector<double> reached(const Body& b, V3 dir, const Cutter& c, double cell) {
    dir = norm(dir);
    if (len(dir) < 0.5 || !(c.r > 0)) fail("a cutter needs a direction to come from and a radius");
    const Tree t(skin(b, chordOf(b)));
    const Frame f = Frame::axis({}, dir);
    double x0 = kInf, y0 = kInf, x1 = -kInf, y1 = -kInf, top = -kInf;
    for (const V3& p : t.skin().p) {
        const V3 l = f.local(p);
        x0 = std::min(x0, l.x), y0 = std::min(y0, l.y), x1 = std::max(x1, l.x), y1 = std::max(y1, l.y), top = std::max(top, l.z);
    }
    const double wide = std::max(c.r, c.holder), corner = std::clamp(c.corner, 0.0, c.r);
    // A round end is looked at place by place, so not in more than some twenty across its radius.
    if (!(cell > 0)) cell = std::max(std::max(x1 - x0, y1 - y0) / 300, corner > 0 ? c.r / 20 : 0);
    cell = std::max({cell, (x1 - x0 + 2 * wide) / 1500, (y1 - y0 + 2 * wide) / 1500});
    x0 -= wide + 2 * cell, y0 -= wide + 2 * cell;
    const int nx = static_cast<int>((x1 + wide + 2 * cell - x0) / cell) + 1, ny = static_cast<int>((y1 + wide + 2 * cell - y0) / cell) + 1;
    const auto id = [&](int i, int j) { return static_cast<size_t>(j) * static_cast<size_t>(nx) + static_cast<size_t>(i); };
    const size_t count = static_cast<size_t>(nx) * static_cast<size_t>(ny);
    std::vector<double> h(count, -kInf);
    for (int j = 0; j < ny; ++j)
        for (int i = 0; i < nx; ++i) {
            const Hit k = t.ray(f.at(x0 + i * cell, y0 + j * cell, top + 1), -dir);
            if (k) h[id(i, j)] = top + 1 - k.t;
        }
    // The cutter's rounded rim, outside its flat end: how far above the tip it is.
    struct Off {
        int i, j;
        double up;
    };
    std::vector<Off> rim;
    for (int n = static_cast<int>(c.r / cell), j = -n; j <= n; ++j)
        for (int i = -n; i <= n; ++i) {
            const double d = std::hypot(i * cell, j * cell), e = d - (c.r - corner);
            if (d <= c.r && e > 0) rim.push_back({i, j, corner - std::sqrt(std::max(corner * corner - e * e, 0.0))});
        }
    // The highest of `m` within `r` of each place, less `up`: row by row of the disc,
    // the highest in a window that slides along.
    const auto highest = [&](const std::vector<double>& m, double r, double up, std::vector<double>& to) {
        const int n = static_cast<int>(r / cell);
        std::vector<double> row(static_cast<size_t>(nx));
        std::vector<int> line(static_cast<size_t>(nx));
        for (int away = 0; away <= n; ++away) {
            const int w = static_cast<int>(std::sqrt(std::max(r * r - away * cell * away * cell, 0.0)) / cell);
            for (int j = 0; j < ny; ++j) {
                size_t first = 0, last = 0;  // of the places in `line`, each lower than the one before
                int next = 0;
                for (int i = 0; i < nx; ++i) {
                    for (; next < nx && next <= i + w; ++next) {
                        while (last > first && m[id(line[last - 1], j)] <= m[id(next, j)]) --last;
                        line[last++] = next;
                    }
                    while (line[first] < i - w) ++first;
                    row[static_cast<size_t>(i)] = m[id(line[first], j)] - up;
                }
                for (int side = away ? -1 : 1; side <= 1; side += 2) {
                    const int e = j + side * away;
                    if (e < 0 || e >= ny) continue;
                    for (int i = 0; i < nx; ++i) to[id(i, e)] = std::max(to[id(i, e)], row[static_cast<size_t>(i)]);
                }
            }
        }
    };
    std::vector<double> tip(count, -kInf);
    highest(h, c.r - corner, 0, tip);
    if (c.holder > c.r) highest(h, c.holder, c.length, tip);
    for (int j = 0; j < ny; ++j)
        for (int i = 0; i < nx; ++i)
            for (const Off& o : rim) {
                const int a = i + o.i, e = j + o.j;
                if (a >= 0 && e >= 0 && a < nx && e < ny) tip[id(i, j)] = std::max(tip[id(i, j)], h[id(a, e)] - o.up);
            }
    // What the cutter leaves: the lowest that any part of it comes to.
    std::vector<double> low(count, -kInf), under(count);
    for (size_t i = 0; i < count; ++i) under[i] = -tip[i];
    highest(under, c.r - corner, 0, low);
    for (double& z : low) z = -z;
    for (int j = 0; j < ny; ++j)
        for (int i = 0; i < nx; ++i)
            for (const Off& o : rim) {
                const int a = i + o.i, e = j + o.j;
                if (a >= 0 && e >= 0 && a < nx && e < ny) low[id(a, e)] = std::min(low[id(a, e)], tip[id(i, j)] + o.up);
            }
    const auto at = [&](const std::vector<double>& m, V3 l) {
        const int i = std::clamp(static_cast<int>(std::lround((l.x - x0) / cell)), 0, nx - 1), j = std::clamp(static_cast<int>(std::lround((l.y - y0) / cell)), 0, ny - 1);
        return m[id(i, j)];
    };
    std::vector<double> r(b.faces.size(), 0), area(b.faces.size(), 0);
    double all = 0;
    for (const Sample& k : samplesOf(t, kInf)) all += k.area;
    for (const Sample& k : samplesOf(t, all / 30000)) {
        const uint32_t face = t.skin().of[k.tri];
        area[face] += k.area;
        const double up = dot(k.n, dir);
        if (up < -0.02) continue;
        const V3 l = f.local(k.p);
        bool ok = false;
        if (up < 0.1) {
            // A wall is cut by the cutter's side, standing beside it.
            const V3 beside = f.local(k.p + norm(k.n - dir * up) * (c.r + 1.5 * cell));
            ok = at(tip, beside) <= l.z + cell && l.z - at(tip, beside) <= c.length;
        } else {
            const double slope = std::sqrt(1 - up * up) / up;
            ok = std::abs(at(low, l) - l.z) <= cell * (1 + 1.5 * std::min(slope, 10.0));
        }
        if (ok) r[face] += k.area;
    }
    for (size_t i = 0; i < r.size(); ++i)
        if (area[i] > 0) r[i] /= area[i];
    return r;
}

}  // namespace bro::cad
