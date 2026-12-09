// A plane or sphere kernel field's collision surface, queried: the flat
// triangles its patches are made of, read from the built patch where there is
// one, else from the cell's corner samples (the same values).

#include "world_field_geom.h"
#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::dynamics {

using namespace world_detail;

namespace {

const FieldState* fieldOf(const std::vector<std::shared_ptr<FieldState>>& fields, std::uint32_t body) {
    for (const auto& fp : fields) {
        if (fp && fp->bodySlot == body) return fp.get();
    }
    return nullptr;
}

std::int32_t floorDiv(std::int64_t a, std::int32_t b) noexcept {
    std::int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return static_cast<std::int32_t>(q);
}

// The built patch's heights at `key`, or null.
const std::vector<double>* patchHeights(const FieldState& f, PatchKey key, std::size_t want) {
    const auto it = f.patches.find(key);
    if (it == f.patches.end() || it->second.heights.size() != want) return nullptr;
    return &it->second.heights;
}

void setNormal(const double n[3], float out[3]) noexcept {
    out[0] = static_cast<float>(n[0]); out[1] = static_cast<float>(n[1]); out[2] = static_cast<float>(n[2]);
}

// A plane field at (x, z): the heightfield cell's triangle there (Box3D's
// split: the diagonal from (i+1, j) to (i, j+1)).
double planeContact(const FieldState& f, double x, double z, double n[3]) {
    const int cells = fieldPatchCells(f);
    const int nv = cells + 1;
    const double c = static_cast<double>(f.desc.cell);
    const double span = static_cast<double>(cells) * c;
    const double gxF = std::floor(x / c), gzF = std::floor(z / c);
    const auto gx = static_cast<std::int64_t>(gxF), gz = static_cast<std::int64_t>(gzF);
    const std::int32_t ix = floorDiv(gx, cells), iz = floorDiv(gz, cells);
    const int i = static_cast<int>(gx - static_cast<std::int64_t>(ix) * cells);
    const int j = static_cast<int>(gz - static_cast<std::int64_t>(iz) * cells);
    const double fx = std::clamp(x / c - gxF, 0.0, 1.0), fz = std::clamp(z / c - gzF, 0.0, 1.0);

    const std::vector<double>* hs = patchHeights(f, PatchKey{0, ix, iz}, static_cast<std::size_t>(nv) * nv);
    const double x0 = static_cast<double>(ix) * span, z0 = static_cast<double>(iz) * span;
    const auto h = [&](int di, int dj) {
        if (hs) return (*hs)[static_cast<std::size_t>((j + dj) * nv + (i + di))];
        const double xc = x0 + static_cast<double>(i + di) * c;
        const double zc = z0 + static_cast<double>(j + dj) * c;
        return planeVertexHeight(f, f.sampler->eval2(xc - f.desc.origin[0], zc - f.desc.origin[2]));
    };
    double out = 0.0, sx = 0.0, sz = 0.0;   // height, and its slopes along x and z
    if (fx + fz <= 1.0) {
        const double h00 = h(0, 0), h10 = h(1, 0), h01 = h(0, 1);
        sx = h10 - h00; sz = h01 - h00;
        out = h00 + fx * sx + fz * sz;
    } else {
        const double h11 = h(1, 1), h01 = h(0, 1), h10 = h(1, 0);
        sx = h11 - h01; sz = h11 - h10;
        out = h11 - (1.0 - fx) * sx - (1.0 - fz) * sz;
    }
    const double raw[3] = {-sx, c, -sz};
    normalize3(raw, n);
    return out;
}

// A sphere field along `coords`' direction: the patch mesh's triangle there
// (each cell split from (i, j) to (i+1, j+1)), met by the ray from the centre.
double sphereContact(const FieldState& f, const double coords[3], double n[3]) {
    double dir[3];
    normalize3(coords, dir);
    double u = 0.0, v = 0.0;
    const int face = projectCube(dir, u, v);
    const int ppa = spherePatchesPerAxis(f);
    const int cells = fieldPatchCells(f);
    const int nv = cells + 1;
    const std::int64_t across = static_cast<std::int64_t>(ppa) * cells;
    const double du = (2.0 / static_cast<double>(ppa)) / static_cast<double>(cells);
    const auto cellOf = [&](double w) {
        return std::clamp(static_cast<std::int64_t>(std::floor((w + 1.0) / du)), std::int64_t{0}, across - 1);
    };
    const std::int64_t gu = cellOf(u), gv = cellOf(v);
    const auto ix = static_cast<std::int32_t>(gu / cells), iz = static_cast<std::int32_t>(gv / cells);
    const int i = static_cast<int>(gu % cells), j = static_cast<int>(gv % cells);

    double cu0 = 0.0, cv0 = 0.0;
    spherePatchVertexUV(ppa, cells, ix, iz, i, j, cu0, cv0);
    const double fu = std::clamp((u - cu0) / du, 0.0, 1.0), fv = std::clamp((v - cv0) / du, 0.0, 1.0);

    const std::vector<double>* hs = patchHeights(f, PatchKey{face, ix, iz}, static_cast<std::size_t>(nv) * nv);
    const double R = f.desc.radius;
    const auto point = [&](int di, int dj, double p[3]) {
        double cu = 0.0, cv = 0.0, d[3];
        spherePatchVertexUV(ppa, cells, ix, iz, i + di, j + dj, cu, cv);
        cubeDir(face, cu, cv, d);
        double e = 0.0;
        if (hs) {
            e = (*hs)[static_cast<std::size_t>((j + dj) * nv + (i + di))];
        } else {
            e = f.sampler->eval3(d[0], d[1], d[2]);
            if (!std::isfinite(e)) e = 0.0;
        }
        for (int k = 0; k < 3; ++k) p[k] = d[k] * (R + e);
    };
    double p0[3], p1[3], p2[3];
    point(0, 0, p0);
    if (fu >= fv) { point(1, 0, p1); point(1, 1, p2); }
    else { point(1, 1, p1); point(0, 1, p2); }
    const double a[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
    const double b[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
    double raw[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    if (raw[0] * dir[0] + raw[1] * dir[1] + raw[2] * dir[2] < 0.0) {
        raw[0] = -raw[0]; raw[1] = -raw[1]; raw[2] = -raw[2];
    }
    normalize3(raw, n);
    const double along = n[0] * dir[0] + n[1] * dir[1] + n[2] * dir[2];
    if (!(along > 1e-9)) {
        n[0] = dir[0]; n[1] = dir[1]; n[2] = dir[2];
        return std::sqrt(p0[0] * p0[0] + p0[1] * p0[1] + p0[2] * p0[2]) - R;
    }
    return (n[0] * p0[0] + n[1] * p0[1] + n[2] * p0[2]) / along - R;
}

}  // namespace

double World::sampleFieldContact(std::uint32_t body, const double coords[3], float outNormal[3]) const {
    outNormal[0] = 0.0f; outNormal[1] = 1.0f; outNormal[2] = 0.0f;
    const FieldState* f = fieldOf(impl_->fields, body);
    if (!f || !f->sampler) return 0.0;
    double n[3] = {0.0, 1.0, 0.0};
    double h = 0.0;
    if (f->desc.domain == FieldDomain::Plane) {
        h = planeContact(*f, coords[0], coords[2], n);
    } else if (f->desc.domain == FieldDomain::Sphere && f->desc.radius > 1.0) {
        h = sphereContact(*f, coords, n);
    } else {
        sampleFieldNormal(body, coords, 0.5, outNormal);
        return sampleField(body, coords);
    }
    setNormal(n, outNormal);
    return h;
}

void World::sampleFieldContactBatch(std::uint32_t body, const double* coords, std::size_t count, double* out,
                                    float* outNormals) const {
    if (!coords || !out || count == 0) return;
    const FieldState* f = fieldOf(impl_->fields, body);
    const bool plane = f && f->desc.domain == FieldDomain::Plane;
    const std::size_t dims = plane ? 2 : 3;
    float scratch[3];
    for (std::size_t k = 0; k < count; ++k) {
        const double* p = coords + dims * k;
        const double at[3] = {p[0], plane ? 0.0 : p[1], plane ? p[1] : p[2]};
        out[k] = sampleFieldContact(body, at, outNormals ? outNormals + 3 * k : scratch);
    }
}

}  // namespace bro::dynamics
