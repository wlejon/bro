#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;

namespace {

struct PatchKey {
    std::int32_t face = 0;
    std::int32_t ix = 0;
    std::int32_t iz = 0;
    bool operator==(const PatchKey& o) const noexcept {
        return face == o.face && ix == o.ix && iz == o.iz;
    }
};

struct PatchKeyHash {
    std::size_t operator()(const PatchKey& k) const noexcept {
        std::uint64_t h = static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.ix));
        h = (h * 0x9e3779b97f4a7c15ull) ^ static_cast<std::uint32_t>(k.iz);
        h = (h * 0x9e3779b97f4a7c15ull) ^ static_cast<std::uint32_t>(k.face);
        return static_cast<std::size_t>(h ^ (h >> 32));
    }
};

struct FieldPatch {
    b3BodyId bodyId = b3_nullBodyId;
    b3HeightFieldData* heightField = nullptr;
    b3MeshData* mesh = nullptr;
    double min[3] = {0, 0, 0};
    double max[3] = {0, 0, 0};
    std::uint64_t lastUsed = 0;
};

void destroyPatch(FieldPatch& p) {
    if (b3Body_IsValid(p.bodyId)) b3DestroyBody(p.bodyId);
    if (p.heightField) b3DestroyHeightField(p.heightField);
    if (p.mesh) b3DestroyMesh(p.mesh);
    p.bodyId = b3_nullBodyId;
    p.heightField = nullptr;
    p.mesh = nullptr;
}

inline void cubeFaceBasis(int face, double n[3], double u[3], double v[3]) noexcept {
    static constexpr double kN[6][3] = {
        {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}
    };
    static constexpr double kU[6][3] = {
        {0, 0, -1}, {0, 0, 1}, {1, 0, 0}, {1, 0, 0}, {1, 0, 0}, {-1, 0, 0}
    };
    static constexpr double kV[6][3] = {
        {0, 1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {0, 1, 0}, {0, 1, 0}
    };
    for (int k = 0; k < 3; ++k) { n[k] = kN[face][k]; u[k] = kU[face][k]; v[k] = kV[face][k]; }
}

inline void cubeDir(int face, double cu, double cv, double out[3]) noexcept {
    double n[3], u[3], v[3];
    cubeFaceBasis(face, n, u, v);
    const double x = n[0] + cu * u[0] + cv * v[0];
    const double y = n[1] + cu * u[1] + cv * v[1];
    const double z = n[2] + cu * u[2] + cv * v[2];
    const double inv = 1.0 / std::sqrt(x * x + y * y + z * z);
    out[0] = x * inv; out[1] = y * inv; out[2] = z * inv;
}

inline int projectCube(const double p[3], double& outU, double& outV) noexcept {
    const double ax = std::fabs(p[0]), ay = std::fabs(p[1]), az = std::fabs(p[2]);
    int face = 4;
    double denom = 1.0;
    if (ax >= ay && ax >= az) {
        face = p[0] >= 0.0 ? 0 : 1; denom = std::max(1e-12, ax);
    } else if (ay >= ax && ay >= az) {
        face = p[1] >= 0.0 ? 2 : 3; denom = std::max(1e-12, ay);
    } else {
        face = p[2] >= 0.0 ? 4 : 5; denom = std::max(1e-12, az);
    }
    double n[3], u[3], v[3];
    cubeFaceBasis(face, n, u, v);
    outU = (p[0] * u[0] + p[1] * u[1] + p[2] * u[2]) / denom;
    outV = (p[0] * v[0] + p[1] * v[1] + p[2] * v[2]) / denom;
    return face;
}

inline bool sphereTangentBasis(const double up[3], double east[3], double north[3]) noexcept {
    const double ax = std::fabs(up[1]) < 0.99 ? 0.0 : 1.0;
    const double ay = std::fabs(up[1]) < 0.99 ? 1.0 : 0.0;
    double ex = ay * up[2];
    double ey = -ax * up[2];
    double ez = ax * up[1] - ay * up[0];
    const double el = std::sqrt(ex * ex + ey * ey + ez * ez);
    if (!(el > 1e-12)) return false;
    ex /= el; ey /= el; ez /= el;
    east[0] = ex; east[1] = ey; east[2] = ez;
    north[0] = up[1] * ez - up[2] * ey;
    north[1] = up[2] * ex - up[0] * ez;
    north[2] = up[0] * ey - up[1] * ex;
    return true;
}

inline void normalize3(const double in[3], double out[3]) noexcept {
    const double l = std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
    if (l > 1e-12) {
        out[0] = in[0] / l; out[1] = in[1] / l; out[2] = in[2] / l;
    } else {
        out[0] = 0.0; out[1] = 1.0; out[2] = 0.0;
    }
}

inline bool aabbOverlap3(const double aMin[3], const double aMax[3],
                         const double bMin[3], const double bMax[3]) noexcept {
    return aMin[0] <= bMax[0] && aMax[0] >= bMin[0] &&
           aMin[1] <= bMax[1] && aMax[1] >= bMin[1] &&
           aMin[2] <= bMax[2] && aMax[2] >= bMin[2];
}

}  // namespace

struct FieldState {
    std::uint32_t bodySlot = kWorld;
    FieldDesc desc;
    std::shared_ptr<const FieldSampler> sampler;
    std::unordered_map<PatchKey, FieldPatch, PatchKeyHash> patches;

    ~FieldState() { clearPatches(); }

    void clearPatches() {
        for (auto& [k, p] : patches) destroyPatch(p);
        patches.clear();
    }

    void evictIfFull() {
        const std::size_t limit = static_cast<std::size_t>(std::max(8, desc.maxPatches));
        while (patches.size() > limit) {
            auto oldest = patches.begin();
            for (auto it = patches.begin(); it != patches.end(); ++it) {
                if (it->second.lastUsed < oldest->second.lastUsed) oldest = it;
            }
            destroyPatch(oldest->second);
            patches.erase(oldest);
        }
    }
};

namespace {

void buildPlanePatch(b3WorldId worldId, const b3ShapeDef& sd, FieldState& f,
                     std::int32_t ix, std::int32_t iz, std::uint64_t tick) {
    const PatchKey key{0, ix, iz};
    auto it = f.patches.find(key);
    if (it != f.patches.end()) { it->second.lastUsed = tick; return; }

    const int cells = std::max(2, f.desc.patchCells);
    const int n = cells + 1;
    const double cell = static_cast<double>(f.desc.cell);
    const double span = static_cast<double>(cells) * cell;
    const double x0 = static_cast<double>(ix) * span;
    const double z0 = static_cast<double>(iz) * span;

    const std::size_t total = static_cast<std::size_t>(n) * static_cast<std::size_t>(n);
    std::vector<double> coords(total * 2), heightsD(total);
    for (int j = 0; j < n; ++j) {
        const double z = z0 + static_cast<double>(j) * cell;
        for (int i = 0; i < n; ++i) {
            const std::size_t k = static_cast<std::size_t>(j * n + i);
            coords[2 * k] = x0 + static_cast<double>(i) * cell;
            coords[2 * k + 1] = z;
        }
    }
    f.sampler->evalBatch2(coords.data(), total, heightsD.data());

    std::vector<float> heightsF(total);
    float minH = std::numeric_limits<float>::max();
    float maxH = std::numeric_limits<float>::lowest();
    for (std::size_t k = 0; k < total; ++k) {
        const float h = std::isfinite(heightsD[k]) ? static_cast<float>(heightsD[k]) : 0.0f;
        heightsF[k] = h;
        if (h < minH) minH = h;
        if (h > maxH) maxH = h;
    }
    if (maxH <= minH + 0.05f) { minH -= 0.5f; maxH += 0.5f; }

    b3HeightFieldDef hfd = {};
    hfd.heights = heightsF.data();
    hfd.scale = b3Vec3{f.desc.cell, 1.0f, f.desc.cell};
    hfd.countX = n;
    hfd.countZ = n;
    hfd.globalMinimumHeight = minH - 0.5f;
    hfd.globalMaximumHeight = maxH + 0.5f;
    hfd.clockwiseWinding = false;
    b3HeightFieldData* hf = b3CreateHeightField(&hfd);
    if (!hf) return;

    b3BodyDef bd = b3DefaultBodyDef();
    bd.type = b3_staticBody;
    bd.position = b3Pos{x0, 0.0, z0};
    bd.userData = tag(f.bodySlot);
    b3BodyId bid = b3CreateBody(worldId, &bd);
    b3CreateHeightFieldShape(bid, &sd, hf);

    FieldPatch patch;
    patch.bodyId = bid;
    patch.heightField = hf;
    patch.min[0] = x0; patch.min[1] = minH; patch.min[2] = z0;
    patch.max[0] = x0 + span; patch.max[1] = maxH; patch.max[2] = z0 + span;
    patch.lastUsed = tick;
    f.patches.emplace(key, patch);
    f.evictIfFull();
}

void buildSpherePatch(b3WorldId worldId, const b3ShapeDef& sd, FieldState& f,
                      int face, std::int32_t ix, std::int32_t iz,
                      int patchesPerAxis, std::uint64_t tick) {
    const PatchKey key{face, ix, iz};
    auto it = f.patches.find(key);
    if (it != f.patches.end()) { it->second.lastUsed = tick; return; }

    const int cells = std::max(2, f.desc.patchCells);
    const int n = cells + 1;
    const double patchU = 2.0 / static_cast<double>(patchesPerAxis);
    const double u0 = -1.0 + static_cast<double>(ix) * patchU;
    const double v0 = -1.0 + static_cast<double>(iz) * patchU;
    const double du = patchU / static_cast<double>(cells);
    const double R = f.desc.radius;

    double midDir[3];
    cubeDir(face, u0 + 0.5 * patchU, v0 + 0.5 * patchU, midDir);
    const double ox = midDir[0] * R, oy = midDir[1] * R, oz = midDir[2] * R;

    const std::size_t total = static_cast<std::size_t>(n) * static_cast<std::size_t>(n);
    std::vector<double> dirs(total * 3), elev(total);
    for (int j = 0; j < n; ++j) {
        const double cv = v0 + static_cast<double>(j) * du;
        for (int i = 0; i < n; ++i) {
            const double cu = u0 + static_cast<double>(i) * du;
            cubeDir(face, cu, cv, &dirs[3 * static_cast<std::size_t>(j * n + i)]);
        }
    }
    f.sampler->evalBatch3(dirs.data(), total, elev.data());

    std::vector<b3Vec3> verts(total);
    double mn[3] = {1e30, 1e30, 1e30}, mx[3] = {-1e30, -1e30, -1e30};
    for (std::size_t k = 0; k < total; ++k) {
        const double h = std::isfinite(elev[k]) ? elev[k] : 0.0;
        const double rad = R + h;
        const double wx = dirs[3 * k] * rad;
        const double wy = dirs[3 * k + 1] * rad;
        const double wz = dirs[3 * k + 2] * rad;
        mn[0] = std::min(mn[0], wx); mx[0] = std::max(mx[0], wx);
        mn[1] = std::min(mn[1], wy); mx[1] = std::max(mx[1], wy);
        mn[2] = std::min(mn[2], wz); mx[2] = std::max(mx[2], wz);
        verts[k] = b3Vec3{static_cast<float>(wx - ox), static_cast<float>(wy - oy), static_cast<float>(wz - oz)};
    }
    std::vector<std::int32_t> indices;
    indices.reserve(static_cast<std::size_t>(cells * cells * 6));
    for (int j = 0; j < cells; ++j) {
        for (int i = 0; i < cells; ++i) {
            const std::int32_t v00 = j * n + i;
            const std::int32_t v10 = v00 + 1;
            const std::int32_t v01 = v00 + n;
            const std::int32_t v11 = v01 + 1;
            indices.push_back(v00); indices.push_back(v10); indices.push_back(v11);
            indices.push_back(v00); indices.push_back(v11); indices.push_back(v01);
        }
    }
    b3MeshDef md = {};
    md.vertices = verts.data();
    md.indices = indices.data();
    md.vertexCount = static_cast<int>(total);
    md.triangleCount = cells * cells * 2;
    md.identifyEdges = true;
    b3MeshData* mesh = b3CreateMesh(&md, nullptr, 0);
    if (!mesh) return;

    b3BodyDef bd = b3DefaultBodyDef();
    bd.type = b3_staticBody;
    bd.position = b3Pos{ox, oy, oz};
    bd.userData = tag(f.bodySlot);
    b3BodyId bid = b3CreateBody(worldId, &bd);
    b3CreateMeshShape(bid, &sd, mesh, b3Vec3{1.0f, 1.0f, 1.0f});

    FieldPatch patch;
    patch.bodyId = bid;
    patch.mesh = mesh;
    for (int k = 0; k < 3; ++k) { patch.min[k] = mn[k]; patch.max[k] = mx[k]; }
    patch.lastUsed = tick;
    f.patches.emplace(key, patch);
    f.evictIfFull();
}

void raycastOneField(const FieldState& f, const double o[3], const double d[3], RayHitD& best) {
    if (!f.sampler) return;
    const double cell = static_cast<double>(std::max(0.25f, f.desc.cell));
    if (f.desc.domain == FieldDomain::Plane) {
        const double loY = static_cast<double>(f.desc.minHeight) - 2.0;
        const double hiY = static_cast<double>(f.desc.maxHeight) + 2.0;
        double t0 = 0.0, t1 = best.distance;
        if (std::fabs(d[1]) > 1e-9) {
            double a = (loY - o[1]) / d[1];
            double b = (hiY - o[1]) / d[1];
            if (a > b) std::swap(a, b);
            t0 = std::max(t0, a);
            t1 = std::min(t1, b);
            if (t0 >= t1) return;
        } else if (o[1] < loY || o[1] > hiY) {
            return;
        }
        double tPrev = t0;
        double gPrev = (o[1] + d[1] * t0) - f.sampler->eval2(o[0] + d[0] * t0, o[2] + d[2] * t0);
        if (gPrev <= 0.0) return;

        double t = t0;
        const double maxStep = std::max(cell * 4.0, 24.0);
        const double minStep = std::max(0.25, 0.35 * cell);
        for (int iter = 0; iter < 4096 && t < t1; ++iter) {
            const double step = std::clamp(0.45 * std::fabs(gPrev), minStep, maxStep);
            const double tNext = std::min(t1, t + step);
            const double g = (o[1] + d[1] * tNext) - f.sampler->eval2(o[0] + d[0] * tNext, o[2] + d[2] * tNext);
            if (g <= 0.0) {
                double a = tPrev, b = tNext;
                for (int r = 0; r < 10; ++r) {
                    const double m = 0.5 * (a + b);
                    if ((o[1] + d[1] * m) - f.sampler->eval2(o[0] + d[0] * m, o[2] + d[2] * m) > 0.0) a = m;
                    else b = m;
                }
                const double th = 0.5 * (a + b);
                if (th < best.distance) {
                    const double hx = o[0] + d[0] * th;
                    const double hz = o[2] + d[2] * th;
                    const double hy = f.sampler->eval2(hx, hz);
                    const double eps = std::max(0.25, 0.5 * cell);
                    const double gx = f.sampler->eval2(hx + eps, hz) - f.sampler->eval2(hx - eps, hz);
                    const double gz = f.sampler->eval2(hx, hz + eps) - f.sampler->eval2(hx, hz - eps);
                    double n[3] = {-gx, 2.0 * eps, -gz};
                    normalize3(n, n);
                    best.hit = true;
                    best.body = f.bodySlot;
                    best.instance = -1;
                    best.distance = th;
                    best.point[0] = hx; best.point[1] = hy; best.point[2] = hz;
                    best.normal[0] = static_cast<float>(n[0]);
                    best.normal[1] = static_cast<float>(n[1]);
                    best.normal[2] = static_cast<float>(n[2]);
                }
                return;
            }
            tPrev = tNext; gPrev = g; t = tNext;
        }
        return;
    }

    const double R = f.desc.radius;
    const double outerR = R + static_cast<double>(f.desc.maxHeight) + 4.0;
    const double bDot = o[0] * d[0] + o[1] * d[1] + o[2] * d[2];
    const double cVal = o[0] * o[0] + o[1] * o[1] + o[2] * o[2] - outerR * outerR;
    double t0 = 0.0, t1 = best.distance;
    if (cVal > 0.0) {
        if (bDot > 0.0) return;
        const double disc = bDot * bDot - cVal;
        if (disc < 0.0) return;
        const double sq = std::sqrt(disc);
        t0 = std::max(0.0, -bDot - sq);
        t1 = std::min(t1, -bDot + sq);
        if (t0 >= t1) return;
    }
    auto evalSigned = [&](double t) -> double {
        const double px = o[0] + d[0] * t, py = o[1] + d[1] * t, pz = o[2] + d[2] * t;
        const double r = std::sqrt(px * px + py * py + pz * pz);
        const double inv = r > 1e-12 ? 1.0 / r : 1.0;
        return r - (R + f.sampler->eval3(px * inv, py * inv, pz * inv));
    };
    double gPrev = evalSigned(t0);
    if (gPrev <= 0.0) return;
    double tPrev = t0, t = t0;
    const double maxStep = std::max(cell * 6.0, 32.0);
    const double minStep = std::max(0.25, 0.35 * cell);
    for (int iter = 0; iter < 4096 && t < t1; ++iter) {
        const double step = std::clamp(0.45 * std::fabs(gPrev), minStep, maxStep);
        const double tNext = std::min(t1, t + step);
        const double g = evalSigned(tNext);
        if (g <= 0.0) {
            double a = tPrev, b = tNext;
            for (int r = 0; r < 10; ++r) {
                const double m = 0.5 * (a + b);
                if (evalSigned(m) > 0.0) a = m; else b = m;
            }
            const double th = 0.5 * (a + b);
            if (th < best.distance) {
                const double hp[3] = {o[0] + d[0] * th, o[1] + d[1] * th, o[2] + d[2] * th};
                double up[3], east[3], north[3];
                normalize3(hp, up);
                const double rad = R + f.sampler->eval3(up[0], up[1], up[2]);
                double n[3] = {up[0], up[1], up[2]};
                if (sphereTangentBasis(up, east, north) && R > 1.0) {
                    const double eps = std::max(0.25, 0.5 * cell);
                    const double ang = eps / R;
                    double de[3], dw[3], dn[3], ds[3];
                    for (int k = 0; k < 3; ++k) {
                        de[k] = up[k] + east[k] * ang; dw[k] = up[k] - east[k] * ang;
                        dn[k] = up[k] + north[k] * ang; ds[k] = up[k] - north[k] * ang;
                    }
                    normalize3(de, de); normalize3(dw, dw);
                    normalize3(dn, dn); normalize3(ds, ds);
                    const double gx = (f.sampler->eval3(de[0], de[1], de[2]) - f.sampler->eval3(dw[0], dw[1], dw[2])) / (2.0 * eps);
                    const double gy = (f.sampler->eval3(dn[0], dn[1], dn[2]) - f.sampler->eval3(ds[0], ds[1], ds[2])) / (2.0 * eps);
                    for (int k = 0; k < 3; ++k) n[k] = up[k] - east[k] * gx - north[k] * gy;
                    normalize3(n, n);
                }
                best.hit = true;
                best.body = f.bodySlot;
                best.instance = -1;
                best.distance = th;
                best.point[0] = up[0] * rad; best.point[1] = up[1] * rad; best.point[2] = up[2] * rad;
                best.normal[0] = static_cast<float>(n[0]);
                best.normal[1] = static_cast<float>(n[1]);
                best.normal[2] = static_cast<float>(n[2]);
            }
            return;
        }
        tPrev = tNext; gPrev = g; t = tNext;
    }
}

}  // namespace

void World::Impl::destroyFields() {
    for (auto& f : fields) if (f) f->clearPatches();
    fields.clear();
}

void World::Impl::removeFieldForBody(std::uint32_t body) {
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (fields[i] && fields[i]->bodySlot == body) {
            fields[i]->clearPatches();
            fields.erase(fields.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

void World::Impl::ensureFieldsForAABB(const double min[3], const double max[3],
                                      std::uint32_t mask, std::uint64_t tick) const {
    auto& self = const_cast<World::Impl&>(*this);
    for (auto& fp : self.fields) {
        if (!fp || !fp->sampler || !(fp->desc.body.layers & mask)) continue;
        FieldState& f = *fp;
        BodyDesc sdDesc = f.desc.body;
        sdDesc.mass = 0.0f;
        sdDesc.events = false;
        const b3ShapeDef sd = self.shape(sdDesc, 0.0f);

        if (f.desc.domain == FieldDomain::Plane) {
            if (min[1] > static_cast<double>(f.desc.maxHeight) + 2.0 ||
                max[1] < static_cast<double>(f.desc.minHeight) - 2.0) continue;
            const double span = static_cast<double>(std::max(2, f.desc.patchCells)) * static_cast<double>(f.desc.cell);
            const std::int32_t ix0 = static_cast<std::int32_t>(std::floor(min[0] / span));
            const std::int32_t ix1 = static_cast<std::int32_t>(std::floor(max[0] / span));
            const std::int32_t iz0 = static_cast<std::int32_t>(std::floor(min[2] / span));
            const std::int32_t iz1 = static_cast<std::int32_t>(std::floor(max[2] / span));
            int created = 0;
            for (std::int32_t iz = iz0; iz <= iz1 && created < 16; ++iz) {
                for (std::int32_t ix = ix0; ix <= ix1 && created < 16; ++ix) {
                    buildPlanePatch(self.world, sd, f, ix, iz, tick);
                    ++created;
                }
            }
            continue;
        }

        const double R = f.desc.radius;
        if (!(R > 1.0)) continue;
        const double cx = 0.5 * (min[0] + max[0]), cy = 0.5 * (min[1] + max[1]), cz = 0.5 * (min[2] + max[2]);
        const double dist = std::sqrt(cx * cx + cy * cy + cz * cz);
        const double halfDiag = 0.5 * std::sqrt(
            (max[0] - min[0]) * (max[0] - min[0]) +
            (max[1] - min[1]) * (max[1] - min[1]) +
            (max[2] - min[2]) * (max[2] - min[2]));
        if (dist - halfDiag > R + static_cast<double>(f.desc.maxHeight) + 4.0 ||
            dist + halfDiag < R + static_cast<double>(f.desc.minHeight) - 4.0) continue;

        const double spanM = static_cast<double>(std::max(2, f.desc.patchCells)) * static_cast<double>(f.desc.cell);
        const int patchesPerAxis = std::max(1, static_cast<int>(std::llround(2.0 * R / spanM)));
        const double patchU = 2.0 / static_cast<double>(patchesPerAxis);
        bool faceSeen[6] = {};
        double uMin[6] = {2, 2, 2, 2, 2, 2}, uMax[6] = {-2, -2, -2, -2, -2, -2};
        double vMin[6] = {2, 2, 2, 2, 2, 2}, vMax[6] = {-2, -2, -2, -2, -2, -2};
        for (int c = 0; c < 8; ++c) {
            const double pt[3] = {(c & 1) ? max[0] : min[0], (c & 2) ? max[1] : min[1], (c & 4) ? max[2] : min[2]};
            double cu = 0.0, cv = 0.0;
            const int face = projectCube(pt, cu, cv);
            faceSeen[face] = true;
            uMin[face] = std::min(uMin[face], cu); uMax[face] = std::max(uMax[face], cu);
            vMin[face] = std::min(vMin[face], cv); vMax[face] = std::max(vMax[face], cv);
        }
        int created = 0;
        for (int face = 0; face < 6 && created < 16; ++face) {
            if (!faceSeen[face]) continue;
            const std::int32_t ix0 = std::clamp(static_cast<std::int32_t>(std::floor((uMin[face] + 1.0) / patchU)), 0, patchesPerAxis - 1);
            const std::int32_t ix1 = std::clamp(static_cast<std::int32_t>(std::floor((uMax[face] + 1.0) / patchU)), 0, patchesPerAxis - 1);
            const std::int32_t iz0 = std::clamp(static_cast<std::int32_t>(std::floor((vMin[face] + 1.0) / patchU)), 0, patchesPerAxis - 1);
            const std::int32_t iz1 = std::clamp(static_cast<std::int32_t>(std::floor((vMax[face] + 1.0) / patchU)), 0, patchesPerAxis - 1);
            for (std::int32_t iz = iz0; iz <= iz1 && created < 16; ++iz) {
                for (std::int32_t ix = ix0; ix <= ix1 && created < 16; ++ix) {
                    buildSpherePatch(self.world, sd, f, face, ix, iz, patchesPerAxis, tick);
                    ++created;
                }
            }
        }
    }
}

void World::Impl::raycastFields(const double origin[3], const double dirUnit[3],
                                std::uint32_t mask, RayHitD& best) const {
    for (const auto& f : fields) {
        if (f && (f->desc.body.layers & mask)) raycastOneField(*f, origin, dirUnit, best);
    }
}

std::uint32_t World::addField(const FieldDesc& d, std::shared_ptr<const FieldSampler> sampler) {
    if (!sampler || !(d.cell > 0.0f)) return kWorld;
    if (d.domain == FieldDomain::Sphere && !(d.radius > 1.0)) return kWorld;
    auto state = std::make_shared<FieldState>();
    state->desc = d;
    state->desc.patchCells = std::clamp(d.patchCells, 4, 64);
    state->desc.maxPatches = std::clamp(d.maxPatches, 8, 1024);
    state->sampler = std::move(sampler);
    const std::uint32_t slot = impl_->allocVirtualStaticSlot(
        d.body, static_cast<float>(state->desc.patchCells) * state->desc.cell);
    state->bodySlot = slot;
    impl_->fields.push_back(std::move(state));
    return slot;
}

void World::updateField(std::uint32_t body, std::shared_ptr<const FieldSampler> sampler,
                        const double* invalidateCenter, double invalidateRadius) {
    FieldState* f = nullptr;
    for (const auto& fp : impl_->fields) {
        if (fp && fp->bodySlot == body) { f = fp.get(); break; }
    }
    if (!f) return;
    if (sampler) f->sampler = std::move(sampler);
    if (!invalidateCenter || !(invalidateRadius > 0.0)) {
        f->clearPatches();
        for (const BodyRec& r : impl_->bodies) {
            if (r.alive && !r.fixed && b3Body_IsValid(r.id)) b3Body_SetAwake(r.id, true);
        }
        return;
    }
    const double mn[3] = {invalidateCenter[0] - invalidateRadius,
                          invalidateCenter[1] - invalidateRadius,
                          invalidateCenter[2] - invalidateRadius};
    const double mx[3] = {invalidateCenter[0] + invalidateRadius,
                          invalidateCenter[1] + invalidateRadius,
                          invalidateCenter[2] + invalidateRadius};
    for (auto it = f->patches.begin(); it != f->patches.end();) {
        const FieldPatch& p = it->second;
        const bool hit = (f->desc.domain == FieldDomain::Plane)
            ? (p.min[0] <= mx[0] && p.max[0] >= mn[0] && p.min[2] <= mx[2] && p.max[2] >= mn[2])
            : aabbOverlap3(p.min, p.max, mn, mx);
        if (hit) { destroyPatch(it->second); it = f->patches.erase(it); }
        else ++it;
    }
    const double r2 = invalidateRadius * invalidateRadius;
    for (const BodyRec& r : impl_->bodies) {
        if (!r.alive || r.fixed || !b3Body_IsValid(r.id)) continue;
        const b3Pos p = b3Body_GetTransform(r.id).p;
        const double dx = p.x - invalidateCenter[0];
        const double dz = p.z - invalidateCenter[2];
        const double dy = (f->desc.domain == FieldDomain::Plane) ? 0.0 : (p.y - invalidateCenter[1]);
        if (dx * dx + dy * dy + dz * dz <= r2) b3Body_SetAwake(r.id, true);
    }
}

double World::sampleField(std::uint32_t body, const double coords[3]) const {
    const FieldState* f = nullptr;
    for (const auto& fp : impl_->fields) {
        if (fp && fp->bodySlot == body) { f = fp.get(); break; }
    }
    if (!f || !f->sampler) return 0.0;
    if (f->desc.domain == FieldDomain::Plane) return f->sampler->eval2(coords[0], coords[2]);
    double dir[3];
    normalize3(coords, dir);
    return f->sampler->eval3(dir[0], dir[1], dir[2]);
}

void World::sampleFieldNormal(std::uint32_t body, const double coords[3], double step, float outNormal[3]) const {
    outNormal[0] = 0.0f; outNormal[1] = 1.0f; outNormal[2] = 0.0f;
    const FieldState* f = nullptr;
    for (const auto& fp : impl_->fields) {
        if (fp && fp->bodySlot == body) { f = fp.get(); break; }
    }
    if (!f || !f->sampler) return;
    const double eps = step > 1e-4 ? step : 0.5;
    if (f->desc.domain == FieldDomain::Plane) {
        const double gx = f->sampler->eval2(coords[0] + eps, coords[2]) - f->sampler->eval2(coords[0] - eps, coords[2]);
        const double gz = f->sampler->eval2(coords[0], coords[2] + eps) - f->sampler->eval2(coords[0], coords[2] - eps);
        double n[3] = {-gx, 2.0 * eps, -gz};
        normalize3(n, n);
        outNormal[0] = static_cast<float>(n[0]); outNormal[1] = static_cast<float>(n[1]); outNormal[2] = static_cast<float>(n[2]);
        return;
    }
    double up[3], east[3], north[3];
    normalize3(coords, up);
    if (!sphereTangentBasis(up, east, north) || !(f->desc.radius > 1.0)) {
        outNormal[0] = static_cast<float>(up[0]); outNormal[1] = static_cast<float>(up[1]); outNormal[2] = static_cast<float>(up[2]);
        return;
    }
    const double ang = eps / f->desc.radius;
    double de[3], dw[3], dn[3], ds[3];
    for (int k = 0; k < 3; ++k) {
        de[k] = up[k] + east[k] * ang; dw[k] = up[k] - east[k] * ang;
        dn[k] = up[k] + north[k] * ang; ds[k] = up[k] - north[k] * ang;
    }
    normalize3(de, de); normalize3(dw, dw); normalize3(dn, dn); normalize3(ds, ds);
    const double gx = (f->sampler->eval3(de[0], de[1], de[2]) - f->sampler->eval3(dw[0], dw[1], dw[2])) / (2.0 * eps);
    const double gy = (f->sampler->eval3(dn[0], dn[1], dn[2]) - f->sampler->eval3(ds[0], ds[1], ds[2])) / (2.0 * eps);
    double n[3] = {up[0] - east[0] * gx - north[0] * gy,
                   up[1] - east[1] * gx - north[1] * gy,
                   up[2] - east[2] * gx - north[2] * gy};
    normalize3(n, n);
    outNormal[0] = static_cast<float>(n[0]); outNormal[1] = static_cast<float>(n[1]); outNormal[2] = static_cast<float>(n[2]);
}

void World::sampleFieldBatch(std::uint32_t body, const double* coords, std::size_t count, double* out) const {
    if (!coords || !out || count == 0) return;
    const FieldState* f = nullptr;
    for (const auto& fp : impl_->fields) {
        if (fp && fp->bodySlot == body) { f = fp.get(); break; }
    }
    if (!f || !f->sampler) { std::fill(out, out + count, 0.0); return; }
    if (f->desc.domain == FieldDomain::Plane) {
        f->sampler->evalBatch2(coords, count, out);
        return;
    }
    std::vector<double> dirs(count * 3);
    for (std::size_t i = 0; i < count; ++i) normalize3(coords + 3 * i, dirs.data() + 3 * i);
    f->sampler->evalBatch3(dirs.data(), count, out);
}

}  // namespace bro::dynamics
