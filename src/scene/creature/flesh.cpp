#include "scene/creature/flesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace bro::scene::creature {

namespace {

// The least radius a part is drawn with, in cells.
constexpr float kThinnest = 0.6f;

// How far (m) a point lies outside a part's surface (negative inside).
inline float partOff(const FleshPart& s, float x, float y, float z) {
    const float ax = s.a.x, ay = s.a.y, az = s.a.z;
    const float bx = s.b.x - ax, by = s.b.y - ay, bz = s.b.z - az, l = bx * bx + by * by + bz * bz;
    const float t = l > 0.0f ? std::clamp(((x - ax) * bx + (y - ay) * by + (z - az) * bz) / l, 0.0f, 1.0f) : 0.0f;
    const float dx = (x - ax - bx * t) / (s.flat != 0.0f ? s.flat : 1.0f), dy = y - ay - by * t, dz = z - az - bz * t;
    return std::sqrt(dx * dx + dy * dy + dz * dz) - (s.ra + (s.rb - s.ra) * t);
}

}  // namespace

bool buildFlesh(const std::vector<FleshPart>& given, const FleshOptions& o, FleshMesh& out, size_t maxCells) {
    out = FleshMesh{};
    if (given.empty() || !(o.cell > 0.0f) || !(o.melt > 0.0f) || !(o.share > 0.0f)) return false;
    const float cell = o.cell, melt = o.melt, share = o.share;
    // No part thinner than the grid holds: a shank of less than about a cell
    // across falls between its corners and comes apart in beads (a coarse
    // level of detail's legs), so it is drawn that thick instead.
    std::vector<FleshPart> parts(given);
    const float thinnest = kThinnest * cell;
    for (FleshPart& s : parts) {
        const float w = s.flat > 0.0f ? std::min(1.0f, s.flat) : 1.0f;
        s.ra = std::max(s.ra, thinnest / w);
        s.rb = std::max(s.rb, thinnest / w);
    }
    const float room = 5.0f * melt + 2.0f * cell;
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    std::vector<std::array<float, 6>> box(parts.size());
    for (size_t n = 0; n < parts.size(); ++n) {
        const FleshPart& s = parts[n];
        const float a[3] = {s.a.x, s.a.y, s.a.z}, b[3] = {s.b.x, s.b.y, s.b.z};
        for (int j = 0; j < 3; ++j) {
            box[n][j] = std::min(a[j] - s.ra, b[j] - s.rb) - room;
            box[n][3 + j] = std::max(a[j] + s.ra, b[j] + s.rb) + room;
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

    // What every part adds at each corner of the grid: over 1 is inside.
    std::vector<float> full(total, 0.0f);
    const int dims[3] = {nx, ny, nz};
    for (size_t n = 0; n < parts.size(); ++n) {
        int r0[3], r1[3];
        for (int j = 0; j < 3; ++j) {
            r0[j] = std::clamp(static_cast<int>(std::lround((box[n][j] - lo[j]) / cell)), 0, dims[j] - 1);
            r1[j] = std::clamp(static_cast<int>(std::lround((box[n][3 + j] - lo[j]) / cell)), 0, dims[j] - 1);
        }
        for (int k = r0[2]; k <= r1[2]; ++k)
            for (int j = r0[1]; j <= r1[1]; ++j)
                for (int i = r0[0]; i <= r1[0]; ++i) {
                    const float d = partOff(parts[n], lo[0] + i * cell, lo[1] + j * cell, lo[2] + k * cell);
                    full[at(i, j, k)] += std::exp(-std::max(-0.2f, d) / melt);
                }
    }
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
    auto sum = [&](float x, float y, float z) {
        float f = 0.0f;
        for (const FleshPart& s : parts) {
            const float d = partOff(s, x, y, z);
            if (d < room) f += std::exp(-d / melt);
        }
        return -std::log(f + 1e-9f);
    };
    std::vector<std::pair<int, float>> held;
    for (size_t q = 0; q < count; ++q) {
        const float x = positions[3 * q], y = positions[3 * q + 1], z = positions[3 * q + 2], e = cell * 0.5f;
        const float g[3] = {sum(x + e, y, z) - sum(x - e, y, z), sum(x, y + e, z) - sum(x, y - e, z), sum(x, y, z + e) - sum(x, y, z - e)};
        float l = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
        if (!(l > 0.0f)) l = 1.0f;
        for (int j = 0; j < 3; ++j) out.normals[3 * q + j] = g[j] / l;
        held.clear();
        for (const FleshPart& s : parts) {
            const float w = std::exp(-std::max(-4.0f * share, partOff(s, x, y, z)) / share);
            if (w <= 1e-4f) continue;
            auto it = std::find_if(held.begin(), held.end(), [&](const auto& h) { return h.first == s.bone; });
            if (it == held.end()) held.emplace_back(s.bone, w);
            else it->second += w;
        }
        std::stable_sort(held.begin(), held.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        const size_t m = std::min<size_t>(4, held.size());
        float all = 0.0f;
        for (size_t i = 0; i < m; ++i) all += held[i].second;
        for (size_t i = 0; i < m; ++i) {
            out.bones[4 * q + i] = static_cast<uint32_t>(std::max(0, held[i].first));
            out.weights[4 * q + i] = held[i].second / all;
        }
        if (m == 0) out.weights[4 * q] = 1.0f;
    }
    return true;
}

} // namespace bro::scene::creature
