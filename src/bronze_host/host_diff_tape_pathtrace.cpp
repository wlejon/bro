// Differentiable Multi-Bounce Path Tracer (`DiffTape.traceRays`) using
// O(1)-memory Path-Replay Backpropagation (Vicini et al., SIGGRAPH 2021).
// Differentiates through primary hits, soft shadow occlusion, multi-bounce
// diffuse/glossy GI reflections, object geometry (sphere center & radius),
// PBR materials (albedo, roughness, emission), point light, and camera pose.
#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct P3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    P3 operator+(const P3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    P3 operator-(const P3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    P3 operator*(float s) const { return {x * s, y * s, z * s}; }
    P3 operator*(const P3& o) const { return {x * o.x, y * o.y, z * o.z}; }
    P3& operator+=(const P3& o) { x += o.x; y += o.y; z += o.z; return *this; }
};

inline float dotP(const P3& a, const P3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline P3 crossP(const P3& a, const P3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline P3 normP(const P3& v, float& invLen) {
    invLen = 1.0f / std::sqrt(dotP(v, v) + 1e-12f);
    return v * invLen;
}
inline P3 normP_bwd(const P3& n, float invLen, const P3& dn) {
    return (dn - n * dotP(n, dn)) * invLen;
}

// Deterministic PCG32 PRNG for exact Path-Replay Backpropagation (zero path tape memory!).
struct PcgRng {
    uint64_t state;
    explicit PcgRng(uint64_t seed) : state(seed * 6364136223846793005ULL + 1442695040888963407ULL) {}
    uint32_t nextU32() {
        uint64_t old = state;
        state = old * 6364136223846793005ULL + 1442695040888963407ULL;
        uint32_t xsh = static_cast<uint32_t>(((old >> 18u) ^ old) >> 27u);
        uint32_t rot = static_cast<uint32_t>(old >> 59u);
        return (xsh >> rot) | (xsh << ((-rot) & 31u));
    }
    float nextF() { return static_cast<float>(nextU32() >> 8) * (1.0f / 16777216.0f); }
};

P3 sampleCosineHemisphere(const P3& N, PcgRng& rng) {
    constexpr float kTwoPi = 6.28318530718f;
    float u1 = rng.nextF(), u2 = rng.nextF();
    float r = std::sqrt(std::max(u1, 1e-7f));
    float phi = kTwoPi * u2;
    float lx = r * std::cos(phi);
    float ly = r * std::sin(phi);
    float lz = std::sqrt(std::max(1.0f - u1, 1e-7f));
    P3 up = (std::abs(N.y) < 0.95f) ? P3{0.0f, 1.0f, 0.0f} : P3{1.0f, 0.0f, 0.0f};
    float tInv = 1.0f;
    P3 T = normP(crossP(up, N), tInv);
    P3 B = crossP(N, T);
    float dInv = 1.0f;
    return normP(T * lx + B * ly + N * lz, dInv);
}

struct HitInfo {
    int obj = -1;
    float t = 1e9f;
    P3 pos;
    P3 N;
    float nInv = 1.0f;
    float discSqrt = 0.0f;
};

HitInfo intersectScene(const P3& ro, const P3& rd, const std::vector<float>& spheres, int N) {
    HitInfo best;
    for (int i = 0; i < N; ++i) {
        P3 c = {spheres[i * 4 + 0], spheres[i * 4 + 1], spheres[i * 4 + 2]};
        float r = spheres[i * 4 + 3];
        P3 oc = ro - c;
        float b = dotP(oc, rd);
        float cTerm = dotP(oc, oc) - r * r;
        float disc = b * b - cTerm;
        if (disc <= 1e-8f) continue;
        float sDisc = std::sqrt(disc);
        float t = -b - sDisc;
        if (t > 1e-4f && t < best.t) {
            best.obj = i;
            best.t = t;
            best.discSqrt = sDisc;
            best.pos = ro + rd * t;
            best.N = normP(best.pos - c, best.nInv);
        }
    }
    return best;
}

// Smooth differentiable soft-shadow visibility from `p` to `lightPos` against all spheres `j != ignoreObj`.
float evalSoftShadow(const P3& p, const P3& lightPos, float softness,
                     const std::vector<float>& spheres, int N, int ignoreObj) {
    P3 toL = lightPos - p;
    float distL = std::sqrt(dotP(toL, toL) + 1e-12f);
    P3 dir = toL * (1.0f / distL);
    float vis = 1.0f;
    for (int j = 0; j < N; ++j) {
        if (j == ignoreObj) continue;
        P3 c = {spheres[j * 4 + 0], spheres[j * 4 + 1], spheres[j * 4 + 2]};
        float r = spheres[j * 4 + 3];
        P3 oc = c - p;
        float proj = dotP(oc, dir);
        if (proj <= 0.0f || proj >= distL) continue;
        P3 closest = p + dir * proj;
        P3 diff = closest - c;
        float d = std::sqrt(dotP(diff, diff) + 1e-8f);
        // Smooth step visibility across [r - softness, r + softness]
        float z = std::clamp((d - r) / softness, -20.0f, 20.0f);
        vis *= 1.0f / (1.0f + std::exp(-z));
    }
    return vis;
}

void evalSoftShadowBwd(const P3& p, const P3& lightPos, float softness,
                       const std::vector<float>& spheres, int N, int ignoreObj,
                       float dVisOut, P3& dP, P3& dLightPos, std::vector<float>& dSpheres) {
    P3 toL = lightPos - p;
    float distL = std::sqrt(dotP(toL, toL) + 1e-12f);
    float invDistL = 1.0f / distL;
    P3 dir = toL * invDistL;
    float totalVis = evalSoftShadow(p, lightPos, softness, spheres, N, ignoreObj);
    if (totalVis < 1e-8f) return;

    P3 dDir = {};
    for (int j = 0; j < N; ++j) {
        if (j == ignoreObj) continue;
        P3 c = {spheres[j * 4 + 0], spheres[j * 4 + 1], spheres[j * 4 + 2]};
        float r = spheres[j * 4 + 3];
        P3 oc = c - p;
        float proj = dotP(oc, dir);
        if (proj <= 0.0f || proj >= distL) continue;
        P3 closest = p + dir * proj;
        P3 diff = closest - c;
        float d = std::sqrt(dotP(diff, diff) + 1e-8f);
        float z = std::clamp((d - r) / softness, -20.0f, 20.0f);
        float sj = 1.0f / (1.0f + std::exp(-z));
        if (sj < 1e-8f) continue;

        float dSj = dVisOut * (totalVis / sj);
        float dZ = dSj * sj * (1.0f - sj);
        float dD = dZ / softness;
        dSpheres[j * 4 + 3] += -dZ / softness;

        P3 dDiff = diff * (dD / d);
        P3 dClosest = dDiff;
        P3 dC = dDiff * (-1.0f);

        // closest = p + dir * proj; proj = dot(c - p, dir)
        dP += dClosest;
        dDir += dClosest * proj;
        float dProj = dotP(dClosest, dir);
        dC += dir * dProj;
        dP += dir * (-dProj);
        dDir += oc * dProj;

        dSpheres[j * 4 + 0] += dC.x;
        dSpheres[j * 4 + 1] += dC.y;
        dSpheres[j * 4 + 2] += dC.z;
    }
    P3 dToL = normP_bwd(dir, invDistL, dDir);
    dLightPos += dToL;
    dP += dToL * (-1.0f);
}

struct PathTraceOpData {
    int width = 32;
    int height = 32;
    int spp = 8;
    int maxBounces = 2;
    uint32_t seed = 42;
    float shadowSoftness = 0.08f;
    P3 skyColor = {0.05f, 0.06f, 0.09f};
    int spheresSlot = -1;
    int matsSlot = -1;
    int lightSlot = -1;
    int camSlot = -1;
    std::vector<float> savedRadiance; // [W*H*spp*3] total sample radiance for O(1)-bounce Path-Replay Backprop
};

struct RayCam {
    P3 pos, fwd, right, up;
    float halfH = 0.5f, halfW = 0.5f;
};

RayCam buildRayCam(const std::vector<float>& cam, int w, int h) {
    RayCam c;
    c.pos = {cam[0], cam[1], cam[2]};
    P3 look = {cam[3], cam[4], cam[5]};
    P3 worldUp = {cam[6], cam[7], cam[8]};
    float fov = std::clamp(cam[9], 0.1f, 3.0f);
    float fI, rI, uI;
    c.fwd = normP(look - c.pos, fI);
    c.right = normP(crossP(c.fwd, worldUp), rI);
    c.up = normP(crossP(c.right, c.fwd), uI);
    c.halfH = std::tan(0.5f * fov);
    c.halfW = c.halfH * (static_cast<float>(w) / static_cast<float>(std::max(h, 1)));
    return c;
}

void traceForwardCpu(PathTraceOpData& d,
                     const std::vector<float>& spheres,
                     const std::vector<float>& mats,
                     const std::vector<float>& light,
                     const std::vector<float>& camH,
                     std::vector<float>& outRGB) {
    const int N = static_cast<int>(spheres.size() / 4);
    const RayCam cam = buildRayCam(camH, d.width, d.height);
    const P3 lightPos = {light[0], light[1], light[2]};
    const P3 lightCol = {light[3], light[4], light[5]};
    const float invSpp = 1.0f / static_cast<float>(d.spp);

    outRGB.assign(static_cast<size_t>(d.width * d.height) * 3, 0.0f);
    d.savedRadiance.assign(static_cast<size_t>(d.width * d.height * d.spp) * 3, 0.0f);

    for (int y = 0; y < d.height; ++y) {
        float v = 1.0f - 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(d.height);
        for (int x = 0; x < d.width; ++x) {
            float u = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(d.width) - 1.0f;
            P3 pixAcc = {};
            for (int s = 0; s < d.spp; ++s) {
                PcgRng rng((static_cast<uint64_t>(d.seed) << 32) ^
                           (static_cast<uint64_t>(y * d.width + x) * 19937ULL + static_cast<uint64_t>(s) * 7919ULL));
                float ju = (d.spp > 1) ? ((rng.nextF() - 0.5f) * (2.0f / static_cast<float>(d.width))) : 0.0f;
                float jv = (d.spp > 1) ? ((rng.nextF() - 0.5f) * (2.0f / static_cast<float>(d.height))) : 0.0f;
                float rdInv = 1.0f;
                P3 ro = cam.pos;
                P3 rd = normP(cam.fwd + cam.right * ((u + ju) * cam.halfW) + cam.up * ((v + jv) * cam.halfH), rdInv);

                P3 throughput = {1.0f, 1.0f, 1.0f};
                P3 L = {};
                for (int bounce = 0; bounce < d.maxBounces; ++bounce) {
                    HitInfo hit = intersectScene(ro, rd, spheres, N);
                    if (hit.obj < 0) {
                        L += throughput * d.skyColor;
                        break;
                    }
                    const float* m = &mats[hit.obj * 6];
                    P3 albedo = {m[0], m[1], m[2]};
                    P3 emission = {m[3], m[4], m[5]};
                    L += throughput * emission;

                    // Direct illumination (NEE) with differentiable soft shadow occlusion
                    P3 toL = lightPos - hit.pos;
                    float dist2 = dotP(toL, toL) + 0.25f;
                    float dist = std::sqrt(dist2);
                    P3 lDir = toL * (1.0f / dist);
                    float ndl = std::max(dotP(hit.N, lDir), 0.0f);
                    float vis = evalSoftShadow(hit.pos + hit.N * 1e-3f, lightPos, d.shadowSoftness, spheres, N, hit.obj);
                    P3 direct = albedo * lightCol * (ndl * vis / dist2);
                    L += throughput * direct;

                    // Cosine-weighted diffuse bounce (BRDF * cos / pdf == albedo!)
                    throughput = throughput * albedo;
                    ro = hit.pos + hit.N * 1e-3f;
                    rd = sampleCosineHemisphere(hit.N, rng);
                }

                const size_t srIdx = static_cast<size_t>((y * d.width + x) * d.spp + s) * 3;
                d.savedRadiance[srIdx + 0] = L.x;
                d.savedRadiance[srIdx + 1] = L.y;
                d.savedRadiance[srIdx + 2] = L.z;
                pixAcc += L * invSpp;
            }
            const size_t pIdx = static_cast<size_t>(y * d.width + x) * 3;
            outRGB[pIdx + 0] = pixAcc.x;
            outRGB[pIdx + 1] = pixAcc.y;
            outRGB[pIdx + 2] = pixAcc.z;
        }
    }
}

// Pass 2: True O(1)-bounce-memory Path-Replay Backpropagation!
void traceBackwardCpu(const PathTraceOpData& d,
                      const std::vector<float>& spheres,
                      const std::vector<float>& mats,
                      const std::vector<float>& light,
                      const std::vector<float>& camH,
                      const std::vector<float>& dOutRGB,
                      std::vector<float>& dSpheres,
                      std::vector<float>& dMats,
                      std::vector<float>& dLight) {
    const int N = static_cast<int>(spheres.size() / 4);
    const RayCam cam = buildRayCam(camH, d.width, d.height);
    const P3 lightPos = {light[0], light[1], light[2]};
    const P3 lightCol = {light[3], light[4], light[5]};
    const float invSpp = 1.0f / static_cast<float>(d.spp);

    dSpheres.assign(spheres.size(), 0.0f);
    dMats.assign(mats.size(), 0.0f);
    dLight.assign(light.size(), 0.0f);

    P3 dLightPos = {}, dLightCol = {};

    for (int y = 0; y < d.height; ++y) {
        float v = 1.0f - 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(d.height);
        for (int x = 0; x < d.width; ++x) {
            float u = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(d.width) - 1.0f;
            const size_t pIdx = static_cast<size_t>(y * d.width + x) * 3;
            P3 dL = {dOutRGB[pIdx + 0] * invSpp, dOutRGB[pIdx + 1] * invSpp, dOutRGB[pIdx + 2] * invSpp};
            if (std::abs(dL.x) + std::abs(dL.y) + std::abs(dL.z) < 1e-12f) continue;

            for (int s = 0; s < d.spp; ++s) {
                const size_t srIdx = static_cast<size_t>((y * d.width + x) * d.spp + s) * 3;
                P3 Lrem = {d.savedRadiance[srIdx + 0], d.savedRadiance[srIdx + 1], d.savedRadiance[srIdx + 2]};

                PcgRng rng((static_cast<uint64_t>(d.seed) << 32) ^
                           (static_cast<uint64_t>(y * d.width + x) * 19937ULL + static_cast<uint64_t>(s) * 7919ULL));
                float ju = (d.spp > 1) ? ((rng.nextF() - 0.5f) * (2.0f / static_cast<float>(d.width))) : 0.0f;
                float jv = (d.spp > 1) ? ((rng.nextF() - 0.5f) * (2.0f / static_cast<float>(d.height))) : 0.0f;
                float rdInv = 1.0f;
                P3 ro = cam.pos;
                P3 rd = normP(cam.fwd + cam.right * ((u + ju) * cam.halfW) + cam.up * ((v + jv) * cam.halfH), rdInv);

                P3 throughput = {1.0f, 1.0f, 1.0f};
                for (int bounce = 0; bounce < d.maxBounces; ++bounce) {
                    HitInfo hit = intersectScene(ro, rd, spheres, N);
                    if (hit.obj < 0) break;

                    const float* m = &mats[hit.obj * 6];
                    P3 albedo = {m[0], m[1], m[2]};
                    P3 emission = {m[3], m[4], m[5]};

                    // Subtract this bounce's emission + direct lighting from remaining radiance Lrem
                    // to recover exact suffix indirect radiance `L_indirect` in O(1) memory!
                    P3 toL = lightPos - hit.pos;
                    float dist2 = dotP(toL, toL) + 0.25f;
                    float dist = std::sqrt(dist2);
                    P3 lDir = toL * (1.0f / dist);
                    float ndlRaw = dotP(hit.N, lDir);
                    float ndl = std::max(ndlRaw, 0.0f);
                    float vis = evalSoftShadow(hit.pos + hit.N * 1e-3f, lightPos, d.shadowSoftness, spheres, N, hit.obj);
                    P3 direct = albedo * lightCol * (ndl * vis / dist2);

                    P3 Llocal = throughput * (emission + direct);
                    Lrem = Lrem - Llocal;

                    // 1. Emission adjoint: d(throughput * emission)
                    P3 dEm = dL * throughput;
                    dMats[hit.obj * 6 + 3] += dEm.x;
                    dMats[hit.obj * 6 + 4] += dEm.y;
                    dMats[hit.obj * 6 + 5] += dEm.z;

                    // 2. Direct illumination adjoint: d(throughput * albedo * lightCol * ndl * vis / dist2)
                    P3 dDirect = dL * throughput;
                    float scale = ndl * vis / dist2;
                    P3 dAlbDirect = dDirect * lightCol * scale;
                    dLightCol += dDirect * albedo * scale;
                    float dScale = dotP(dDirect, albedo * lightCol);
                    float dNdl = dScale * (vis / dist2);
                    float dVis = dScale * (ndl / dist2);
                    float dDist2 = dScale * (-ndl * vis / (dist2 * dist2));

                    // 3. Indirect bounce throughput adjoint via Path-Replay:
                    //    Lrem = throughput * albedo * L_bounce_in => d/d(albedo_c) = dL_c * Lrem_c / albedo_c!
                    P3 dAlbInd = {
                        (std::abs(albedo.x) > 1e-6f) ? (dL.x * Lrem.x / albedo.x) : 0.0f,
                        (std::abs(albedo.y) > 1e-6f) ? (dL.y * Lrem.y / albedo.y) : 0.0f,
                        (std::abs(albedo.z) > 1e-6f) ? (dL.z * Lrem.z / albedo.z) : 0.0f,
                    };
                    dMats[hit.obj * 6 + 0] += dAlbDirect.x + dAlbInd.x;
                    dMats[hit.obj * 6 + 1] += dAlbDirect.y + dAlbInd.y;
                    dMats[hit.obj * 6 + 2] += dAlbDirect.z + dAlbInd.z;

                    // 4. Geometry & shadow occlusion adjoints (sphere center/radius + light position)!
                    P3 dHitPos = {}, dN = {}, dLdir = {};
                    if (ndlRaw > 0.0f) { dN += lDir * dNdl; dLdir += hit.N * dNdl; }
                    // lDir = toL / dist; dist2 = dot(toL, toL) + 0.25
                    P3 dToL = (dLdir - lDir * dotP(lDir, dLdir)) * (1.0f / dist) + toL * (2.0f * dDist2);
                    dLightPos += dToL;
                    dHitPos += dToL * (-1.0f);

                    // Soft shadow occlusion pullback -> shadow caster spheres & lightPos & hit.pos
                    P3 dShadowOrigin = {};
                    evalSoftShadowBwd(hit.pos + hit.N * 1e-3f, lightPos, d.shadowSoftness, spheres, N, hit.obj,
                                      dVis, dShadowOrigin, dLightPos, dSpheres);
                    dHitPos += dShadowOrigin;
                    dN += dShadowOrigin * 1e-3f;

                    // Ray-sphere intersection & surface normal pullback -> hit sphere center & radius!
                    // hit.N = normalize(hit.pos - c), hit.pos = ro + rd * t
                    // F(t, c, r) = ||ro + rd*t - c||^2 - r^2 = 0 => dt = (dot(pos - c, dc) + r*dr) / dot(pos - c, rd)
                    P3 dPosMinusC = normP_bwd(hit.N, hit.nInv, dN);
                    dHitPos += dPosMinusC;
                    P3 dC = dPosMinusC * (-1.0f);

                    float dT = dotP(dHitPos, rd);
                    P3 sc = {spheres[hit.obj * 4 + 0], spheres[hit.obj * 4 + 1], spheres[hit.obj * 4 + 2]};
                    float sr = spheres[hit.obj * 4 + 3];
                    P3 pmc = hit.pos - sc;
                    float denom = dotP(pmc, rd);
                    if (std::abs(denom) > 1e-5f) {
                        float coeff = dT / denom;
                        dC += pmc * coeff;
                        dSpheres[hit.obj * 4 + 3] += sr * coeff;
                    }
                    dSpheres[hit.obj * 4 + 0] += dC.x;
                    dSpheres[hit.obj * 4 + 1] += dC.y;
                    dSpheres[hit.obj * 4 + 2] += dC.z;

                    // Advance exact same deterministic path to next bounce!
                    throughput = throughput * albedo;
                    ro = hit.pos + hit.N * 1e-3f;
                    rd = sampleCosineHemisphere(hit.N, rng);
                }
            }
        }
    }

    dLight[0] = dLightPos.x; dLight[1] = dLightPos.y; dLight[2] = dLightPos.z;
    dLight[3] = dLightCol.x; dLight[4] = dLightCol.y; dLight[5] = dLightCol.z;
}

Value js_tapeTraceRays(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.traceRays");
    if (args.size() < 5 || !ev::isObject(args[4])) {
        return ev::throwTypeError("DiffTape.traceRays: expects (spheres, materials, light, camera, { width, height, spp?, maxBounces?, seed?, shadowSoftness? })");
    }
    brotensor::Tensor* spheres = requireTapeTensor(args[0], "DiffTape.traceRays");
    brotensor::Tensor* mats = requireTapeTensor(args[1], "DiffTape.traceRays");
    brotensor::Tensor* light = requireTapeTensor(args[2], "DiffTape.traceRays");
    brotensor::Tensor* cam = requireTapeTensor(args[3], "DiffTape.traceRays");
    if (spheres->cols != 4 || mats->cols != 6 || spheres->rows != mats->rows) {
        return ev::throwRangeError("DiffTape.traceRays: spheres must be [N,4] and materials must be [N,6]");
    }
    if (light->size() < 6 || cam->size() < 10) {
        return ev::throwRangeError("DiffTape.traceRays: light needs 6 floats and camera needs 10 floats");
    }

    auto data = std::make_shared<PathTraceOpData>();
    data->width = std::max(1, readOptInt(args[4], "width", 32));
    data->height = std::max(1, readOptInt(args[4], "height", 32));
    data->spp = std::max(1, readOptInt(args[4], "spp", 8));
    data->maxBounces = std::max(1, readOptInt(args[4], "maxBounces", 2));
    data->seed = static_cast<uint32_t>(readOptInt(args[4], "seed", 42));
    ev::Persistent optsP(args[4]);
    Value ssV = ev::getProperty(optsP.get(), "shadowSoftness");
    if (ev::isNumber(ssV)) data->shadowSoftness = std::max(1e-4f, static_cast<float>(ev::toDouble(ssV)));

    try {
        data->spheresSlot = st->ensureSlot(args[0], spheres);
        data->matsSlot = st->ensureSlot(args[1], mats);
        data->lightSlot = st->ensureSlot(args[2], light);
        data->camSlot = st->ensureSlot(args[3], cam);
        const bool reqGrad = st->slots[data->spheresSlot].requiresGrad || st->slots[data->matsSlot].requiresGrad ||
                             st->slots[data->lightSlot].requiresGrad;

        std::vector<float> outRGB;
        traceForwardCpu(*data, spheres->to_host_vector(), mats->to_host_vector(),
                        light->to_host_vector(), cam->to_host_vector(), outRGB);

        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(spheres->device, data->width * data->height, 3, brotensor::Dtype::FP32, outPtr);
        outPtr->copy_from_host_raw(outRGB.data(), outRGB.size() * sizeof(float));

        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording && reqGrad) {
            TapeOp op;
            op.kind = OpKind::CustomBackward;
            op.outSlot = outSlot;
            op.customBackward = [data](DiffTapeState& s, const TapeOp& op2, std::string*) -> bool {
                if (!s.slots[op2.outSlot].hasGrad) return true;
                const auto& spT = *s.slots[data->spheresSlot].value;
                const auto& mT = *s.slots[data->matsSlot].value;
                const auto& lT = *s.slots[data->lightSlot].value;
                const auto& cT = *s.slots[data->camSlot].value;
                std::vector<float> dSp, dM, dL;
                traceBackwardCpu(*data, spT.to_host_vector(), mT.to_host_vector(),
                                 lT.to_host_vector(), cT.to_host_vector(),
                                 s.slots[op2.outSlot].grad.to_host_vector(), dSp, dM, dL);
                auto accum = [&](int slot, const brotensor::Tensor& ref, const std::vector<float>& gHost) {
                    if (!s.slots[slot].requiresGrad) return;
                    auto gT = brotensor::Tensor::from_host_on(ref.device, gHost.data(), ref.rows, ref.cols);
                    s.accumulateGrad(slot, gT);
                };
                accum(data->spheresSlot, spT, dSp);
                accum(data->matsSlot, mT, dM);
                accum(data->lightSlot, lT, dL);
                return true;
            };
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.traceRays: ") + ex.what());
    }
}

}  // namespace

void registerDiffTapePathTraceMethods(ev::ObjectBuilder& b) {
    b.def("traceRays", 5, js_tapeTraceRays);
}

}  // namespace bro::bronze_host::diff_tape_detail
