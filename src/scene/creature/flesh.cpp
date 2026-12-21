#include "scene/creature/flesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace bro::scene::creature {

namespace {

// The least radius a part is drawn with, in cells.
constexpr float kThinnest = 0.6f;

// A part made ready to measure: its axis and section frame, its profile.
struct Shape {
    float a[3], d[3], s[3], v[3];   // from a, along it (unit), across it, its up
    float len, ra, rb, bulge;       // bulge: added at its middle, 4t(1-t) of it
    float iflat, iup, idown;        // its section's scales, inverted
    float flat, flatTo;             // how wide for its height at a, and how much more at b
    float pn;                       // its section's norm: 2 round, to 8 a rounded box
    float melt;
    float lean;                     // how far along it, for how far from it, its nearest ball lies on
    int bone;
    int run;
    bool cut;
};

Shape shapeOf(const FleshPart& p, float melt) {
    Shape h{};
    const float a[3] = {p.a.x, p.a.y, p.a.z}, b[3] = {p.b.x, p.b.y, p.b.z};
    float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (len > 1e-6f) for (float& c : d) c /= len;
    else { d[0] = 0; d[1] = 0; d[2] = 1; }
    // Across it level (square to the world's up), unless it is near upright: then square to forward.
    const float ref[3] = {0, std::fabs(d[1]) > 0.9f ? 0.0f : 1.0f, std::fabs(d[1]) > 0.9f ? 1.0f : 0.0f};
    float s[3] = {ref[1] * d[2] - ref[2] * d[1], ref[2] * d[0] - ref[0] * d[2], ref[0] * d[1] - ref[1] * d[0]};
    const float sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
    for (float& c : s) c /= sl;
    // (A part pointing down has its across flipped to keep +x its left.)
    if (s[0] < -1e-4f) for (float& c : s) c = -c;
    const float v[3] = {d[1] * s[2] - d[2] * s[1], d[2] * s[0] - d[0] * s[2], d[0] * s[1] - d[1] * s[0]};
    const float vs = (std::fabs(d[1]) > 0.9f ? v[2] : v[1]) < 0.0f ? -1.0f : 1.0f;   // its up up (or forward)
    for (int j = 0; j < 3; ++j) { h.a[j] = a[j]; h.d[j] = d[j]; h.s[j] = s[j]; h.v[j] = v[j] * vs; }
    h.len = len;
    h.ra = p.ra;
    h.rb = p.rb;
    h.bulge = p.mid >= 0.0f ? p.mid - 0.5f * (p.ra + p.rb) : 0.0f;
    h.iflat = 1.0f / (p.flat != 0.0f ? p.flat : 1.0f);
    h.flat = p.flat != 0.0f ? p.flat : 1.0f;
    h.flatTo = p.flatb > 0.0f ? p.flatb - h.flat : 0.0f;
    h.iup = 1.0f / (p.up > 0.0f ? p.up : 1.0f);
    h.idown = 1.0f / (p.down > 0.0f ? p.down : 1.0f);
    h.pn = 2.0f + 6.0f * std::clamp(p.square, 0.0f, 1.0f);
    h.melt = p.melt > 0.0f ? p.melt : melt;
    h.bone = p.bone;
    h.cut = p.cut;
    h.run = p.cut ? 0 : p.run;
    // A part of a run is the skin drawn over the balls along it, not a cone with a ball at each end: that skin leaves
    // each ball square to it, so where one part ends and the next goes on there is no crease.
    if (const float k = len > 1e-6f ? (p.rb - p.ra) / len : 0.0f; h.run != 0 && std::fabs(k) < 0.95f) h.lean = k / std::sqrt(1.0f - k * k);
    return h;
}

// How far (m) a point lies outside a part's surface (negative inside).
inline float partOff(const Shape& h, float x, float y, float z) {
    const float px = x - h.a[0], py = y - h.a[1], pz = z - h.a[2];
    const float along = px * h.d[0] + py * h.d[1] + pz * h.d[2];
    float at = along;
    if (h.lean != 0.0f) {
        const float u = (px * h.s[0] + py * h.s[1] + pz * h.s[2]) * h.iflat, w = px * h.v[0] + py * h.v[1] + pz * h.v[2];
        at += h.lean * std::sqrt(u * u + w * w);
    }
    const float t = h.len > 0.0f ? std::clamp(at / h.len, 0.0f, 1.0f) : 0.0f;
    const float ed = along - t * h.len;
    const float es = (px * h.s[0] + py * h.s[1] + pz * h.s[2]) * (h.flatTo != 0.0f ? 1.0f / (h.flat + h.flatTo * t) : h.iflat);
    const float ev = px * h.v[0] + py * h.v[1] + pz * h.v[2];
    const float evs = ev * (ev >= 0.0f ? h.iup : h.idown);
    const float r = h.ra + (h.rb - h.ra) * t + h.bulge * 4.0f * t * (1.0f - t);
    if (h.pn <= 2.01f) return std::sqrt(ed * ed + es * es + evs * evs) - r;
    // (Square: across its section the p-norm, a superellipse, flat sides with rounded corners.)
    const float m = std::max(std::fabs(es), std::fabs(evs));
    const float q = m > 1e-9f ? m * std::pow(std::pow(std::fabs(es) / m, h.pn) + std::pow(std::fabs(evs) / m, h.pn), 1.0f / h.pn) : 0.0f;
    return std::sqrt(ed * ed + q * q) - r;
}

// How much a part holds a point: over 1 inside it.
inline float held(const Shape& h, float d) { return std::exp(-std::max(-0.2f, d) / h.melt); }

// The body's field from what is added (U) and what is cut (C): over 1 inside.
// (A soft difference: 1/f = 1/U + C, so far from a cut it is U, and inside one it falls under 1.)
inline float bodyOf(float U, float C) { return U / (1.0f + U * C); }

}  // namespace

bool buildFlesh(const std::vector<FleshPart>& given, const FleshOptions& o, FleshMesh& out, size_t maxCells) {
    out = FleshMesh{};
    if (given.empty() || !(o.cell > 0.0f) || !(o.melt > 0.0f) || !(o.share > 0.0f)) return false;
    const float cell = o.cell, share = o.share;
    // No part thinner than the grid holds: a shank of less than about a cell
    // across falls between its corners and comes apart in beads (a coarse
    // level of detail's legs), so it is drawn that thick instead. (A cut is
    // left as it is: under a cell it carves nothing.)
    std::vector<Shape> shapes;
    shapes.reserve(given.size());
    const float thinnest = kThinnest * cell;
    bool any = false;
    for (const FleshPart& g : given) {
        FleshPart p = g;
        if (!p.cut) {
            const float w = std::min({p.flat > 0.0f ? p.flat : 1.0f, p.flatb > 0.0f ? p.flatb : 1.0f, p.up > 0.0f ? p.up : 1.0f, p.down > 0.0f ? p.down : 1.0f, 1.0f});
            p.ra = std::max(p.ra, thinnest / w);
            p.rb = std::max(p.rb, thinnest / w);
            if (p.mid >= 0.0f) p.mid = std::max(p.mid, thinnest / w);
            any = true;
        }
        shapes.push_back(shapeOf(p, o.melt));
    }
    if (!any) return false;
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    std::vector<std::array<float, 6>> box(shapes.size());
    std::vector<float> room(shapes.size());
    for (size_t n = 0; n < shapes.size(); ++n) {
        const Shape& h = shapes[n];
        room[n] = 5.0f * h.melt + 2.0f * cell;
        // (A square section's corners reach out to √2 of its radius.)
        const float r = std::max({h.ra, h.rb, h.ra + h.bulge, h.rb + h.bulge}) * std::max({1.0f / h.iflat, h.flat + h.flatTo, 1.0f / h.iup, 1.0f / h.idown, 1.0f}) * (h.pn > 2.01f ? 1.42f : 1.0f) + room[n];
        for (int j = 0; j < 3; ++j) {
            const float e = h.a[j] + h.d[j] * h.len;
            box[n][j] = std::min(h.a[j], e) - r;
            box[n][3 + j] = std::max(h.a[j], e) + r;
            if (h.cut) continue;
            lo[j] = std::min(lo[j], box[n][j]);
            hi[j] = std::max(hi[j], box[n][3 + j]);
        }
    }
    const int nx = static_cast<int>(std::ceil((hi[0] - lo[0]) / cell)) + 1;
    const int ny = static_cast<int>(std::ceil((hi[1] - lo[1]) / cell)) + 1;
    const int nz = static_cast<int>(std::ceil((hi[2] - lo[2]) / cell)) + 1;
    const size_t total = static_cast<size_t>(nx) * ny * nz;
    if (nx < 3 || ny < 3 || nz < 3 || total > maxCells) return false;
    auto at = [&](int i, int j, int k) { return (static_cast<size_t>(k) * ny + j) * nx + i; };

    // What every part adds (or cuts) at each corner of the grid: over 1 is inside.
    std::vector<float> full(total, 0.0f), carved;
    const int dims[3] = {nx, ny, nz};
    auto corners = [&](const std::array<float, 6>& b, int r0[3], int r1[3]) {
        for (int j = 0; j < 3; ++j) {
            r0[j] = std::clamp(static_cast<int>(std::lround((b[j] - lo[j]) / cell)), 0, dims[j] - 1);
            r1[j] = std::clamp(static_cast<int>(std::lround((b[3 + j] - lo[j]) / cell)), 0, dims[j] - 1);
        }
    };
    for (size_t n = 0; n < shapes.size(); ++n) {
        const Shape& h = shapes[n];
        if (h.run != 0) continue;
        if (h.cut && carved.empty()) carved.assign(total, 0.0f);
        std::vector<float>& into = h.cut ? carved : full;
        int r0[3], r1[3];
        corners(box[n], r0, r1);
        for (int k = r0[2]; k <= r1[2]; ++k)
            for (int j = r0[1]; j <= r1[1]; ++j)
                for (int i = r0[0]; i <= r1[0]; ++i)
                    into[at(i, j, k)] += held(h, partOff(h, lo[0] + i * cell, lo[1] + j * cell, lo[2] + k * cell));
    }
    // A run is one volume: the most any of its parts holds a place, not the sum, which swells where two meet.
    std::vector<int> runs;
    for (const Shape& h : shapes)
        if (h.run != 0 && std::find(runs.begin(), runs.end(), h.run) == runs.end()) runs.push_back(h.run);
    std::vector<float> one;
    for (const int run : runs) {
        std::array<float, 6> whole{1e9f, 1e9f, 1e9f, -1e9f, -1e9f, -1e9f};
        for (size_t n = 0; n < shapes.size(); ++n)
            if (shapes[n].run == run)
                for (int j = 0; j < 3; ++j) {
                    whole[j] = std::min(whole[j], box[n][j]);
                    whole[3 + j] = std::max(whole[3 + j], box[n][3 + j]);
                }
        int w0[3], w1[3];
        corners(whole, w0, w1);
        const size_t wx = static_cast<size_t>(w1[0] - w0[0] + 1), wy = static_cast<size_t>(w1[1] - w0[1] + 1);
        one.assign(wx * wy * static_cast<size_t>(w1[2] - w0[2] + 1), 0.0f);
        auto in = [&](int i, int j, int k) { return (static_cast<size_t>(k - w0[2]) * wy + (j - w0[1])) * wx + (i - w0[0]); };
        for (size_t n = 0; n < shapes.size(); ++n) {
            const Shape& h = shapes[n];
            if (h.run != run) continue;
            int r0[3], r1[3];
            corners(box[n], r0, r1);
            for (int k = r0[2]; k <= r1[2]; ++k)
                for (int j = r0[1]; j <= r1[1]; ++j)
                    for (int i = r0[0]; i <= r1[0]; ++i) {
                        float& most = one[in(i, j, k)];
                        most = std::max(most, held(h, partOff(h, lo[0] + i * cell, lo[1] + j * cell, lo[2] + k * cell)));
                    }
        }
        for (int k = w0[2]; k <= w1[2]; ++k)
            for (int j = w0[1]; j <= w1[1]; ++j)
                for (int i = w0[0]; i <= w1[0]; ++i) full[at(i, j, k)] += one[in(i, j, k)];
    }
    if (!carved.empty())
        for (size_t q = 0; q < total; ++q) full[q] = bodyOf(full[q], carved[q]);
    carved = {};
    auto depth = [&](size_t q) { return -std::log(full[q] + 1e-9f); };

    // A vertex in each cell the surface passes through, at the mean of where it crosses the cell's edges.
    std::vector<int32_t> of(total, -1);
    int edges[12][2];
    {
        int e = 0;
        for (int c = 0; c < 8; ++c)
            for (int bit : {1, 2, 4})
                if (!(c & bit)) { edges[e][0] = c; edges[e][1] = c | bit; ++e; }
    }
    auto& positions = out.positions;
    for (int k = 0; k + 1 < nz; ++k)
        for (int j = 0; j + 1 < ny; ++j)
            for (int i = 0; i + 1 < nx; ++i) {
                float v[8];
                int inside = 0;
                for (int c = 0; c < 8; ++c) {
                    v[c] = full[at(i + (c & 1), j + ((c >> 1) & 1), k + (c >> 2))];
                    if (v[c] > 1.0f) ++inside;
                }
                if (inside == 0 || inside == 8) continue;
                float x = 0, y = 0, z = 0;
                int cnt = 0;
                for (const auto& e : edges) {
                    const int a = e[0], b = e[1];
                    if ((v[a] > 1.0f) == (v[b] > 1.0f)) continue;
                    const float da = -std::log(v[a] + 1e-9f), db = -std::log(v[b] + 1e-9f), t = da / (da - db);
                    const float pa[3] = {float(a & 1), float((a >> 1) & 1), float(a >> 2)};
                    const float pb[3] = {float(b & 1), float((b >> 1) & 1), float(b >> 2)};
                    x += pa[0] + (pb[0] - pa[0]) * t;
                    y += pa[1] + (pb[1] - pa[1]) * t;
                    z += pa[2] + (pb[2] - pa[2]) * t;
                    ++cnt;
                }
                of[at(i, j, k)] = static_cast<int32_t>(positions.size() / 3);
                positions.push_back(lo[0] + (i + x / cnt) * cell);
                positions.push_back(lo[1] + (j + y / cnt) * cell);
                positions.push_back(lo[2] + (k + z / cnt) * cell);
            }
    const size_t sx = 1, sy = static_cast<size_t>(nx), sz = static_cast<size_t>(nx) * ny;
    const size_t dirs[3][3] = {{sx, sy, sz}, {sy, sz, sx}, {sz, sx, sy}};
    for (int k = 1; k + 1 < nz; ++k)
        for (int j = 1; j + 1 < ny; ++j)
            for (int i = 1; i + 1 < nx; ++i) {
                const size_t q = at(i, j, k);
                const bool here = depth(q) < 0.0f;
                for (const auto& d : dirs) {
                    if (here == (depth(q + d[0]) < 0.0f)) continue;
                    const int32_t a = of[q - d[1] - d[2]], b = of[q - d[2]], c = of[q], e = of[q - d[1]];
                    if (a < 0 || b < 0 || c < 0 || e < 0) continue;
                    const uint32_t A = a, B = b, C = c, D = e;
                    if (here) out.indices.insert(out.indices.end(), {A, B, C, A, C, D});
                    else out.indices.insert(out.indices.end(), {A, C, B, A, D, C});
                }
            }

    // Each vertex faces away from the flesh, and goes with the bones nearest it.
    const size_t count = positions.size() / 3;
    out.normals.assign(3 * count, 0.0f);
    out.weights.assign(4 * count, 0.0f);
    out.bones.assign(4 * count, 0u);
    std::vector<float> most(runs.size());
    std::vector<size_t> runOf(shapes.size(), 0);
    for (size_t n = 0; n < shapes.size(); ++n) runOf[n] = static_cast<size_t>(std::find(runs.begin(), runs.end(), shapes[n].run) - runs.begin());
    auto sum = [&](float x, float y, float z) {
        float U = 0.0f, C = 0.0f;
        std::fill(most.begin(), most.end(), 0.0f);
        for (size_t n = 0; n < shapes.size(); ++n) {
            const float d = partOff(shapes[n], x, y, z);
            if (!(d < room[n])) continue;
            const float w = held(shapes[n], d);
            if (shapes[n].run != 0) most[runOf[n]] = std::max(most[runOf[n]], w);
            else (shapes[n].cut ? C : U) += w;
        }
        for (const float w : most) U += w;
        return -std::log(bodyOf(U, C) + 1e-9f);
    };
    std::vector<std::pair<int, float>> hold;
    // Whether bone b is a, one of a's ancestors within two links, or one of a's children (FleshOptions::parents).
    auto up = [&](int b, int k) { while (k-- > 0 && b >= 0 && b < static_cast<int>(o.parents.size())) b = o.parents[b]; return b; };
    auto inLine = [&](int a, int b) { return b == a || up(a, 1) == b || up(a, 2) == b || up(b, 1) == a; };
    for (size_t q = 0; q < count; ++q) {
        const float x = positions[3 * q], y = positions[3 * q + 1], z = positions[3 * q + 2], e = cell * 0.5f;
        const float g[3] = {sum(x + e, y, z) - sum(x - e, y, z), sum(x, y + e, z) - sum(x, y - e, z), sum(x, y, z + e) - sum(x, y, z - e)};
        float l = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
        if (!(l > 0.0f)) l = 1.0f;
        for (int j = 0; j < 3; ++j) out.normals[3 * q + j] = g[j] / l;
        hold.clear();
        for (const Shape& h : shapes) {
            if (h.cut) continue;
            const float w = std::exp(-std::max(-4.0f * share, partOff(h, x, y, z)) / share);
            if (w <= 1e-4f) continue;
            auto it = std::find_if(hold.begin(), hold.end(), [&](const auto& b) { return b.first == h.bone; });
            if (it == hold.end()) hold.emplace_back(h.bone, w);
            else it->second += w;
        }
        std::stable_sort(hold.begin(), hold.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        if (!o.parents.empty() && !hold.empty()) {
            // Only the strongest bone's own line keeps a hold.
            const int top = hold.front().first;
            hold.erase(std::remove_if(hold.begin() + 1, hold.end(), [&](const auto& b) { return !inLine(top, b.first); }), hold.end());
        }
        const size_t m = std::min<size_t>(4, hold.size());
        float all = 0.0f;
        for (size_t i = 0; i < m; ++i) all += hold[i].second;
        for (size_t i = 0; i < m; ++i) {
            out.bones[4 * q + i] = static_cast<uint32_t>(std::max(0, hold[i].first));
            out.weights[4 * q + i] = hold[i].second / all;
        }
        if (m == 0) out.weights[4 * q] = 1.0f;
    }
    return true;
}

} // namespace bro::scene::creature
