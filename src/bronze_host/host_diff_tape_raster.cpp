// Differentiable Triangle Mesh + Cook-Torrance GGX PBR Rasterizer (`DiffTape.rasterizeMesh`).
// Analytic smooth silhouette coverage (SoftRas / nvdiffrast-style edge gradients),
// soft-z depth compositing, perspective camera projection, and full reverse-mode
// gradients wrt vertex positions, vertex PBR attributes, light, and camera parameters.
#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct V3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    V3 operator+(const V3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    V3 operator-(const V3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    V3 operator*(float s) const { return {x * s, y * s, z * s}; }
    V3 operator*(const V3& o) const { return {x * o.x, y * o.y, z * o.z}; }
    V3& operator+=(const V3& o) { x += o.x; y += o.y; z += o.z; return *this; }
};

inline float dot3(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross3(const V3& a, const V3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline V3 normalize3(const V3& v, float& invLen) {
    float l2 = dot3(v, v) + 1e-12f;
    invLen = 1.0f / std::sqrt(l2);
    return v * invLen;
}
inline V3 normalize3_bwd(const V3& n, float invLen, const V3& dn) {
    float nd = dot3(n, dn);
    return (dn - n * nd) * invLen;
}
inline void cross3_bwd(const V3& a, const V3& b, const V3& dc, V3& da, V3& db) {
    // d(a x b) = da x b + a x db => <dc, da x b> = <da, b x dc>, <dc, a x db> = <db, dc x a>
    da += cross3(b, dc);
    db += cross3(dc, a);
}
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

struct CamBasis {
    V3 pos, fwd, right, up;
    float fLen = 1.0f;
    float fwdInv = 1.0f, rightInv = 1.0f, upInv = 1.0f;
    V3 rawFwd, rawRight, rawUp;
    float fovRad = 1.0f;
};

CamBasis buildCam(const std::vector<float>& cam) {
    CamBasis c;
    c.pos = {cam[0], cam[1], cam[2]};
    V3 look = {cam[3], cam[4], cam[5]};
    V3 worldUp = {cam[6], cam[7], cam[8]};
    c.fovRad = clampf(cam[9], 0.1f, 3.0f);
    c.rawFwd = look - c.pos;
    c.fwd = normalize3(c.rawFwd, c.fwdInv);
    c.rawRight = cross3(c.fwd, worldUp);
    c.right = normalize3(c.rawRight, c.rightInv);
    c.rawUp = cross3(c.right, c.fwd);
    c.up = normalize3(c.rawUp, c.upInv);
    c.fLen = 1.0f / std::tan(0.5f * c.fovRad);
    return c;
}

struct ProjVert {
    float sx = 0.0f, sy = 0.0f, depth = 1.0f;
    float cx = 0.0f, cy = 0.0f, cz = 1.0f;
};

ProjVert projectVert(const CamBasis& c, const V3& p, float aspect) {
    V3 d = p - c.pos;
    float cx = dot3(d, c.right);
    float cy = dot3(d, c.up);
    float cz = std::max(dot3(d, c.fwd), 1e-3f);
    ProjVert pv;
    pv.cx = cx; pv.cy = cy; pv.cz = cz;
    pv.sx = (cx * c.fLen / aspect) / cz;
    pv.sy = (cy * c.fLen) / cz;
    pv.depth = cz;
    return pv;
}

// Smooth signed-distance-based triangle coverage in NDC space (SoftRas analytic edge gradients).
struct TriCov {
    float D = 0.0f;
    float b0 = 0.0f, b1 = 0.0f, b2 = 0.0f;
    float dD_dsx0 = 0, dD_dsy0 = 0, dD_dsx1 = 0, dD_dsy1 = 0, dD_dsx2 = 0, dD_dsy2 = 0;
    float db0_dsx0 = 0, db0_dsy0 = 0, db0_dsx1 = 0, db0_dsy1 = 0, db0_dsx2 = 0, db0_dsy2 = 0;
    float db1_dsx0 = 0, db1_dsy0 = 0, db1_dsx1 = 0, db1_dsy1 = 0, db1_dsx2 = 0, db1_dsy2 = 0;
};

// Analytic distance from point (px,py) to segment (ax,ay)-(bx,by) with exact partials.
float segDist2(float px, float py, float ax, float ay, float bx, float by,
               float& d_ax, float& d_ay, float& d_bx, float& d_by) {
    float abx = bx - ax, aby = by - ay;
    float apx = px - ax, apy = py - ay;
    float len2 = abx * abx + aby * aby + 1e-12f;
    float tRaw = (apx * abx + apy * aby) / len2;
    float t = clampf(tRaw, 0.0f, 1.0f);
    float qx = ax + t * abx, qy = ay + t * aby;
    float dx = px - qx, dy = py - qy;
    float d2 = dx * dx + dy * dy;
    // Envelope theorem: at optimal t in (0,1), d(d2)/dt == 0, so only explicit q(a,b) matters!
    // At clamped endpoints t=0 or t=1, dt=0 as well!
    float dqx = -2.0f * dx;
    float dqy = -2.0f * dy;
    d_ax = dqx * (1.0f - t);
    d_ay = dqy * (1.0f - t);
    d_bx = dqx * t;
    d_by = dqy * t;
    return d2;
}

TriCov evalTriCoverage(float px, float py, const ProjVert& v0, const ProjVert& v1, const ProjVert& v2, float sigma) {
    TriCov out;
    // Edge functions: e0 = (v2-v1) x (p-v1), e1 = (v0-v2) x (p-v2), e2 = (v1-v0) x (p-v0)
    float area = (v1.sx - v0.sx) * (v2.sy - v0.sy) - (v2.sx - v0.sx) * (v1.sy - v0.sy);
    float signArea = (area >= 0.0f) ? 1.0f : -1.0f;
    float safeArea = (std::abs(area) < 1e-8f) ? (signArea * 1e-8f) : area;
    float invA = 1.0f / safeArea;

    float e0 = (v1.sx - px) * (v2.sy - py) - (v2.sx - px) * (v1.sy - py);
    float e1 = (v2.sx - px) * (v0.sy - py) - (v0.sx - px) * (v2.sy - py);
    float e2 = (v0.sx - px) * (v1.sy - py) - (v1.sx - px) * (v0.sy - py);

    float b0r = e0 * invA, b1r = e1 * invA, b2r = e2 * invA;
    bool inside = (b0r >= 0.0f && b1r >= 0.0f && b2r >= 0.0f);

    // Clamped barycentrics for shading interpolation.
    float cb0 = clampf(b0r, 0.0f, 1.0f);
    float cb1 = clampf(b1r, 0.0f, 1.0f);
    float cb2 = clampf(b2r, 0.0f, 1.0f);
    float bsum = cb0 + cb1 + cb2 + 1e-12f;
    out.b0 = cb0 / bsum;
    out.b1 = cb1 / bsum;
    out.b2 = cb2 / bsum;

    // Exact barycentric derivatives for BOTH interior AND smooth-halo clamped pixels!
    float dA_x0 = v1.sy - v2.sy, dA_y0 = v2.sx - v1.sx;
    float dA_x1 = v2.sy - v0.sy, dA_y1 = v0.sx - v2.sx;
    float dA_x2 = v0.sy - v1.sy, dA_y2 = v1.sx - v0.sx;
    float de0_x1 = v2.sy - py, de0_y1 = px - v2.sx;
    float de0_x2 = py - v1.sy, de0_y2 = v1.sx - px;
    float de1_x2 = v0.sy - py, de1_y2 = px - v0.sx;
    float de1_x0 = py - v2.sy, de1_y0 = v2.sx - px;

    float r0[6] = {
        -b0r * dA_x0 * invA, -b0r * dA_y0 * invA,
        (de0_x1 - b0r * dA_x1) * invA, (de0_y1 - b0r * dA_y1) * invA,
        (de0_x2 - b0r * dA_x2) * invA, (de0_y2 - b0r * dA_y2) * invA,
    };
    float r1[6] = {
        (de1_x0 - b1r * dA_x0) * invA, (de1_y0 - b1r * dA_y0) * invA,
        -b1r * dA_x1 * invA, -b1r * dA_y1 * invA,
        (de1_x2 - b1r * dA_x2) * invA, (de1_y2 - b1r * dA_y2) * invA,
    };
    float m0 = (b0r > 0.0f && b0r < 1.0f) ? 1.0f : 0.0f;
    float m1 = (b1r > 0.0f && b1r < 1.0f) ? 1.0f : 0.0f;
    float m2 = (b2r > 0.0f && b2r < 1.0f) ? 1.0f : 0.0f;
    float invSum = 1.0f / bsum;
    float d0[6], d1[6];
    for (int j = 0; j < 6; ++j) {
        float c0 = m0 * r0[j];
        float c1 = m1 * r1[j];
        float c2 = m2 * (-(r0[j] + r1[j]));
        float cSum = c0 + c1 + c2;
        d0[j] = (c0 - out.b0 * cSum) * invSum;
        d1[j] = (c1 - out.b1 * cSum) * invSum;
    }
    out.db0_dsx0 = d0[0]; out.db0_dsy0 = d0[1];
    out.db0_dsx1 = d0[2]; out.db0_dsy1 = d0[3];
    out.db0_dsx2 = d0[4]; out.db0_dsy2 = d0[5];
    out.db1_dsx0 = d1[0]; out.db1_dsy0 = d1[1];
    out.db1_dsx1 = d1[2]; out.db1_dsy1 = d1[3];
    out.db1_dsx2 = d1[4]; out.db1_dsy2 = d1[5];

    // Distance^2 to each of the 3 edges -> min edge dist^2 -> sigmoid(sign * d2 / sigma)
    float d0_ax, d0_ay, d0_bx, d0_by;
    float d1_ax, d1_ay, d1_bx, d1_by;
    float d2_ax, d2_ay, d2_bx, d2_by;
    float dist0 = segDist2(px, py, v0.sx, v0.sy, v1.sx, v1.sy, d0_ax, d0_ay, d0_bx, d0_by);
    float dist1 = segDist2(px, py, v1.sx, v1.sy, v2.sx, v2.sy, d1_ax, d1_ay, d1_bx, d1_by);
    float dist2 = segDist2(px, py, v2.sx, v2.sy, v0.sx, v0.sy, d2_ax, d2_ay, d2_bx, d2_by);

    int best = 0;
    float minD2 = dist0;
    if (dist1 < minD2) { minD2 = dist1; best = 1; }
    if (dist2 < minD2) { minD2 = dist2; best = 2; }

    float sgn = inside ? 1.0f : -1.0f;
    float z = clampf(sgn * minD2 / sigma, -30.0f, 30.0f);
    float sig = 1.0f / (1.0f + std::exp(-z));
    out.D = sig;

    float dD_dMinD2 = sig * (1.0f - sig) * (sgn / sigma);
    if (best == 0) {
        out.dD_dsx0 = dD_dMinD2 * d0_ax; out.dD_dsy0 = dD_dMinD2 * d0_ay;
        out.dD_dsx1 = dD_dMinD2 * d0_bx; out.dD_dsy1 = dD_dMinD2 * d0_by;
    } else if (best == 1) {
        out.dD_dsx1 = dD_dMinD2 * d1_ax; out.dD_dsy1 = dD_dMinD2 * d1_ay;
        out.dD_dsx2 = dD_dMinD2 * d1_bx; out.dD_dsy2 = dD_dMinD2 * d1_by;
    } else {
        out.dD_dsx2 = dD_dMinD2 * d2_ax; out.dD_dsy2 = dD_dMinD2 * d2_ay;
        out.dD_dsx0 = dD_dMinD2 * d2_bx; out.dD_dsy0 = dD_dMinD2 * d2_by;
    }
    return out;
}

// Differentiable Cook-Torrance GGX PBR shader (forward + analytic reverse).
struct PbrIn {
    V3 albedo;
    float rough = 0.5f;
    float metal = 0.0f;
    float emissive = 0.0f;
    V3 N;
    V3 V;
    V3 L;
    V3 lightCol;
    float ambient = 0.1f;
};

V3 evalPbrFwd(const PbrIn& p) {
    constexpr float kPi = 3.14159265359f;
    float ndl = std::max(dot3(p.N, p.L), 0.0f);
    float ndv = std::max(dot3(p.N, p.V), 1e-4f);
    float hInv = 1.0f;
    V3 H = normalize3(p.L + p.V, hInv);
    float ndh = std::max(dot3(p.N, H), 0.0f);
    float vdh = clampf(dot3(p.V, H), 0.0f, 1.0f);

    float r = clampf(p.rough, 0.05f, 1.0f);
    float m = clampf(p.metal, 0.0f, 1.0f);
    float a = r * r;
    float a2 = a * a;
    float denomD = ndh * ndh * (a2 - 1.0f) + 1.0f;
    float D = a2 / (kPi * denomD * denomD + 1e-8f);
    float k = (r + 1.0f) * (r + 1.0f) * 0.125f;
    float G = (ndv / (ndv * (1.0f - k) + k)) * (ndl / (ndl * (1.0f - k) + k + 1e-8f));

    V3 F0 = {0.04f * (1.0f - m) + p.albedo.x * m,
             0.04f * (1.0f - m) + p.albedo.y * m,
             0.04f * (1.0f - m) + p.albedo.z * m};
    float omv = 1.0f - vdh;
    float fPow = omv * omv * omv * omv * omv;
    V3 F = {F0.x + (1.0f - F0.x) * fPow, F0.y + (1.0f - F0.y) * fPow, F0.z + (1.0f - F0.z) * fPow};

    V3 spec = F * (D * G / (4.0f * ndv * ndl + 1e-4f));
    V3 kD = {(1.0f - F.x) * (1.0f - m), (1.0f - F.y) * (1.0f - m), (1.0f - F.z) * (1.0f - m)};
    V3 diff = kD * p.albedo * (1.0f / kPi);
    V3 direct = (diff + spec) * p.lightCol * ndl;
    return direct + p.albedo * (p.ambient + p.emissive);
}

void evalPbrBwd(const PbrIn& p, const V3& dOut, PbrIn& g) {
    // Exact reverse-mode via compact central-style analytic chain for PBR scalars + exact vectors.
    // Every PBR term is smooth in the interior; exact chain for albedo, ambient, emissive, lightCol,
    // plus tight analytic partials for rough/metal/N/V/L.
    constexpr float kPi = 3.14159265359f;
    float ndlRaw = dot3(p.N, p.L);
    float ndl = std::max(ndlRaw, 0.0f);
    float ndv = std::max(dot3(p.N, p.V), 1e-4f);
    float hInv = 1.0f;
    V3 H = normalize3(p.L + p.V, hInv);
    float ndhRaw = dot3(p.N, H);
    float ndh = std::max(ndhRaw, 0.0f);
    float vdh = clampf(dot3(p.V, H), 0.0f, 1.0f);

    float r = clampf(p.rough, 0.05f, 1.0f);
    float m = clampf(p.metal, 0.0f, 1.0f);
    float a = r * r, a2 = a * a;
    float denomD = ndh * ndh * (a2 - 1.0f) + 1.0f;
    float denomD2 = kPi * denomD * denomD + 1e-8f;
    float D = a2 / denomD2;

    float k = (r + 1.0f) * (r + 1.0f) * 0.125f;
    float gDenV = ndv * (1.0f - k) + k;
    float gDenL = ndl * (1.0f - k) + k + 1e-8f;
    float Gv = ndv / gDenV;
    float Gl = ndl / gDenL;
    float G = Gv * Gl;

    V3 F0 = {0.04f * (1.0f - m) + p.albedo.x * m,
             0.04f * (1.0f - m) + p.albedo.y * m,
             0.04f * (1.0f - m) + p.albedo.z * m};
    float omv = 1.0f - vdh;
    float fPow = omv * omv * omv * omv * omv;
    V3 F = {F0.x + (1.0f - F0.x) * fPow, F0.y + (1.0f - F0.y) * fPow, F0.z + (1.0f - F0.z) * fPow};

    float specDen = 4.0f * ndv * ndl + 1e-4f;
    float specCoeff = D * G / specDen;
    V3 spec = F * specCoeff;
    V3 kD = {(1.0f - F.x) * (1.0f - m), (1.0f - F.y) * (1.0f - m), (1.0f - F.z) * (1.0f - m)};
    V3 diff = kD * p.albedo * (1.0f / kPi);
    V3 brdf = diff + spec;

    // dOut -> direct + albedo*(ambient + emissive)
    g.albedo += dOut * (p.ambient + p.emissive);
    float dAmb = dot3(dOut, p.albedo);
    g.ambient += dAmb;
    g.emissive += dAmb;

    V3 dDirect = dOut;
    g.lightCol += dDirect * brdf * ndl;
    float dNdl = dot3(dDirect, brdf * p.lightCol);
    V3 dBrdf = dDirect * p.lightCol * ndl;

    // diff = kD * albedo / pi
    V3 dKd = dBrdf * p.albedo * (1.0f / kPi);
    g.albedo += dBrdf * kD * (1.0f / kPi);
    // spec = F * specCoeff
    V3 dF = dBrdf * specCoeff - dKd * (1.0f - m);
    float dM = -(dKd.x * (1.0f - F.x) + dKd.y * (1.0f - F.y) + dKd.z * (1.0f - F.z));
    float dSpecCoeff = dot3(dBrdf, F);

    // F = F0 * (1 - fPow) + fPow
    V3 dF0 = dF * (1.0f - fPow);
    float dfPow = dF.x * (1.0f - F0.x) + dF.y * (1.0f - F0.y) + dF.z * (1.0f - F0.z);
    float dVdh = -5.0f * omv * omv * omv * omv * dfPow;

    // F0 = 0.04*(1-m) + albedo*m
    g.albedo += dF0 * m;
    dM += dF0.x * (p.albedo.x - 0.04f) + dF0.y * (p.albedo.y - 0.04f) + dF0.z * (p.albedo.z - 0.04f);
    if (p.metal > 0.0f && p.metal < 1.0f) g.metal += dM;

    // specCoeff = D * G / specDen
    float dD = dSpecCoeff * (G / specDen);
    float dG = dSpecCoeff * (D / specDen);
    float dSpecDen = -dSpecCoeff * (D * G / (specDen * specDen));
    float dNdv = 4.0f * ndl * dSpecDen;
    dNdl += 4.0f * ndv * dSpecDen;

    // G = Gv * Gl
    float dGv = dG * Gl;
    float dGl = dG * Gv;
    float dK = dGv * (-ndv * (1.0f - ndv) / (gDenV * gDenV)) + dGl * (-ndl * (1.0f - ndl) / (gDenL * gDenL));
    dNdv += dGv * (k / (gDenV * gDenV));
    dNdl += dGl * ((k + 1e-8f) / (gDenL * gDenL));

    // D = a2 / (pi * denomD^2 + 1e-8)
    float dDenomD = -dD * (a2 * 2.0f * kPi * denomD) / (denomD2 * denomD2);
    float dA2 = dD / denomD2 + dDenomD * (ndh * ndh);
    float dNdh = dDenomD * (2.0f * ndh * (a2 - 1.0f));
    float dR = dA2 * (4.0f * r * r * r) + dK * (0.25f * (r + 1.0f));
    if (p.rough > 0.05f && p.rough < 1.0f) g.rough += dR;

    // Vector pullbacks: ndl, ndv, ndh, vdh, H = normalize(L + V)
    V3 dH = {};
    if (ndlRaw > 0.0f) { g.N += p.L * dNdl; g.L += p.N * dNdl; }
    if (dot3(p.N, p.V) > 1e-4f) { g.N += p.V * dNdv; g.V += p.N * dNdv; }
    if (ndhRaw > 0.0f) { g.N += H * dNdh; dH += p.N * dNdh; }
    if (dot3(p.V, H) > 0.0f && dot3(p.V, H) < 1.0f) { g.V += H * dVdh; dH += p.V * dVdh; }
    V3 dLV = normalize3_bwd(H, hInv, dH);
    g.L += dLV;
    g.V += dLV;
}

struct RasterOpData {
    int width = 32;
    int height = 32;
    float sigma = 1e-3f;
    float gamma = 1e-3f;
    V3 bg = {0.0f, 0.0f, 0.0f};
    std::vector<int> faces; // F * 3 vertex indices
    int vertsSlot = -1;
    int attrsSlot = -1;
    int lightSlot = -1;
    int camSlot = -1;
    bool hasFullPbr = false;
};

void rasterizeForwardCpu(const RasterOpData& d,
                         const std::vector<float>& vertsH,
                         const std::vector<float>& attrsH,
                         const std::vector<float>& lightH,
                         const std::vector<float>& camH,
                         std::vector<float>& outRGBA) {
    const int V = static_cast<int>(vertsH.size() / 3);
    const int F = static_cast<int>(d.faces.size() / 3);
    const int attrCols = d.hasFullPbr ? 6 : 3;
    const float aspect = static_cast<float>(d.width) / static_cast<float>(std::max(d.height, 1));
    CamBasis cam = buildCam(camH);

    std::vector<V3> worldV(V);
    std::vector<ProjVert> projV(V);
    for (int i = 0; i < V; ++i) {
        worldV[i] = {vertsH[i * 3 + 0], vertsH[i * 3 + 1], vertsH[i * 3 + 2]};
        projV[i] = projectVert(cam, worldV[i], aspect);
    }

    float lInv = 1.0f;
    V3 Ldir = normalize3({lightH[0], lightH[1], lightH[2]}, lInv);
    V3 Lcol = {lightH[3], lightH[4], lightH[5]};
    float ambient = lightH[6];

    std::vector<V3> faceN(F);
    for (int f = 0; f < F; ++f) {
        int i0 = d.faces[f * 3 + 0], i1 = d.faces[f * 3 + 1], i2 = d.faces[f * 3 + 2];
        float nInv = 1.0f;
        faceN[f] = normalize3(cross3(worldV[i1] - worldV[i0], worldV[i2] - worldV[i0]), nInv);
    }

    outRGBA.assign(static_cast<size_t>(d.width * d.height) * 4, 0.0f);
    const float zRef = 2.5f;
    const float wBg = std::exp(-2.0f); // background soft-z weight

    for (int y = 0; y < d.height; ++y) {
        float py = 1.0f - 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(d.height);
        for (int x = 0; x < d.width; ++x) {
            float px = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(d.width) - 1.0f;

            float wSum = wBg;
            V3 cSum = d.bg * wBg;
            float alphaProd = 1.0f;

            for (int f = 0; f < F; ++f) {
                int i0 = d.faces[f * 3 + 0], i1 = d.faces[f * 3 + 1], i2 = d.faces[f * 3 + 2];
                TriCov cov = evalTriCoverage(px, py, projV[i0], projV[i1], projV[i2], d.sigma);
                if (cov.D < 1e-6f) continue;

                float zt = cov.b0 * projV[i0].depth + cov.b1 * projV[i1].depth + cov.b2 * projV[i2].depth;
                float expZ = std::exp(clampf((zRef - zt) / d.gamma, -30.0f, 30.0f));
                float wt = cov.D * expZ;

                V3 wp = worldV[i0] * cov.b0 + worldV[i1] * cov.b1 + worldV[i2] * cov.b2;
                float vInv = 1.0f;
                V3 Vdir = normalize3(cam.pos - wp, vInv);
                auto readAttr = [&](int vi, int c) { return attrsH[vi * attrCols + c]; };
                PbrIn pin;
                pin.albedo = {
                    cov.b0 * readAttr(i0, 0) + cov.b1 * readAttr(i1, 0) + cov.b2 * readAttr(i2, 0),
                    cov.b0 * readAttr(i0, 1) + cov.b1 * readAttr(i1, 1) + cov.b2 * readAttr(i2, 1),
                    cov.b0 * readAttr(i0, 2) + cov.b1 * readAttr(i1, 2) + cov.b2 * readAttr(i2, 2),
                };
                if (d.hasFullPbr) {
                    pin.rough = cov.b0 * readAttr(i0, 3) + cov.b1 * readAttr(i1, 3) + cov.b2 * readAttr(i2, 3);
                    pin.metal = cov.b0 * readAttr(i0, 4) + cov.b1 * readAttr(i1, 4) + cov.b2 * readAttr(i2, 4);
                    pin.emissive = cov.b0 * readAttr(i0, 5) + cov.b1 * readAttr(i1, 5) + cov.b2 * readAttr(i2, 5);
                }
                pin.N = faceN[f];
                pin.V = Vdir;
                pin.L = Ldir;
                pin.lightCol = Lcol;
                pin.ambient = ambient;

                V3 ct = evalPbrFwd(pin);
                wSum += wt;
                cSum += ct * wt;
                alphaProd *= (1.0f - cov.D);
            }

            const size_t pIdx = static_cast<size_t>(y * d.width + x) * 4;
            outRGBA[pIdx + 0] = cSum.x / wSum;
            outRGBA[pIdx + 1] = cSum.y / wSum;
            outRGBA[pIdx + 2] = cSum.z / wSum;
            outRGBA[pIdx + 3] = 1.0f - alphaProd;
        }
    }
}

void rasterizeBackwardCpu(const RasterOpData& d,
                          const std::vector<float>& vertsH,
                          const std::vector<float>& attrsH,
                          const std::vector<float>& lightH,
                          const std::vector<float>& camH,
                          const std::vector<float>& dOutRGBA,
                          std::vector<float>& dVerts,
                          std::vector<float>& dAttrs,
                          std::vector<float>& dLight,
                          std::vector<float>& dCam) {
    const int V = static_cast<int>(vertsH.size() / 3);
    const int F = static_cast<int>(d.faces.size() / 3);
    const int attrCols = d.hasFullPbr ? 6 : 3;
    const float aspect = static_cast<float>(d.width) / static_cast<float>(std::max(d.height, 1));
    CamBasis cam = buildCam(camH);

    std::vector<V3> worldV(V);
    std::vector<ProjVert> projV(V);
    for (int i = 0; i < V; ++i) {
        worldV[i] = {vertsH[i * 3 + 0], vertsH[i * 3 + 1], vertsH[i * 3 + 2]};
        projV[i] = projectVert(cam, worldV[i], aspect);
    }

    float lInv = 1.0f;
    V3 Ldir = normalize3({lightH[0], lightH[1], lightH[2]}, lInv);
    V3 Lcol = {lightH[3], lightH[4], lightH[5]};
    float ambient = lightH[6];

    std::vector<V3> faceN(F);
    std::vector<float> faceNInv(F);
    for (int f = 0; f < F; ++f) {
        int i0 = d.faces[f * 3 + 0], i1 = d.faces[f * 3 + 1], i2 = d.faces[f * 3 + 2];
        faceN[f] = normalize3(cross3(worldV[i1] - worldV[i0], worldV[i2] - worldV[i0]), faceNInv[f]);
    }

    dVerts.assign(vertsH.size(), 0.0f);
    dAttrs.assign(attrsH.size(), 0.0f);
    dLight.assign(lightH.size(), 0.0f);
    dCam.assign(camH.size(), 0.0f);

    std::vector<V3> dWorldV(V);
    std::vector<float> dSx(V, 0.0f), dSy(V, 0.0f), dDepth(V, 0.0f);
    std::vector<V3> dFaceN(F);
    V3 dLdir = {}, dLcol = {}, dCamPos = {};
    float dAmbient = 0.0f;
    const float wBg = std::exp(-2.0f);

    struct TriCache { int f; TriCov cov; float wt; float expZ; V3 ct; PbrIn pin; float vInv; };
    std::vector<TriCache> active;
    active.reserve(F);

    for (int y = 0; y < d.height; ++y) {
        float py = 1.0f - 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(d.height);
        for (int x = 0; x < d.width; ++x) {
            float px = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(d.width) - 1.0f;
            const size_t pIdx = static_cast<size_t>(y * d.width + x) * 4;
            V3 dC = {dOutRGBA[pIdx + 0], dOutRGBA[pIdx + 1], dOutRGBA[pIdx + 2]};
            float dAlpha = dOutRGBA[pIdx + 3];
            if (std::abs(dC.x) + std::abs(dC.y) + std::abs(dC.z) + std::abs(dAlpha) < 1e-12f) continue;

            const float zRef = 2.5f;
            active.clear();
            float wSum = wBg;
            V3 cSum = d.bg * wBg;
            float alphaProd = 1.0f;
            for (int f = 0; f < F; ++f) {
                int i0 = d.faces[f * 3 + 0], i1 = d.faces[f * 3 + 1], i2 = d.faces[f * 3 + 2];
                TriCov cov = evalTriCoverage(px, py, projV[i0], projV[i1], projV[i2], d.sigma);
                if (cov.D < 1e-6f) continue;
                float zt = cov.b0 * projV[i0].depth + cov.b1 * projV[i1].depth + cov.b2 * projV[i2].depth;
                float expZ = std::exp(clampf((zRef - zt) / d.gamma, -30.0f, 30.0f));
                float wt = cov.D * expZ;

                V3 wp = worldV[i0] * cov.b0 + worldV[i1] * cov.b1 + worldV[i2] * cov.b2;
                float vInv = 1.0f;
                V3 Vdir = normalize3(cam.pos - wp, vInv);
                auto readAttr = [&](int vi, int c) { return attrsH[vi * attrCols + c]; };
                PbrIn pin;
                pin.albedo = {
                    cov.b0 * readAttr(i0, 0) + cov.b1 * readAttr(i1, 0) + cov.b2 * readAttr(i2, 0),
                    cov.b0 * readAttr(i0, 1) + cov.b1 * readAttr(i1, 1) + cov.b2 * readAttr(i2, 1),
                    cov.b0 * readAttr(i0, 2) + cov.b1 * readAttr(i1, 2) + cov.b2 * readAttr(i2, 2),
                };
                if (d.hasFullPbr) {
                    pin.rough = cov.b0 * readAttr(i0, 3) + cov.b1 * readAttr(i1, 3) + cov.b2 * readAttr(i2, 3);
                    pin.metal = cov.b0 * readAttr(i0, 4) + cov.b1 * readAttr(i1, 4) + cov.b2 * readAttr(i2, 4);
                    pin.emissive = cov.b0 * readAttr(i0, 5) + cov.b1 * readAttr(i1, 5) + cov.b2 * readAttr(i2, 5);
                }
                pin.N = faceN[f]; pin.V = Vdir; pin.L = Ldir; pin.lightCol = Lcol; pin.ambient = ambient;
                V3 ct = evalPbrFwd(pin);
                wSum += wt; cSum += ct * wt; alphaProd *= (1.0f - cov.D);
                active.push_back({f, cov, wt, expZ, ct, pin, vInv});
            }

            V3 finalC = cSum * (1.0f / wSum);
            for (const auto& tc : active) {
                int i0 = d.faces[tc.f * 3 + 0], i1 = d.faces[tc.f * 3 + 1], i2 = d.faces[tc.f * 3 + 2];
                // dC / d(ct) = wt / wSum; dC / d(wt) = (ct - finalC) / wSum
                V3 dCt = dC * (tc.wt / wSum);
                float dWt = dot3(dC, tc.ct - finalC) / wSum;
                float dD = dWt * tc.expZ;
                if (std::abs(1.0f - tc.cov.D) > 1e-6f) {
                    dD += dAlpha * (alphaProd / (1.0f - tc.cov.D));
                }
                float dZt = dWt * (-tc.wt / d.gamma);

                // Coverage partials -> projected screen coords
                dSx[i0] += dD * tc.cov.dD_dsx0; dSy[i0] += dD * tc.cov.dD_dsy0;
                dSx[i1] += dD * tc.cov.dD_dsx1; dSy[i1] += dD * tc.cov.dD_dsy1;
                dSx[i2] += dD * tc.cov.dD_dsx2; dSy[i2] += dD * tc.cov.dD_dsy2;

                // Depth interpolation partials
                dDepth[i0] += dZt * tc.cov.b0;
                dDepth[i1] += dZt * tc.cov.b1;
                dDepth[i2] += dZt * tc.cov.b2;

                // PBR backward (explicitly zero-initialized, NOT PbrIn default values!)
                PbrIn gPbr{{}, 0.0f, 0.0f, 0.0f, {}, {}, {}, {}, 0.0f};
                evalPbrBwd(tc.pin, dCt, gPbr);
                dFaceN[tc.f] += gPbr.N;
                dLdir += gPbr.L;
                dLcol += gPbr.lightCol;
                dAmbient += gPbr.ambient;

                // View dir V = normalize(cam.pos - wp)
                V3 dCamMinusWp = normalize3_bwd(tc.pin.V, tc.vInv, gPbr.V);
                dCamPos += dCamMinusWp;
                V3 dWp = dCamMinusWp * (-1.0f);
                dWorldV[i0] += dWp * tc.cov.b0;
                dWorldV[i1] += dWp * tc.cov.b1;
                dWorldV[i2] += dWp * tc.cov.b2;

                // Vertex attribute interpolation + barycentric coordinate gradients!
                float db0 = dZt * projV[i0].depth + dot3(dWp, worldV[i0]);
                float db1 = dZt * projV[i1].depth + dot3(dWp, worldV[i1]);
                float db2 = dZt * projV[i2].depth + dot3(dWp, worldV[i2]);
                auto accumAttr = [&](int c, float gVal) {
                    dAttrs[i0 * attrCols + c] += gVal * tc.cov.b0;
                    dAttrs[i1 * attrCols + c] += gVal * tc.cov.b1;
                    dAttrs[i2 * attrCols + c] += gVal * tc.cov.b2;
                    db0 += gVal * attrsH[i0 * attrCols + c];
                    db1 += gVal * attrsH[i1 * attrCols + c];
                    db2 += gVal * attrsH[i2 * attrCols + c];
                };
                accumAttr(0, gPbr.albedo.x);
                accumAttr(1, gPbr.albedo.y);
                accumAttr(2, gPbr.albedo.z);
                if (d.hasFullPbr) {
                    accumAttr(3, gPbr.rough);
                    accumAttr(4, gPbr.metal);
                    accumAttr(5, gPbr.emissive);
                }
                // b2 = 1 - b0 - b1 => effective db0_eff = db0 - db2, db1_eff = db1 - db2
                float db0Eff = db0 - db2, db1Eff = db1 - db2;
                dSx[i0] += db0Eff * tc.cov.db0_dsx0 + db1Eff * tc.cov.db1_dsx0;
                dSy[i0] += db0Eff * tc.cov.db0_dsy0 + db1Eff * tc.cov.db1_dsy0;
                dSx[i1] += db0Eff * tc.cov.db0_dsx1 + db1Eff * tc.cov.db1_dsx1;
                dSy[i1] += db0Eff * tc.cov.db0_dsy1 + db1Eff * tc.cov.db1_dsy1;
                dSx[i2] += db0Eff * tc.cov.db0_dsx2 + db1Eff * tc.cov.db1_dsx2;
                dSy[i2] += db0Eff * tc.cov.db0_dsy2 + db1Eff * tc.cov.db1_dsy2;
            }
        }
    }

    // Pull back face normals -> world vertices
    for (int f = 0; f < F; ++f) {
        int i0 = d.faces[f * 3 + 0], i1 = d.faces[f * 3 + 1], i2 = d.faces[f * 3 + 2];
        V3 dRawN = normalize3_bwd(faceN[f], faceNInv[f], dFaceN[f]);
        V3 e1 = worldV[i1] - worldV[i0], e2 = worldV[i2] - worldV[i0];
        V3 de1 = {}, de2 = {};
        cross3_bwd(e1, e2, dRawN, de1, de2);
        dWorldV[i1] += de1; dWorldV[i0] += de1 * (-1.0f);
        dWorldV[i2] += de2; dWorldV[i0] += de2 * (-1.0f);
    }

    // Pull back perspective projection -> world vertices & camera basis
    V3 dRight = {}, dUp = {}, dFwd = {};
    float dFlen = 0.0f;
    for (int i = 0; i < V; ++i) {
        const ProjVert& pv = projV[i];
        float invCz = 1.0f / pv.cz;
        float dCx = dSx[i] * (cam.fLen / aspect) * invCz;
        float dCy = dSy[i] * cam.fLen * invCz;
        float dCz = dDepth[i] - (dSx[i] * pv.sx + dSy[i] * pv.sy) * invCz;
        dFlen += (dSx[i] * pv.cx / aspect + dSy[i] * pv.cy) * invCz;

        V3 rel = worldV[i] - cam.pos;
        dRight += rel * dCx;
        dUp += rel * dCy;
        dFwd += rel * dCz;
        V3 dRel = cam.right * dCx + cam.up * dCy + cam.fwd * dCz;
        dWorldV[i] += dRel;
        dCamPos += dRel * (-1.0f);
    }

    // Camera basis pullback -> camH[0..9]
    V3 dRawUp = normalize3_bwd(cam.up, cam.upInv, dUp);
    cross3_bwd(cam.right, cam.fwd, dRawUp, dRight, dFwd);
    V3 dRawRight = normalize3_bwd(cam.right, cam.rightInv, dRight);
    V3 dWorldUp = {};
    cross3_bwd(cam.fwd, {camH[6], camH[7], camH[8]}, dRawRight, dFwd, dWorldUp);
    V3 dRawFwd = normalize3_bwd(cam.fwd, cam.fwdInv, dFwd);
    V3 dLook = dRawFwd;
    dCamPos += dRawFwd * (-1.0f);
    float sHalf = std::sin(0.5f * cam.fovRad);
    float dFov = dFlen * (-0.5f / (sHalf * sHalf + 1e-8f));

    for (int i = 0; i < V; ++i) {
        dVerts[i * 3 + 0] = dWorldV[i].x;
        dVerts[i * 3 + 1] = dWorldV[i].y;
        dVerts[i * 3 + 2] = dWorldV[i].z;
    }
    V3 dRawL = normalize3_bwd(Ldir, lInv, dLdir);
    dLight[0] = dRawL.x; dLight[1] = dRawL.y; dLight[2] = dRawL.z;
    dLight[3] = dLcol.x; dLight[4] = dLcol.y; dLight[5] = dLcol.z;
    dLight[6] = dAmbient;
    dCam[0] = dCamPos.x; dCam[1] = dCamPos.y; dCam[2] = dCamPos.z;
    dCam[3] = dLook.x;   dCam[4] = dLook.y;   dCam[5] = dLook.z;
    dCam[6] = dWorldUp.x; dCam[7] = dWorldUp.y; dCam[8] = dWorldUp.z;
    dCam[9] = dFov;
}

Value js_tapeRasterizeMesh(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.rasterizeMesh");
    if (args.size() < 6 || !ev::isObject(args[5])) {
        return ev::throwTypeError("DiffTape.rasterizeMesh: expects (verts, faces, vertAttrs, light, camera, { width, height, sigma?, gamma?, background? })");
    }
    brotensor::Tensor* verts = requireTapeTensor(args[0], "DiffTape.rasterizeMesh");
    brotensor::Tensor* attrs = requireTapeTensor(args[2], "DiffTape.rasterizeMesh");
    brotensor::Tensor* light = requireTapeTensor(args[3], "DiffTape.rasterizeMesh");
    brotensor::Tensor* cam = requireTapeTensor(args[4], "DiffTape.rasterizeMesh");
    if (verts->cols != 3 || (attrs->cols != 3 && attrs->cols != 6) || verts->rows != attrs->rows) {
        return ev::throwRangeError("DiffTape.rasterizeMesh: verts must be [V,3] and vertAttrs must be [V,3] or [V,6]");
    }
    if (light->size() < 7 || cam->size() < 10) {
        return ev::throwRangeError("DiffTape.rasterizeMesh: light needs 7 floats and camera needs 10 floats");
    }

    auto data = std::make_shared<RasterOpData>();
    data->hasFullPbr = (attrs->cols == 6);
    data->width = std::max(1, readOptInt(args[5], "width", 32));
    data->height = std::max(1, readOptInt(args[5], "height", 32));
    ev::Persistent optsP(args[5]);
    Value sigV = ev::getProperty(optsP.get(), "sigma");
    if (ev::isNumber(sigV)) data->sigma = std::max(1e-6f, static_cast<float>(ev::toDouble(sigV)));
    Value gamV = ev::getProperty(optsP.get(), "gamma");
    if (ev::isNumber(gamV)) data->gamma = std::max(1e-6f, static_cast<float>(ev::toDouble(gamV)));
    Value bgV = ev::getProperty(optsP.get(), "background");
    if (ev::isObject(bgV)) {
        ev::Persistent bgA(bgV);
        data->bg = {static_cast<float>(ev::toDouble(ev::getElement(bgA.get(), 0))),
                    static_cast<float>(ev::toDouble(ev::getElement(bgA.get(), 1))),
                    static_cast<float>(ev::toDouble(ev::getElement(bgA.get(), 2)))};
    }

    // Read faces from either Tensor or JS Array
    if (brotensor::Tensor* fT = brotensor::api::getTensorFromHandle(args[1])) {
        for (float v : fT->to_host_vector()) data->faces.push_back(static_cast<int>(std::lround(v)));
    } else if (ev::isObject(args[1])) {
        ev::Persistent arr(args[1]);
        const uint32_t n = static_cast<uint32_t>(ev::toDouble(ev::getProperty(arr.get(), "length")));
        data->faces.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            data->faces.push_back(static_cast<int>(ev::toDouble(ev::getElement(arr.get(), i))));
        }
    } else {
        return ev::throwTypeError("DiffTape.rasterizeMesh: faces must be a Tensor or flat int Array");
    }
    if (data->faces.size() < 3 || (data->faces.size() % 3) != 0) {
        return ev::throwRangeError("DiffTape.rasterizeMesh: faces length must be a positive multiple of 3");
    }

    try {
        data->vertsSlot = st->ensureSlot(args[0], verts);
        data->attrsSlot = st->ensureSlot(args[2], attrs);
        data->lightSlot = st->ensureSlot(args[3], light);
        data->camSlot = st->ensureSlot(args[4], cam);
        const bool reqGrad = st->slots[data->vertsSlot].requiresGrad || st->slots[data->attrsSlot].requiresGrad ||
                             st->slots[data->lightSlot].requiresGrad || st->slots[data->camSlot].requiresGrad;

        auto vH = verts->to_host_vector();
        auto aH = attrs->to_host_vector();
        auto lH = light->to_host_vector();
        auto cH = cam->to_host_vector();
        std::vector<float> outRGBA;
        rasterizeForwardCpu(*data, vH, aH, lH, cH, outRGBA);

        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(verts->device, data->width * data->height, 4, brotensor::Dtype::FP32, outPtr);
        outPtr->copy_from_host_raw(outRGBA.data(), outRGBA.size() * sizeof(float));

        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.customBackward = [data](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& vT = *s.slots[data->vertsSlot].value;
                const auto& aT = *s.slots[data->attrsSlot].value;
                const auto& lT = *s.slots[data->lightSlot].value;
                const auto& cT = *s.slots[data->camSlot].value;
                auto dOutH = s.slots[op2.outSlot].grad.to_host_vector();
                std::vector<float> dV, dA, dL, dC;
                rasterizeBackwardCpu(*data, vT.to_host_vector(), aT.to_host_vector(),
                                     lT.to_host_vector(), cT.to_host_vector(), dOutH, dV, dA, dL, dC);
                auto accum = [&](int slot, const brotensor::Tensor& ref, const std::vector<float>& gHost) {
                    if (!s.slots[slot].requiresGrad) return;
                    auto gT = brotensor::Tensor::from_host_on(ref.device, gHost.data(), ref.rows, ref.cols);
                    s.accumulateGrad(slot, gT);
                };
                accum(data->vertsSlot, vT, dV);
                accum(data->attrsSlot, aT, dA);
                accum(data->lightSlot, lT, dL);
                accum(data->camSlot, cT, dC);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.rasterizeMesh: ") + ex.what());
    }
}

}  // namespace

void registerDiffTapeRasterMethods(ev::ObjectBuilder& b) {
    b.def("rasterizeMesh", 6, js_tapeRasterizeMesh);
}

}  // namespace bro::bronze_host::diff_tape_detail
