// 3D implicit SDF procedural field colliders (lazy watertight Surface Nets patches +
// double-precision sphere-tracing raycast) and native batch raycast support.

#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;

namespace {

inline double evalSdf(const FieldState& f, double wx, double wy, double wz) noexcept {
    const double d = f.sampler->eval3(wx - f.desc.origin[0], wy - f.desc.origin[1], wz - f.desc.origin[2]);
    return std::isfinite(d) ? (d - f.desc.iso) : 1e6;
}

inline bool clipRayAABB(const double o[3], const double d[3],
                        const double mn[3], const double mx[3],
                        double& tMin, double& tMax) noexcept {
    for (int k = 0; k < 3; ++k) {
        if (std::fabs(d[k]) < 1e-12) {
            if (o[k] < mn[k] || o[k] > mx[k]) return false;
            continue;
        }
        const double inv = 1.0 / d[k];
        double t0 = (mn[k] - o[k]) * inv;
        double t1 = (mx[k] - o[k]) * inv;
        if (t0 > t1) std::swap(t0, t1);
        tMin = std::max(tMin, t0);
        tMax = std::min(tMax, t1);
        if (tMin > tMax) return false;
    }
    return true;
}

inline void emitOrientedQuad(const std::vector<b3Vec3>& verts,
                             std::vector<std::int32_t>& indices,
                             std::int32_t v0, std::int32_t v1,
                             std::int32_t v2, std::int32_t v3,
                             float outX, float outY, float outZ) {
    if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0) return;
    const b3Vec3 a = verts[static_cast<std::size_t>(v0)];
    const b3Vec3 b = verts[static_cast<std::size_t>(v1)];
    const b3Vec3 c = verts[static_cast<std::size_t>(v2)];
    const float e1x = b.x - a.x, e1y = b.y - a.y, e1z = b.z - a.z;
    const float e2x = c.x - a.x, e2y = c.y - a.y, e2z = c.z - a.z;
    const float nx = e1y * e2z - e1z * e2y;
    const float ny = e1z * e2x - e1x * e2z;
    const float nz = e1x * e2y - e1y * e2x;
    const float dotOut = nx * outX + ny * outY + nz * outZ;
    if (dotOut >= 0.0f) {
        indices.push_back(v0); indices.push_back(v1); indices.push_back(v2);
        indices.push_back(v0); indices.push_back(v2); indices.push_back(v3);
    } else {
        indices.push_back(v0); indices.push_back(v2); indices.push_back(v1);
        indices.push_back(v0); indices.push_back(v3); indices.push_back(v2);
    }
}

// The chunk at (cx, cy, cz), made if it is not yet: true when it was made
// (sampled) now.
bool buildSdfPatch(b3WorldId worldId, const b3ShapeDef& sd, FieldState& f,
                   std::int32_t cx, std::int32_t cy, std::int32_t cz,
                   std::uint64_t tick) {
    const PatchKey key{cy, cx, cz};
    auto it = f.patches.find(key);
    if (it != f.patches.end()) {
        it->second.lastUsed = tick;
        return false;
    }

    const int N = std::clamp(f.desc.patchCells, 4, 24);
    const double cell = static_cast<double>(f.desc.cell);
    const double span = static_cast<double>(N) * cell;
    const double x0 = static_cast<double>(cx) * span;
    const double y0 = static_cast<double>(cy) * span;
    const double z0 = static_cast<double>(cz) * span;
    const double midX = x0 + 0.5 * span;
    const double midY = y0 + 0.5 * span;
    const double midZ = z0 + 0.5 * span;

    FieldPatch patch;
    patch.min[0] = x0; patch.min[1] = y0; patch.min[2] = z0;
    patch.max[0] = x0 + span; patch.max[1] = y0 + span; patch.max[2] = z0 + span;
    patch.lastUsed = tick;

    // Fast 1-sample cull for chunks completely in empty air or deep solid rock.
    // Use a generous conservative margin so approximate/non-unit-gradient SDFs never miss.
    const double halfDiag = 0.5 * std::sqrt(3.0) * (span + 2.0 * cell);
    const double dMid = evalSdf(f, midX, midY, midZ);
    if (std::fabs(dMid) > halfDiag * 1.5 + 2.0 * cell) {
        f.patches.emplace(key, patch);
        f.evictIfFull(tick);
        return true;
    }

    // Evaluate (N+2)^3 grid points covering cells 0..N (1-cell border on +X/+Y/+Z)
    // so adjacent chunks partition every grid edge cleanly with zero cracks.
    const int M = N + 2;
    const std::size_t gridCount = static_cast<std::size_t>(M) * M * M;
    std::vector<double> coords(gridCount * 3);
    std::vector<double> vals(gridCount);
    const double ox = f.desc.origin[0], oy = f.desc.origin[1], oz = f.desc.origin[2];
    std::size_t idx = 0;
    for (int iz = 0; iz < M; ++iz) {
        const double lz = (z0 + static_cast<double>(iz) * cell) - oz;
        for (int iy = 0; iy < M; ++iy) {
            const double ly = (y0 + static_cast<double>(iy) * cell) - oy;
            for (int ix = 0; ix < M; ++ix) {
                coords[3 * idx] = (x0 + static_cast<double>(ix) * cell) - ox;
                coords[3 * idx + 1] = ly;
                coords[3 * idx + 2] = lz;
                ++idx;
            }
        }
    }
    f.sampler->evalBatch3(coords.data(), gridCount, vals.data());

    bool hasNeg = false, hasPos = false;
    for (std::size_t k = 0; k < gridCount; ++k) {
        const double v = std::isfinite(vals[k]) ? (vals[k] - f.desc.iso) : 1e6;
        vals[k] = v;
        if (v < 0.0) hasNeg = true;
        else hasPos = true;
    }
    if (!hasNeg || !hasPos) {
        f.patches.emplace(key, patch);
        f.evictIfFull(tick);
        return true;
    }

    const auto gAt = [M, &vals](int x, int y, int z) noexcept -> double {
        return vals[static_cast<std::size_t>((z * M + y) * M + x)];
    };

    // Place one vertex per active cell in [0..N]^3 (C = N + 1 cells per axis).
    const int C = N + 1;
    std::vector<std::int32_t> cellVert(static_cast<std::size_t>(C) * C * C, -1);
    std::vector<b3Vec3> verts;
    verts.reserve(static_cast<std::size_t>(N * N * 3));

    static constexpr int kEdges[12][2] = {
        {0, 1}, {2, 3}, {4, 5}, {6, 7},
        {0, 2}, {1, 3}, {4, 6}, {5, 7},
        {0, 4}, {1, 5}, {2, 6}, {3, 7}
    };
    static constexpr float kCorner[8][3] = {
        {0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0},
        {0, 0, 1}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}
    };

    const float cellF = static_cast<float>(cell);
    const float halfSpanF = static_cast<float>(0.5 * span);
    for (int czIdx = 0; czIdx < C; ++czIdx) {
        for (int cyIdx = 0; cyIdx < C; ++cyIdx) {
            for (int cxIdx = 0; cxIdx < C; ++cxIdx) {
                double cv[8];
                int mask = 0;
                for (int c = 0; c < 8; ++c) {
                    cv[c] = gAt(cxIdx + (c & 1), cyIdx + ((c >> 1) & 1), czIdx + ((c >> 2) & 1));
                    if (cv[c] < 0.0) mask |= (1 << c);
                }
                if (mask == 0 || mask == 255) continue;

                float px = 0.0f, py = 0.0f, pz = 0.0f;
                int crossings = 0;
                for (int e = 0; e < 12; ++e) {
                    const int a = kEdges[e][0], b = kEdges[e][1];
                    const double da = cv[a], db = cv[b];
                    if ((da < 0.0) == (db < 0.0)) continue;
                    const double denom = da - db;
                    const float t = (std::fabs(denom) > 1e-12)
                        ? static_cast<float>(std::clamp(da / denom, 0.0, 1.0))
                        : 0.5f;
                    px += kCorner[a][0] + t * (kCorner[b][0] - kCorner[a][0]);
                    py += kCorner[a][1] + t * (kCorner[b][1] - kCorner[a][1]);
                    pz += kCorner[a][2] + t * (kCorner[b][2] - kCorner[a][2]);
                    ++crossings;
                }
                if (crossings <= 0) continue;
                const float invC = 1.0f / static_cast<float>(crossings);
                const float lx = (static_cast<float>(cxIdx) + px * invC) * cellF - halfSpanF;
                const float ly = (static_cast<float>(cyIdx) + py * invC) * cellF - halfSpanF;
                const float lz = (static_cast<float>(czIdx) + pz * invC) * cellF - halfSpanF;
                cellVert[static_cast<std::size_t>((czIdx * C + cyIdx) * C + cxIdx)] =
                    static_cast<std::int32_t>(verts.size());
                verts.push_back(b3Vec3{lx, ly, lz});
            }
        }
    }

    if (verts.empty()) {
        f.patches.emplace(key, patch);
        f.evictIfFull(tick);
        return true;
    }

    const auto cVert = [C, &cellVert](int x, int y, int z) noexcept -> std::int32_t {
        return cellVert[static_cast<std::size_t>((z * C + y) * C + x)];
    };

    std::vector<std::int32_t> indices;
    indices.reserve(verts.size() * 6);

    // X-directed edges: ix in [0..N-1], iy in [1..N], iz in [1..N]
    for (int iz = 1; iz <= N; ++iz) {
        for (int iy = 1; iy <= N; ++iy) {
            for (int ix = 0; ix < N; ++ix) {
                const double d0 = gAt(ix, iy, iz);
                const double d1 = gAt(ix + 1, iy, iz);
                if ((d0 < 0.0) == (d1 < 0.0)) continue;
                const float outX = (d1 >= 0.0) ? 1.0f : -1.0f;
                emitOrientedQuad(verts, indices,
                                 cVert(ix, iy - 1, iz - 1),
                                 cVert(ix, iy, iz - 1),
                                 cVert(ix, iy, iz),
                                 cVert(ix, iy - 1, iz),
                                 outX, 0.0f, 0.0f);
            }
        }
    }

    // Y-directed edges: ix in [1..N], iy in [0..N-1], iz in [1..N]
    for (int iz = 1; iz <= N; ++iz) {
        for (int iy = 0; iy < N; ++iy) {
            for (int ix = 1; ix <= N; ++ix) {
                const double d0 = gAt(ix, iy, iz);
                const double d1 = gAt(ix, iy + 1, iz);
                if ((d0 < 0.0) == (d1 < 0.0)) continue;
                const float outY = (d1 >= 0.0) ? 1.0f : -1.0f;
                emitOrientedQuad(verts, indices,
                                 cVert(ix - 1, iy, iz - 1),
                                 cVert(ix - 1, iy, iz),
                                 cVert(ix, iy, iz),
                                 cVert(ix, iy, iz - 1),
                                 0.0f, outY, 0.0f);
            }
        }
    }

    // Z-directed edges: ix in [1..N], iy in [1..N], iz in [0..N-1]
    for (int iz = 0; iz < N; ++iz) {
        for (int iy = 1; iy <= N; ++iy) {
            for (int ix = 1; ix <= N; ++ix) {
                const double d0 = gAt(ix, iy, iz);
                const double d1 = gAt(ix, iy, iz + 1);
                if ((d0 < 0.0) == (d1 < 0.0)) continue;
                const float outZ = (d1 >= 0.0) ? 1.0f : -1.0f;
                emitOrientedQuad(verts, indices,
                                 cVert(ix - 1, iy - 1, iz),
                                 cVert(ix, iy - 1, iz),
                                 cVert(ix, iy, iz),
                                 cVert(ix - 1, iy, iz),
                                 0.0f, 0.0f, outZ);
            }
        }
    }

    if (indices.empty()) {
        f.patches.emplace(key, patch);
        f.evictIfFull(tick);
        return true;
    }

    b3MeshDef md = {};
    md.vertices = verts.data();
    md.indices = indices.data();
    md.vertexCount = static_cast<int>(verts.size());
    md.triangleCount = static_cast<int>(indices.size() / 3);
    md.identifyEdges = true;
    b3MeshData* mesh = b3CreateMesh(&md, nullptr, 0);
    if (!mesh) return true;

    b3BodyDef bd = b3DefaultBodyDef();
    bd.type = b3_staticBody;
    bd.position = b3Pos{midX, midY, midZ};
    bd.userData = tag(f.bodySlot);
    b3BodyId bid = b3CreateBody(worldId, &bd);
    b3CreateMeshShape(bid, &sd, mesh, b3Vec3{1.0f, 1.0f, 1.0f});

    patch.bodyId = bid;
    patch.mesh = mesh;
    f.patches.emplace(key, patch);
    f.evictIfFull(tick);
    return true;
}

}  // namespace

void ensureSdfPatchesForAABB(b3WorldId worldId, const b3ShapeDef& sd, FieldState& f,
                             const double min[3], const double max[3], std::uint64_t tick) {
    double qMin[3] = {min[0], min[1], min[2]};
    double qMax[3] = {max[0], max[1], max[2]};
    if (f.desc.hasBounds) {
        for (int k = 0; k < 3; ++k) {
            qMin[k] = std::max(qMin[k], f.desc.boundsMin[k]);
            qMax[k] = std::min(qMax[k], f.desc.boundsMax[k]);
            if (qMin[k] > qMax[k]) return;
        }
    }
    const int N = std::clamp(f.desc.patchCells, 4, 24);
    const double span = static_cast<double>(N) * static_cast<double>(f.desc.cell);
    const std::int32_t ix0 = static_cast<std::int32_t>(std::floor(qMin[0] / span));
    const std::int32_t ix1 = static_cast<std::int32_t>(std::floor(qMax[0] / span));
    const std::int32_t iy0 = static_cast<std::int32_t>(std::floor(qMin[1] / span));
    const std::int32_t iy1 = static_cast<std::int32_t>(std::floor(qMax[1] / span));
    const std::int32_t iz0 = static_cast<std::int32_t>(std::floor(qMin[2] / span));
    const std::int32_t iz1 = static_cast<std::int32_t>(std::floor(qMax[2] / span));

    // (At most 27 chunks made per call: one already made only has its use
    // refreshed, and does not count. At most 512 visited, for a box too
    // large to be a body's.)
    int built = 0, visited = 0;
    for (std::int32_t iz = iz0; iz <= iz1 && built < 27 && visited < 512; ++iz) {
        for (std::int32_t iy = iy0; iy <= iy1 && built < 27 && visited < 512; ++iy) {
            for (std::int32_t ix = ix0; ix <= ix1 && built < 27 && visited < 512; ++ix, ++visited) {
                if (buildSdfPatch(worldId, sd, f, ix, iy, iz, tick)) ++built;
            }
        }
    }
}

void raycastSdfField(const FieldState& f, const double o[3], const double d[3], RayHitD& best) {
    if (!f.sampler) return;
    double t0 = 0.0, t1 = best.distance;
    if (f.desc.hasBounds) {
        if (!clipRayAABB(o, d, f.desc.boundsMin, f.desc.boundsMax, t0, t1)) return;
        if (t0 >= t1) return;
    }

    const double cell = static_cast<double>(std::max(0.1f, f.desc.cell));
    double tPrev = t0;
    double dPrev = evalSdf(f, o[0] + d[0] * t0, o[1] + d[1] * t0, o[2] + d[2] * t0);
    if (dPrev <= 0.0) return;

    const double minStep = std::max(0.05, 0.2 * cell);
    const double maxStep = std::max(cell * 4.0, 16.0);
    double t = t0;
    for (int iter = 0; iter < 4096 && t < t1; ++iter) {
        const double step = std::clamp(0.65 * dPrev, minStep, maxStep);
        const double tNext = std::min(t1, t + step);
        const double dv = evalSdf(f, o[0] + d[0] * tNext, o[1] + d[1] * tNext, o[2] + d[2] * tNext);
        if (dv <= 0.0) {
            double a = tPrev, b = tNext;
            for (int r = 0; r < 10; ++r) {
                const double m = 0.5 * (a + b);
                if (evalSdf(f, o[0] + d[0] * m, o[1] + d[1] * m, o[2] + d[2] * m) > 0.0) a = m;
                else b = m;
            }
            const double th = 0.5 * (a + b);
            if (th < best.distance) {
                const double hp[3] = {o[0] + d[0] * th, o[1] + d[1] * th, o[2] + d[2] * th};
                float n[3] = {0.0f, 1.0f, 0.0f};
                sampleSdfFieldNormal(f, hp, std::max(0.05, 0.25 * cell), n);
                best.hit = true;
                best.body = f.bodySlot;
                best.instance = -1;
                best.distance = th;
                best.point[0] = hp[0]; best.point[1] = hp[1]; best.point[2] = hp[2];
                best.normal[0] = n[0]; best.normal[1] = n[1]; best.normal[2] = n[2];
            }
            return;
        }
        tPrev = tNext;
        dPrev = dv;
        t = tNext;
    }
}

double sampleSdfField(const FieldState& f, const double coords[3]) {
    return evalSdf(f, coords[0], coords[1], coords[2]);
}

void sampleSdfFieldNormal(const FieldState& f, const double coords[3], double step, float outNormal[3]) {
    const double eps = step > 1e-4 ? step : std::max(0.05, 0.25 * static_cast<double>(f.desc.cell));
    const double gx = evalSdf(f, coords[0] + eps, coords[1], coords[2]) -
                      evalSdf(f, coords[0] - eps, coords[1], coords[2]);
    const double gy = evalSdf(f, coords[0], coords[1] + eps, coords[2]) -
                      evalSdf(f, coords[0], coords[1] - eps, coords[2]);
    const double gz = evalSdf(f, coords[0], coords[1], coords[2] + eps) -
                      evalSdf(f, coords[0], coords[1], coords[2] - eps);
    const double l = std::sqrt(gx * gx + gy * gy + gz * gz);
    if (l > 1e-12) {
        outNormal[0] = static_cast<float>(gx / l);
        outNormal[1] = static_cast<float>(gy / l);
        outNormal[2] = static_cast<float>(gz / l);
    } else {
        outNormal[0] = 0.0f; outNormal[1] = 1.0f; outNormal[2] = 0.0f;
    }
}

void sampleSdfFieldBatch(const FieldState& f, const double* coords, std::size_t count, double* out) {
    const double ox = f.desc.origin[0], oy = f.desc.origin[1], oz = f.desc.origin[2];
    const double iso = f.desc.iso;
    if (ox == 0.0 && oy == 0.0 && oz == 0.0) {
        f.sampler->evalBatch3(coords, count, out);
    } else {
        std::vector<double> shifted(count * 3);
        for (std::size_t i = 0; i < count; ++i) {
            shifted[3 * i] = coords[3 * i] - ox;
            shifted[3 * i + 1] = coords[3 * i + 1] - oy;
            shifted[3 * i + 2] = coords[3 * i + 2] - oz;
        }
        f.sampler->evalBatch3(shifted.data(), count, out);
    }
    if (iso != 0.0) {
        for (std::size_t i = 0; i < count; ++i) out[i] -= iso;
    }
}

std::size_t World::raycastBatchD(const double* origins, const double* dirs,
                                 const double* maxDistances, std::size_t maxDistStride,
                                 std::size_t count, std::uint32_t mask, double* outHits) const {
    if (!origins || !dirs || !maxDistances || !outHits || count == 0) return 0;
    std::size_t hitCount = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const double maxDist = maxDistances[maxDistStride ? i : 0];
        const RayHitD r = raycastD(origins + i * 3, dirs + i * 3, maxDist, mask);
        double* dst = outHits + i * 9;
        if (r.hit) {
            ++hitCount;
            dst[0] = r.distance;
            dst[1] = r.point[0];
            dst[2] = r.point[1];
            dst[3] = r.point[2];
            dst[4] = static_cast<double>(r.normal[0]);
            dst[5] = static_cast<double>(r.normal[1]);
            dst[6] = static_cast<double>(r.normal[2]);
            dst[7] = r.body == kWorld ? -1.0 : static_cast<double>(r.body);   // (a structure's standing cell: no body)
            dst[8] = static_cast<double>(r.instance);
        } else {
            dst[0] = -1.0;
            dst[1] = 0.0; dst[2] = 0.0; dst[3] = 0.0;
            dst[4] = 0.0; dst[5] = 0.0; dst[6] = 0.0;
            dst[7] = -1.0;
            dst[8] = -1.0;
        }
    }
    return hitCount;
}

}  // namespace bro::dynamics
