#pragma once
// The grids a kernel field's patches lie on: a plane's world-aligned square
// cells, a sphere's cube-sphere cells (face, u, v in [-1, 1]). Patch building
// (world_fields.cpp) and the collision-surface queries
// (world_field_surface.cpp) share them, so both see the same vertices.

#include "world_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace bro::dynamics::world_detail {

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

inline void normalize3(const double in[3], double out[3]) noexcept {
    const double l = std::sqrt(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
    if (l > 1e-12) {
        out[0] = in[0] / l; out[1] = in[1] / l; out[2] = in[2] / l;
    } else {
        out[0] = 0.0; out[1] = 1.0; out[2] = 0.0;
    }
}

// Cells along a patch's side.
inline int fieldPatchCells(const FieldState& f) noexcept { return std::max(2, f.desc.patchCells); }

// A sphere field's patches along a cube face's side.
inline int spherePatchesPerAxis(const FieldState& f) noexcept {
    const double spanM = static_cast<double>(fieldPatchCells(f)) * static_cast<double>(f.desc.cell);
    return std::max(1, static_cast<int>(std::llround(2.0 * f.desc.radius / spanM)));
}

// A sphere patch's vertex (i, j) of patch (ix, iz): its cube coordinates, as
// the patch computes them (the same doubles, so the same samples).
inline void spherePatchVertexUV(int patchesPerAxis, int cells, std::int32_t ix, std::int32_t iz, int i, int j,
                                double& cu, double& cv) noexcept {
    const double patchU = 2.0 / static_cast<double>(patchesPerAxis);
    const double u0 = -1.0 + static_cast<double>(ix) * patchU;
    const double v0 = -1.0 + static_cast<double>(iz) * patchU;
    const double du = patchU / static_cast<double>(cells);
    cu = u0 + static_cast<double>(i) * du;
    cv = v0 + static_cast<double>(j) * du;
}

// A plane patch's vertex height as the patch stores it (the field's origin
// added, a non-finite sample at the origin, rounded to float).
inline double planeVertexHeight(const FieldState& f, double sample) noexcept {
    const double hd = std::isfinite(sample) ? (sample + f.desc.origin[1]) : f.desc.origin[1];
    return static_cast<double>(static_cast<float>(hd));
}

}  // namespace bro::dynamics::world_detail
