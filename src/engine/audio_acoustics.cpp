#include "engine/audio_acoustics.h"
#include "engine/audio_dynamics_bridge.h"
#include "engine/audio_emitter_manager.h"
#include "engine/scene_audio_sync.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"

#include <broaudio/engine.h>
#include <broaudio/spatial/spatial_chain.h>
#include <bromath/mat.h>
#include <bromath/vec.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace bro::engine {

namespace {

inline float dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline void cross3(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

inline float norm3(float v[3]) {
    const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len > 1e-6f) {
        v[0] /= len;
        v[1] /= len;
        v[2] /= len;
    }
    return len;
}

bool isGlassLikeName(const std::string& name) {
    if (name.empty()) return false;
    std::string lower;
    lower.reserve(name.size());
    for (char c : name) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return lower.find("glass") != std::string::npos ||
           lower.find("window") != std::string::npos ||
           lower.find("pane") != std::string::npos ||
           lower.find("glazing") != std::string::npos ||
           lower.find("skylight") != std::string::npos;
}

float materialTransmission(const std::string& name, float alpha) {
    if (alpha < 0.92f || isGlassLikeName(name)) return 0.45f;
    return 0.0f;
}

bool raycastAabbSlab(const bromath::Vec3& o, const bromath::Vec3& d,
                     const bromath::Vec3& bmin, const bromath::Vec3& bmax,
                     float maxDist, float& outDist, bromath::Vec3& outNormal) {
    float tmin = 0.0f;
    float tmax = maxDist;
    int hitAxis = -1;
    float hitSign = 1.0f;
    const float org[3] = {o.x, o.y, o.z};
    const float dir[3] = {d.x, d.y, d.z};
    const float mn[3] = {bmin.x, bmin.y, bmin.z};
    const float mx[3] = {bmax.x, bmax.y, bmax.z};
    for (int a = 0; a < 3; ++a) {
        if (std::fabs(dir[a]) < 1e-7f) {
            if (org[a] < mn[a] || org[a] > mx[a]) return false;
        } else {
            const float inv = 1.0f / dir[a];
            float t1 = (mn[a] - org[a]) * inv;
            float t2 = (mx[a] - org[a]) * inv;
            float s = -1.0f;
            if (t1 > t2) {
                std::swap(t1, t2);
                s = 1.0f;
            }
            if (t1 > tmin) {
                tmin = t1;
                hitAxis = a;
                hitSign = s;
            }
            tmax = std::min(tmax, t2);
            if (tmin > tmax) return false;
        }
    }
    if (tmin <= 1e-3f || tmin >= maxDist) return false;
    outDist = tmin;
    outNormal = {0.0f, 0.0f, 0.0f};
    if (hitAxis == 0) outNormal.x = hitSign;
    else if (hitAxis == 1) outNormal.y = hitSign;
    else if (hitAxis == 2) outNormal.z = hitSign;
    else outNormal.y = 1.0f;
    return true;
}

void raycastSceneNode(scene::SceneNode* node,
                      const bromath::Vec3& o,
                      const bromath::Vec3& d,
                      float& bestDist,
                      float bestNormal[3],
                      float& bestTransmission,
                      bool& anyHit) {
    if (!node || !node->visible()) return;
    if (node->type() == scene::SceneNode::Type::Mesh) {
        auto* meshNode = static_cast<scene::MeshNode*>(node);
        if (meshNode->drawMode() == scene::MeshNode::DrawMode::Triangles &&
            !meshNode->mesh().positions.empty()) {
            const bromath::Mat4& wm = meshNode->worldMatrix();
            const bromath::Mat4 inv = bromath::minverse(wm);
            const bromath::Vec3 localO = bromath::mtransformPoint(inv, o);
            bromath::Vec3 localD = bromath::mtransformDir(inv, d);
            const float localLen = bromath::vlen(localD);
            if (localLen > 1e-5f) {
                localD = localD * (1.0f / localLen);
                const float localMax = bestDist * localLen;
                const bromesh::RayHit hit = meshNode->bvh().raycast(meshNode->mesh(), &localO.x, &localD.x, localMax);
                if (hit.hit) {
                    const float worldDist = hit.distance / localLen;
                    if (worldDist > 1e-3f && worldDist < bestDist) {
                        bestDist = worldDist;
                        bromath::Vec3 wn = bromath::mtransformDir(wm, {hit.normal[0], hit.normal[1], hit.normal[2]});
                        const float nlen = bromath::vlen(wn);
                        if (nlen > 1e-5f) wn = wn * (1.0f / nlen);
                        bestNormal[0] = wn.x;
                        bestNormal[1] = wn.y;
                        bestNormal[2] = wn.z;
                        bestTransmission = materialTransmission(meshNode->name(), meshNode->color()[3]);
                        anyHit = true;
                    }
                }
            }
        }
    } else if (node->type() == scene::SceneNode::Type::InstancedMesh) {
        auto* im = static_cast<scene::InstancedMeshNode*>(node);
        if (!im->mesh().positions.empty() && im->instanceCount() > 0 && !im->instanceData().empty()) {
            const size_t nInst = std::min<size_t>(im->instanceCount(), 512);
            const bromath::Mat4& parentWm = im->worldMatrix();
            const bromath::AABB3& lb = im->localBounds();
            const bromesh::MeshBVH& bvh = im->bvh();
            const float baseTrans = materialTransmission(im->name(), im->color()[3]);
            for (size_t i = 0; i < nInst; ++i) {
                float rec[16];
                if (!im->instanceRecord(i, rec)) continue;
                bromath::Mat4 instLocal = bromath::midentity();
                instLocal.at(0, 0) = rec[0]; instLocal.at(0, 1) = rec[1]; instLocal.at(0, 2) = rec[2];  instLocal.at(0, 3) = rec[3];
                instLocal.at(1, 0) = rec[4]; instLocal.at(1, 1) = rec[5]; instLocal.at(1, 2) = rec[6];  instLocal.at(1, 3) = rec[7];
                instLocal.at(2, 0) = rec[8]; instLocal.at(2, 1) = rec[9]; instLocal.at(2, 2) = rec[10]; instLocal.at(2, 3) = rec[11];
                const bromath::Mat4 wm = bromath::mmul(parentWm, instLocal);
                const bromath::Mat4 inv = bromath::minverse(wm);
                const bromath::Vec3 localO = bromath::mtransformPoint(inv, o);
                bromath::Vec3 localD = bromath::mtransformDir(inv, d);
                const float localLen = bromath::vlen(localD);
                if (localLen <= 1e-5f) continue;
                localD = localD * (1.0f / localLen);
                const float localMax = bestDist * localLen;
                float slabT = 0.0f;
                bromath::Vec3 slabN{};
                if (!bromath::aisEmpty(lb)) {
                    // Quick AABB reject (also allow rays originating inside the local box).
                    const bool inside = localO.x >= lb.min.x && localO.x <= lb.max.x &&
                                        localO.y >= lb.min.y && localO.y <= lb.max.y &&
                                        localO.z >= lb.min.z && localO.z <= lb.max.z;
                    if (!inside && !raycastAabbSlab(localO, localD, lb.min, lb.max, localMax, slabT, slabN)) {
                        continue;
                    }
                }
                const bromesh::RayHit hit = bvh.raycast(im->mesh(), &localO.x, &localD.x, localMax);
                if (hit.hit) {
                    const float worldDist = hit.distance / localLen;
                    if (worldDist > 1e-3f && worldDist < bestDist) {
                        bestDist = worldDist;
                        bromath::Vec3 wn = bromath::mtransformDir(wm, {hit.normal[0], hit.normal[1], hit.normal[2]});
                        const float nlen = bromath::vlen(wn);
                        if (nlen > 1e-5f) wn = wn * (1.0f / nlen);
                        bestNormal[0] = wn.x;
                        bestNormal[1] = wn.y;
                        bestNormal[2] = wn.z;
                        bestTransmission = std::max(baseTrans, rec[15] < 0.92f ? 0.45f : 0.0f);
                        anyHit = true;
                    }
                }
            }
        }
    } else if (node->type() == scene::SceneNode::Type::VoxelWorld) {
        auto* vw = static_cast<scene::VoxelWorldNode*>(node);
        scene::VoxelWorldNode::VoxelRayHit vh;
        if (vw->raycast(o, d, bestDist, vh) && vh.distance > 1e-3f && vh.distance < bestDist) {
            bestDist = vh.distance;
            bestNormal[0] = vh.normal[0];
            bestNormal[1] = vh.normal[1];
            bestNormal[2] = vh.normal[2];
            bestTransmission = vh.transmission;
            anyHit = true;
        }
    } else if (node->type() == scene::SceneNode::Type::GaussianSplat) {
        auto* sn = static_cast<scene::GaussianSplatNode*>(node);
        if (sn->raytraceProxy() && !sn->proxyMesh().empty()) {
            const bromath::Mat4& wm = sn->worldMatrix();
            const bromath::Mat4 inv = bromath::minverse(wm);
            const bromath::Vec3 lo = bromath::mtransformPoint(inv, o);
            bromath::Vec3 ld = bromath::mtransformDir(inv, d);
            const float ldLen = bromath::vlen(ld);
            if (ldLen > 1e-6f) {
                ld = ld * (1.0f / ldLen);
                const auto hit = sn->proxyBvh().raycast(sn->proxyMesh(), &lo.x, &ld.x, bestDist * ldLen);
                if (hit.hit && hit.distance / ldLen > 1e-3f && hit.distance / ldLen < bestDist) {
                    bestDist = hit.distance / ldLen;
                    bromath::Vec3 wn = bromath::mtransformDir(wm, {hit.normal[0], hit.normal[1], hit.normal[2]});
                    const float nlen = bromath::vlen(wn);
                    if (nlen > 1e-5f) wn = wn * (1.0f / nlen);
                    bestNormal[0] = wn.x; bestNormal[1] = wn.y; bestNormal[2] = wn.z;
                    bestTransmission = 0.0f;
                    anyHit = true;
                }
            }
        }
    }
    for (auto* child : node->children()) {
        raycastSceneNode(child, o, d, bestDist, bestNormal, bestTransmission, anyHit);
    }
}

} // namespace

void WorldAcoustics::setOccupancyGrid(const AcousticOccupancyGrid& grid) {
    if (grid.valid()) grid_ = grid;
    else grid_ = AcousticOccupancyGrid{};
}

void WorldAcoustics::clearOccupancyGrid() {
    grid_ = AcousticOccupancyGrid{};
}

void WorldAcoustics::reset() {
    emitterState_.clear();
    playbackState_.clear();
    rrCursor_ = 0;
    smoothedReverbSend_ = 0.06f;
    envInitialized_ = false;
    gpuEnvReady_ = false;
    gpuTargetHits_.clear();
    pendingGpuBatches_.clear();
    stats_ = AcousticsStats{};
}

AcousticRayHit WorldAcoustics::raycastOccupancy(const float origin[3], const float dir[3], float maxDist) const {
    AcousticRayHit out;
    if (!grid_.valid() || !(maxDist > 0.0f)) return out;

    const float cs = grid_.cellSize;
    const float minB[3] = {grid_.origin[0], grid_.origin[1], grid_.origin[2]};
    const float maxB[3] = {
        grid_.origin[0] + grid_.dims[0] * cs,
        grid_.origin[1] + grid_.dims[1] * cs,
        grid_.origin[2] + grid_.dims[2] * cs,
    };

    // Ray-AABB slab clip to grid bounds.
    float tMin = 0.0f, tMax = maxDist;
    int enterAxis = -1;
    for (int a = 0; a < 3; ++a) {
        if (std::fabs(dir[a]) < 1e-7f) {
            if (origin[a] < minB[a] || origin[a] > maxB[a]) return out;
        } else {
            const float inv = 1.0f / dir[a];
            float t1 = (minB[a] - origin[a]) * inv;
            float t2 = (maxB[a] - origin[a]) * inv;
            if (t1 > t2) std::swap(t1, t2);
            if (t1 > tMin) { tMin = t1; enterAxis = a; }
            tMax = std::min(tMax, t2);
            if (tMin > tMax) return out;
        }
    }

    const float tStart = std::max(0.0f, tMin) + 1e-4f;
    if (tStart >= tMax) return out;

    int ix = static_cast<int>(std::floor((origin[0] + dir[0] * tStart - minB[0]) / cs));
    int iy = static_cast<int>(std::floor((origin[1] + dir[1] * tStart - minB[1]) / cs));
    int iz = static_cast<int>(std::floor((origin[2] + dir[2] * tStart - minB[2]) / cs));
    ix = std::clamp(ix, 0, grid_.dims[0] - 1);
    iy = std::clamp(iy, 0, grid_.dims[1] - 1);
    iz = std::clamp(iz, 0, grid_.dims[2] - 1);

    int step[3];
    float tNext[3], tDelta[3];
    const int idx0[3] = {ix, iy, iz};
    for (int a = 0; a < 3; ++a) {
        if (dir[a] > 1e-7f) {
            step[a] = 1;
            tDelta[a] = cs / dir[a];
            const float nextB = minB[a] + (idx0[a] + 1) * cs;
            tNext[a] = (nextB - origin[a]) / dir[a];
        } else if (dir[a] < -1e-7f) {
            step[a] = -1;
            tDelta[a] = -cs / dir[a];
            const float nextB = minB[a] + idx0[a] * cs;
            tNext[a] = (nextB - origin[a]) / dir[a];
        } else {
            step[a] = 0;
            tDelta[a] = std::numeric_limits<float>::infinity();
            tNext[a] = std::numeric_limits<float>::infinity();
        }
    }

    int cur[3] = {ix, iy, iz};
    float tCur = tStart;
    int lastAxis = enterAxis >= 0 ? enterAxis : 1;
    const int maxSteps = grid_.dims[0] + grid_.dims[1] + grid_.dims[2] + 4;
    for (int s = 0; s < maxSteps; ++s) {
        const size_t flat = (static_cast<size_t>(cur[2]) * grid_.dims[1] + cur[1]) * grid_.dims[0] + cur[0];
        if (grid_.cells[flat] != 0) {
            out.hit = true;
            out.distance = tCur;
            out.normal[0] = out.normal[1] = out.normal[2] = 0.0f;
            out.normal[lastAxis] = dir[lastAxis] > 0.0f ? -1.0f : 1.0f;
            return out;
        }
        if (tNext[0] <= tNext[1] && tNext[0] <= tNext[2]) {
            tCur = tNext[0]; tNext[0] += tDelta[0]; cur[0] += step[0]; lastAxis = 0;
        } else if (tNext[1] <= tNext[2]) {
            tCur = tNext[1]; tNext[1] += tDelta[1]; cur[1] += step[1]; lastAxis = 1;
        } else {
            tCur = tNext[2]; tNext[2] += tDelta[2]; cur[2] += step[2]; lastAxis = 2;
        }
        if (tCur > tMax) break;
        if (cur[0] < 0 || cur[0] >= grid_.dims[0] ||
            cur[1] < 0 || cur[1] >= grid_.dims[1] ||
            cur[2] < 0 || cur[2] >= grid_.dims[2]) {
            break;
        }
    }
    return out;
}

AcousticRayHit WorldAcoustics::raycast(const WorldAudio& worldAudio,
                                       const float origin[3],
                                       const float dir[3],
                                       float maxDist) const {
    AcousticRayHit best;
    best.distance = maxDist;

    // 1. Active / bound SceneGraph mesh BVHs, instanced meshes, and VoxelWorld OBBs.
    if (scene::SceneGraph* g = SceneAudioSync::activeSceneGraph()) {
        if (g->root()) {
            raycastSceneNode(g->root(), {origin[0], origin[1], origin[2]},
                             {dir[0], dir[1], dir[2]}, best.distance, best.normal, best.transmission, best.hit);
        }
    }

    // 2. Bound dynamics::World bodies & Structures.
    for (dynamics::World* w : worldAudio.dynamicsBridge().boundWorlds()) {
        const auto h = w->raycast(origin, dir, best.distance, ~0u);
        if (h.hit && h.distance > 1e-3f && h.distance < best.distance) {
            best.hit = true;
            best.distance = h.distance;
            best.normal[0] = h.normal[0];
            best.normal[1] = h.normal[1];
            best.normal[2] = h.normal[2];
            best.transmission = 0.0f;
        }
    }

    // 3. Optional coarse 3D occupancy grid (GPU sims).
    if (grid_.valid()) {
        const auto gh = raycastOccupancy(origin, dir, best.distance);
        if (gh.hit && gh.distance > 1e-3f && gh.distance < best.distance) {
            best = gh;
        }
    }

    return best;
}

AcousticRayHit WorldAcoustics::raycastDynAndOcc(const WorldAudio& worldAudio,
                                                const float origin[3],
                                                const float dir[3],
                                                float maxDist) const {
    AcousticRayHit best;
    best.distance = maxDist;

    for (dynamics::World* w : worldAudio.dynamicsBridge().boundWorlds()) {
        const auto h = w->raycast(origin, dir, best.distance, ~0u);
        if (h.hit && h.distance > 1e-3f && h.distance < best.distance) {
            best.hit = true;
            best.distance = h.distance;
            best.normal[0] = h.normal[0];
            best.normal[1] = h.normal[1];
            best.normal[2] = h.normal[2];
            best.transmission = 0.0f;
        }
    }
    if (grid_.valid()) {
        const auto gh = raycastOccupancy(origin, dir, best.distance);
        if (gh.hit && gh.distance > 1e-3f && gh.distance < best.distance) {
            best = gh;
        }
    }
    return best;
}

void WorldAcoustics::pollGpuAcoustics() {
    scene::SceneGraph* g = SceneAudioSync::activeSceneGraph();
    if (!g || !g->renderer().hasGpuRayWorld()) {
        gpuEnvReady_ = false;
        gpuTargetHits_.clear();
        pendingGpuBatches_.clear();
        return;
    }
    uint64_t doneBatchId = 0;
    std::vector<scene::RtRayQueryHit> hits;
    if (!g->renderer().pollAsyncRays(doneBatchId, hits)) return;

    auto it = std::find_if(pendingGpuBatches_.begin(), pendingGpuBatches_.end(),
                           [doneBatchId](const PendingGpuBatch& b) { return b.batchId == doneBatchId; });
    if (it == pendingGpuBatches_.end()) return;

    auto toAcoustic = [](const scene::RtRayQueryHit& rh) -> AcousticRayHit {
        AcousticRayHit out;
        if (rh.hit && rh.distance > 1e-3f) {
            out.hit = true;
            out.distance = rh.distance;
            out.normal[0] = rh.normal[0];
            out.normal[1] = rh.normal[1];
            out.normal[2] = rh.normal[2];
            out.transmission = rh.transmission;
        }
        return out;
    };

    if (hits.size() >= 8) {
        for (int i = 0; i < 8; ++i) gpuEnvHits_[static_cast<size_t>(i)] = toAcoustic(hits[static_cast<size_t>(i)]);
        gpuEnvReady_ = true;
    }
    for (const PendingGpuTarget& pt : it->targets) {
        if (pt.rayOffset + 26 > static_cast<int>(hits.size())) continue;
        GpuTargetCache& c = gpuTargetHits_[pt.key];
        for (int r = 0; r < 4; ++r) c.aperture[r] = toAcoustic(hits[static_cast<size_t>(pt.rayOffset + r)]);
        for (int r = 0; r < 16; ++r) c.bypass[r] = toAcoustic(hits[static_cast<size_t>(pt.rayOffset + 4 + r)]);
        for (int r = 0; r < 6; ++r) c.refl[r] = toAcoustic(hits[static_cast<size_t>(pt.rayOffset + 20 + r)]);
        std::memcpy(c.apexes, pt.apexes, sizeof(c.apexes));
        std::memcpy(c.lPos, pt.lPos, sizeof(c.lPos));
        std::memcpy(c.pos, pt.pos, sizeof(c.pos));
        c.dist = pt.dist;
        c.margin = pt.margin;
        c.valid = true;
    }
    pendingGpuBatches_.erase(
        std::remove_if(pendingGpuBatches_.begin(), pendingGpuBatches_.end(),
                       [doneBatchId](const PendingGpuBatch& b) { return b.batchId <= doneBatchId; }),
        pendingGpuBatches_.end());
}

void WorldAcoustics::queueGpuAcoustics(const WorldAudio& worldAudio, broaudio::Engine* audio,
                                       const float lPos[3], float maxR) {
    scene::SceneGraph* g = SceneAudioSync::activeSceneGraph();
    if (!g || !g->renderer().hasGpuRayWorld()) return;

    static constexpr float kEnvDirs[8][3] = {
        {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, -1.0f}, {0.70710678f, 0.0f, 0.70710678f},
        {-0.70710678f, 0.0f, 0.70710678f}, {0.70710678f, 0.0f, -0.70710678f},
    };
    static constexpr float kReflDirs[6][3] = {
        {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f},
        {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -1.0f},
    };

    std::vector<scene::RtRayQueryDesc> rays;
    rays.reserve(256);
    auto pushRay = [&](const float o[3], const float d[3], float tmax) {
        scene::RtRayQueryDesc r;
        r.origin[0] = o[0]; r.origin[1] = o[1]; r.origin[2] = o[2];
        r.dir[0] = d[0]; r.dir[1] = d[1]; r.dir[2] = d[2];
        r.tmin = 1e-3f;
        r.tmax = tmax > 1e-3f ? tmax : 0.0f;
        rays.push_back(r);
    };

    for (int i = 0; i < 8; ++i) pushRay(lPos, kEnvDirs[i], i == 0 ? 30.0f : 45.0f);

    PendingGpuBatch batch;
    auto addTarget = [&](uint64_t key, const float pos[3], float sizeMetres) {
        if (batch.targets.size() >= 8) return;
        PendingGpuTarget pt;
        pt.key = key;
        pt.rayOffset = static_cast<int>(rays.size());
        std::memcpy(pt.lPos, lPos, sizeof(pt.lPos));
        std::memcpy(pt.pos, pos, sizeof(pt.pos));

        float toEmit[3] = {pos[0] - lPos[0], pos[1] - lPos[1], pos[2] - lPos[2]};
        const float dist = norm3(toEmit);
        pt.dist = dist;
        const float margin = std::clamp(0.35f * sizeMetres + 0.08f, 0.08f, std::min(1.5f, dist * 0.35f));
        pt.margin = margin;

        float refUp[3] = {0.0f, 1.0f, 0.0f};
        if (std::fabs(dot3(toEmit, refUp)) > 0.92f) { refUp[0] = 1.0f; refUp[1] = 0.0f; }
        float tangU[3], tangV[3];
        cross3(toEmit, refUp, tangU); norm3(tangU);
        cross3(tangU, toEmit, tangV); norm3(tangV);

        const float ap = std::clamp(0.45f * sizeMetres, 0.15f, 1.8f);
        const float offsets[4][2] = {{0.0f, 0.0f}, {ap, 0.0f}, {-0.5f * ap, 0.866f * ap}, {-0.5f * ap, -0.866f * ap}};
        for (int r = 0; r < 4; ++r) {
            float aim[3] = {
                pos[0] + tangU[0] * offsets[r][0] + tangV[0] * offsets[r][1] - lPos[0],
                pos[1] + tangU[1] * offsets[r][0] + tangV[1] * offsets[r][1] - lPos[1],
                pos[2] + tangU[2] * offsets[r][0] + tangV[2] * offsets[r][1] - lPos[2],
            };
            const float rDist = norm3(aim);
            pushRay(lPos, aim, dist > 0.25f ? (rDist - margin) : 0.0f);
        }

        // 8 bypass diffraction apexes at mid-distance (4 near +-1.4m, 4 wider +-3.4m / overhead)
        const float mid[3] = {
            lPos[0] + toEmit[0] * (dist * 0.5f),
            lPos[1] + toEmit[1] * (dist * 0.5f),
            lPos[2] + toEmit[2] * (dist * 0.5f),
        };
        const float apx[8][3] = {
            {mid[0] + tangU[0] *  1.4f, mid[1] + tangU[1] *  1.4f, mid[2] + tangU[2] *  1.4f},
            {mid[0] + tangU[0] * -1.4f, mid[1] + tangU[1] * -1.4f, mid[2] + tangU[2] * -1.4f},
            {mid[0] + tangV[0] *  1.4f, mid[1] + tangV[1] *  1.4f, mid[2] + tangV[2] *  1.4f},
            {mid[0] + tangV[0] * -1.4f, mid[1] + tangV[1] * -1.4f, mid[2] + tangV[2] * -1.4f},
            {mid[0] + tangU[0] *  3.4f, mid[1] + tangU[1] *  3.4f, mid[2] + tangU[2] *  3.4f},
            {mid[0] + tangU[0] * -3.4f, mid[1] + tangU[1] * -3.4f, mid[2] + tangU[2] * -3.4f},
            {mid[0] + tangV[0] *  3.4f, mid[1] + tangV[1] *  3.4f, mid[2] + tangV[2] *  3.4f},
            {mid[0],                    mid[1] + 2.6f,             mid[2]},
        };
        std::memcpy(pt.apexes, apx, sizeof(pt.apexes));
        for (int pi = 0; pi < 8; ++pi) {
            float d1[3] = {apx[pi][0] - lPos[0], apx[pi][1] - lPos[1], apx[pi][2] - lPos[2]};
            const float dLA = norm3(d1);
            pushRay(lPos, d1, dist > 0.25f && dLA > 0.15f ? dLA : 0.0f);
            float d2[3] = {pos[0] - apx[pi][0], pos[1] - apx[pi][1], pos[2] - apx[pi][2]};
            const float dAS = norm3(d2);
            pushRay(apx[pi], d2, dist > 0.25f && dAS > margin + 0.08f ? (dAS - margin) : 0.0f);
        }
        for (int p = 0; p < 6; ++p) pushRay(pos, kReflDirs[p], maxR);
        batch.targets.push_back(pt);
    };

    const auto targets = worldAudio.voicedTargets();
    std::unordered_set<int> owned;
    for (const auto& t : targets) {
        owned.insert(t.playbackId);
        addTarget(static_cast<uint64_t>(t.emitterId), t.pos, t.sizeMetres);
    }
    if (audio) {
        for (const auto& pb : audio->activeSpatialPlaybacks()) {
            if (!pb.playing || owned.count(pb.instanceId) > 0 || SceneAudioSync::isPlaybackAttached(pb.instanceId)) {
                continue;
            }
            addTarget(0x8000000000000000ull | static_cast<uint64_t>(static_cast<uint32_t>(pb.instanceId)),
                      pb.pos, 0.6f);
        }
    }
    const uint64_t bid = g->renderer().queueAsyncRays(rays, 1u);
    if (bid != 0) {
        batch.batchId = bid;
        if (pendingGpuBatches_.size() >= 6) pendingGpuBatches_.erase(pendingGpuBatches_.begin());
        pendingGpuBatches_.push_back(std::move(batch));
    }
}

void WorldAcoustics::updateEnvironment(const WorldAudio& worldAudio, float dtSec, int& raysUsed) {
    float lPos[3], lFwd[3], lUp[3];
    worldAudio.listenerPose(lPos, lFwd, lUp);

    // 8 probes: sky (+Y), 6 horizontal directions, and ground (-Y).
    static constexpr float kDirs[8][3] = {
        {0.0f, 1.0f, 0.0f},
        {1.0f, 0.0f, 0.0f},
        {-1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, -1.0f},
        {0.70710678f, 0.0f, 0.70710678f},
        {-0.70710678f, 0.0f, 0.70710678f},
        {0.70710678f, 0.0f, -0.70710678f},
    };
    auto envRay = [&](int idx, float maxD) -> AcousticRayHit {
        if (gpuEnvReady_) {
            AcousticRayHit best = gpuEnvHits_[static_cast<size_t>(idx)];
            const float cap = best.hit ? std::min(best.distance, maxD) : maxD;
            const auto extra = raycastDynAndOcc(worldAudio, lPos, kDirs[idx], cap);
            if (extra.hit && (!best.hit || extra.distance < best.distance)) best = extra;
            return best;
        }
        return raycast(worldAudio, lPos, kDirs[idx], maxD);
    };
    const auto sky = envRay(0, 30.0f);
    ++raysUsed;
    int nearWalls = 0;
    int closeWalls = 0;
    int cardinalClose = 0;
    for (int i = 1; i < 8; ++i) {
        const auto h = envRay(i, 45.0f);
        ++raysUsed;
        if (h.hit && h.distance < 25.0f) ++nearWalls;
        if (h.hit && h.distance < 18.0f) {
            ++closeWalls;
            if (i <= 4) ++cardinalClose;
        }
    }

    AcousticEnvironment env = AcousticEnvironment::Open;
    float targetSend = 0.06f;
    float roofShelter = 0.0f;
    if (sky.hit && sky.distance < 14.0f) {
        roofShelter = std::clamp(1.0f - sky.distance / 14.0f, 0.2f, 1.0f);
        if (cardinalClose >= 3) {
            env = AcousticEnvironment::Interior;
            targetSend = 0.55f;
        } else {
            env = AcousticEnvironment::Canopy;
            targetSend = 0.20f + 0.08f * static_cast<float>(cardinalClose);
        }
    } else if (nearWalls >= 2) {
        env = AcousticEnvironment::StreetCanyon;
        targetSend = 0.30f;
    }
    targetSend = std::clamp(targetSend * cfg_.reverbGain, 0.0f, 1.0f);
    const float effDt = dtSec > 1e-4f ? dtSec : (1.0f / 60.0f);
    if (!envInitialized_) {
        smoothedReverbSend_ = targetSend;
        envInitialized_ = true;
    } else {
        const float alpha = std::clamp(effDt * 8.0f, 0.0f, 1.0f);
        smoothedReverbSend_ += (targetSend - smoothedReverbSend_) * alpha;
    }
    stats_.environment = env;
    stats_.reverbSend = smoothedReverbSend_;
    stats_.roofShelter = roofShelter;
}

void WorldAcoustics::tick(WorldAudio& worldAudio, broaudio::Engine* audio, float dtSec) {
    stats_.enabled = cfg_.enabled;
    stats_.raysCastLastFrame = 0;
    if (!cfg_.enabled || !audio) return;

    pollGpuAcoustics();

    int raysUsed = 0;
    updateEnvironment(worldAudio, dtSec, raysUsed);

    float lPos[3], lFwd[3], lUp[3];
    worldAudio.listenerPose(lPos, lFwd, lUp);
    float lRight[3];
    cross3(lFwd, lUp, lRight);
    if (norm3(lRight) < 1e-4f) {
        lRight[0] = 1.0f; lRight[1] = 0.0f; lRight[2] = 0.0f;
    }

    const float cSound = std::max(1.0f, audio->spatialSpeedOfSound());
    const float sr = static_cast<float>(audio->sampleRate() > 0 ? audio->sampleRate() : 48000);
    const int busReverb = worldAudio.stats().busReverb;
    const int rayBudget = std::max(16, cfg_.rayBudgetPerFrame);
    const float effDt = dtSec > 1e-4f ? dtSec : (1.0f / 60.0f);

    // Shared 4-ray transmission-weighted aperture occlusion + Kurze-Anderson diffraction helper.
    auto evalOcclusion = [&](uint64_t gpuKey, const float pos[3], float sizeMetres, EmitterAcousticState& st) -> float {
        const GpuTargetCache* gc = nullptr;
        if (auto it = gpuTargetHits_.find(gpuKey); it != gpuTargetHits_.end() && it->second.valid) {
            gc = &it->second;
        }
        float toEmit[3] = {pos[0] - lPos[0], pos[1] - lPos[1], pos[2] - lPos[2]};
        const float dist = norm3(toEmit);
        float targetOcc = 0.0f;
        st.diffracted = false;
        st.diffractionDeltaM = 0.0f;
        if (dist > 0.25f) {
            float refUp[3] = {0.0f, 1.0f, 0.0f};
            if (std::fabs(dot3(toEmit, refUp)) > 0.92f) { refUp[0] = 1.0f; refUp[1] = 0.0f; }
            float tangU[3], tangV[3];
            cross3(toEmit, refUp, tangU); norm3(tangU);
            cross3(tangU, toEmit, tangV); norm3(tangV);

            const float ap = std::clamp(0.45f * sizeMetres, 0.15f, 1.8f);
            const float offsets[4][2] = {
                {0.0f, 0.0f},
                {ap, 0.0f},
                {-0.5f * ap, 0.866f * ap},
                {-0.5f * ap, -0.866f * ap},
            };
            int hitCount = 0;
            float blockedWeight = 0.0f;
            float minHitDist = dist;
            const float margin = std::clamp(0.35f * sizeMetres + 0.08f, 0.08f, std::min(1.5f, dist * 0.35f));
            for (int r = 0; r < 4; ++r) {
                float aim[3] = {
                    pos[0] + tangU[0] * offsets[r][0] + tangV[0] * offsets[r][1] - lPos[0],
                    pos[1] + tangU[1] * offsets[r][0] + tangV[1] * offsets[r][1] - lPos[1],
                    pos[2] + tangU[2] * offsets[r][0] + tangV[2] * offsets[r][1] - lPos[2],
                };
                const float rDist = norm3(aim);
                const float checkMax = rDist - margin;
                if (checkMax > 0.05f) {
                    AcousticRayHit hit;
                    if (gc) {
                        hit = gc->aperture[r];
                        const auto extra = raycastDynAndOcc(worldAudio, lPos, aim, hit.hit ? std::min(hit.distance, checkMax) : checkMax);
                        if (extra.hit && (!hit.hit || extra.distance < hit.distance)) hit = extra;
                    } else {
                        hit = raycast(worldAudio, lPos, aim, checkMax);
                    }
                    ++raysUsed;
                    if (hit.hit) {
                        ++hitCount;
                        blockedWeight += 1.0f - std::clamp(hit.transmission, 0.0f, 0.95f);
                        if (hit.distance < minHitDist) minHitDist = hit.distance;
                    }
                }
            }
            if (blockedWeight > 0.0f) {
                const float frac = std::clamp(blockedWeight * 0.25f, 0.0f, 1.0f);
                targetOcc = 0.90f * std::pow(frac, 0.85f);
            }
            // Probe bypass paths around the blocker's corner / top edge when >=2 rays hit.
            if (hitCount >= 2 && minHitDist > 0.2f && minHitDist < dist - 0.1f && (gc || raysUsed + 10 <= rayBudget)) {
                bool foundBypass = false;
                float bestDelta = std::numeric_limits<float>::infinity();
                if (gc) {
                    for (int pi = 0; pi < 8; ++pi) {
                        const float* apex = gc->apexes[pi];
                        float d1[3] = {apex[0] - gc->lPos[0], apex[1] - gc->lPos[1], apex[2] - gc->lPos[2]};
                        const float dLA = norm3(d1);
                        float d2[3] = {gc->pos[0] - apex[0], gc->pos[1] - apex[1], gc->pos[2] - apex[2]};
                        const float dAS = norm3(d2);
                        if (dLA <= 0.15f || dAS <= gc->margin + 0.08f) continue;
                        if (gc->bypass[pi * 2].hit || gc->bypass[pi * 2 + 1].hit) continue;
                        if (raycastDynAndOcc(worldAudio, gc->lPos, d1, dLA).hit) continue;
                        if (raycastDynAndOcc(worldAudio, apex, d2, dAS - gc->margin).hit) continue;
                        const float delta = std::max(0.0f, (dLA + dAS) - gc->dist);
                        if (delta < bestDelta) { bestDelta = delta; foundBypass = true; }
                    }
                } else {
                    const float standOff = std::max(0.10f, minHitDist - 0.18f);
                    const float hitCenter[3] = {
                        lPos[0] + toEmit[0] * standOff,
                        lPos[1] + toEmit[1] * standOff,
                        lPos[2] + toEmit[2] * standOff,
                    };
                    const float probes[8][3] = {
                        {hitCenter[0] + tangU[0] *  1.2f, hitCenter[1] + tangU[1] *  1.2f, hitCenter[2] + tangU[2] *  1.2f},
                        {hitCenter[0] + tangU[0] * -1.2f, hitCenter[1] + tangU[1] * -1.2f, hitCenter[2] + tangU[2] * -1.2f},
                        {hitCenter[0] + tangV[0] *  1.2f, hitCenter[1] + tangV[1] *  1.2f, hitCenter[2] + tangV[2] *  1.2f},
                        {hitCenter[0] + tangV[0] * -1.2f, hitCenter[1] + tangV[1] * -1.2f, hitCenter[2] + tangV[2] * -1.2f},
                        {hitCenter[0] + tangU[0] *  3.6f, hitCenter[1] + tangU[1] *  3.6f, hitCenter[2] + tangU[2] *  3.6f},
                        {hitCenter[0] + tangU[0] * -3.6f, hitCenter[1] + tangU[1] * -3.6f, hitCenter[2] + tangU[2] * -3.6f},
                        {hitCenter[0] + tangV[0] *  3.6f, hitCenter[1] + tangV[1] *  3.6f, hitCenter[2] + tangV[2] *  3.6f},
                        {hitCenter[0],                    hitCenter[1] + 2.4f,             hitCenter[2]},
                    };
                    for (int pi = 0; pi < 8 && raysUsed + 8 <= rayBudget; ++pi) {
                        const float* apex = probes[pi];
                        float d1[3] = {apex[0] - lPos[0], apex[1] - lPos[1], apex[2] - lPos[2]};
                        const float dLA = norm3(d1);
                        if (dLA <= 0.15f) continue;
                        const auto h1 = raycast(worldAudio, lPos, d1, dLA);
                        ++raysUsed;
                        if (h1.hit) continue;

                        float d2[3] = {pos[0] - apex[0], pos[1] - apex[1], pos[2] - apex[2]};
                        const float dAS = norm3(d2);
                        if (dAS <= margin + 0.08f) continue;
                        const auto h2 = raycast(worldAudio, apex, d2, dAS - margin);
                        ++raysUsed;
                        if (h2.hit) continue;

                        const float delta = std::max(0.0f, (dLA + dAS) - dist);
                        if (delta < bestDelta) {
                            bestDelta = delta;
                            foundBypass = true;
                        }
                    }
                }
                if (foundBypass) {
                    const float fresnelN = (2.0f * bestDelta) / 0.343f;
                    const float diffOcc = std::clamp(0.18f + 0.42f * std::log10(1.0f + 6.0f * fresnelN),
                                                     0.18f, 0.88f);
                    if (diffOcc < targetOcc) {
                        targetOcc = diffOcc;
                        st.diffracted = true;
                        st.diffractionDeltaM = bestDelta;
                    }
                }
            }
        }
        if (!st.initialized) {
            st.occlusion = targetOcc;
            st.initialized = true;
        } else {
            const float alpha = std::clamp(effDt * 12.0f, 0.0f, 1.0f);
            st.occlusion += (targetOcc - st.occlusion) * alpha;
        }
        return dist;
    };

    const auto targets = worldAudio.voicedTargets();
    std::unordered_set<int> ownedPlaybacks;
    ownedPlaybacks.reserve(targets.size() * 2 + 4);
    for (const auto& t : targets) ownedPlaybacks.insert(t.playbackId);

    // 6 cardinal reflection probe directions around each emitter.
    static constexpr float kReflDirs[6][3] = {
        {0.0f, -1.0f, 0.0f},
        {0.0f,  1.0f, 0.0f},
        { 1.0f, 0.0f, 0.0f},
        {-1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f,  1.0f},
        {0.0f, 0.0f, -1.0f},
    };

    const size_t nTargets = targets.size();
    size_t visited = 0;
    while (visited < nTargets && raysUsed + 10 <= rayBudget) {
        const auto& t = targets[rrCursor_ % nTargets];
        rrCursor_ = (rrCursor_ + 1) % nTargets;
        ++visited;

        auto& st = emitterState_[t.emitterId];
        const uint64_t tKey = static_cast<uint64_t>(t.emitterId);
        const float dist = evalOcclusion(tKey, t.pos, t.sizeMetres, st);
        worldAudio.setEmitterOcclusion(t.emitterId, st.occlusion);
        audio->setPlaybackSpatialOcclusion(t.playbackId, st.occlusion);

        // --- 2. Image-source early reflections (up to 4 taps) ---
        struct CandTap {
            broaudio::EarlyReflectionTap tap;
            float energy = 0.0f;
            int dirIdx = 0;
        };
        CandTap cands[6];
        int candN = 0;
        const float maxR = std::max(2.0f, cfg_.maxReflectionDistanceM);
        const float refDist = std::max(1.5f, t.sizeMetres * 2.5f);
        const GpuTargetCache* reflGc = nullptr;
        if (auto it = gpuTargetHits_.find(tKey); it != gpuTargetHits_.end() && it->second.valid) reflGc = &it->second;
        for (int p = 0; p < 6; ++p) {
            AcousticRayHit h;
            if (reflGc) {
                h = reflGc->refl[p];
                const auto extra = raycastDynAndOcc(worldAudio, t.pos, kReflDirs[p], h.hit ? std::min(h.distance, maxR) : maxR);
                if (extra.hit && (!h.hit || extra.distance < h.distance)) h = extra;
            } else {
                h = raycast(worldAudio, t.pos, kReflDirs[p], maxR);
            }
            ++raysUsed;
            if (!h.hit || h.distance < 0.35f) continue;

            float hp[3] = {
                t.pos[0] + kReflDirs[p][0] * h.distance,
                t.pos[1] + kReflDirs[p][1] * h.distance,
                t.pos[2] + kReflDirs[p][2] * h.distance,
            };
            float n[3] = {h.normal[0], h.normal[1], h.normal[2]};
            if (norm3(n) < 0.5f) {
                n[0] = -kReflDirs[p][0]; n[1] = -kReflDirs[p][1]; n[2] = -kReflDirs[p][2];
            }
            const float srcOff[3] = {t.pos[0] - hp[0], t.pos[1] - hp[1], t.pos[2] - hp[2]};
            float dPlane = dot3(srcOff, n);
            if (dPlane < 0.0f) {
                n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2];
                dPlane = -dPlane;
            }
            const float lisOff[3] = {lPos[0] - hp[0], lPos[1] - hp[1], lPos[2] - hp[2]};
            if (dot3(lisOff, n) <= 0.05f) continue;

            const float img[3] = {
                t.pos[0] - 2.0f * dPlane * n[0],
                t.pos[1] - 2.0f * dPlane * n[1],
                t.pos[2] - 2.0f * dPlane * n[2],
            };
            float toImg[3] = {img[0] - lPos[0], img[1] - lPos[1], img[2] - lPos[2]};
            const float dRefl = norm3(toImg);
            if (dRefl <= dist + 0.35f) continue;

            const float atten = cfg_.reflectionGain * 0.52f * refDist / std::max(refDist, dRefl);
            if (atten < 0.005f) continue;
            const float pan = std::clamp(dot3(toImg, lRight), -1.0f, 1.0f);
            const float theta = (pan + 1.0f) * 0.78539816f;
            broaudio::EarlyReflectionTap tap;
            tap.delayFrames = (dRefl / cSound) * sr;
            tap.gainL = atten * std::cos(theta);
            tap.gainR = atten * std::sin(theta);
            tap.lpCoeff = std::clamp(0.38f + 0.008f * dRefl, 0.35f, 0.78f);
            cands[candN++] = {tap, atten, p};
        }
        std::sort(cands, cands + candN, [](const CandTap& a, const CandTap& b) {
            return a.energy > b.energy;
        });
        const int keepN = std::min(candN, broaudio::kMaxEarlyReflections);
        std::sort(cands, cands + keepN, [](const CandTap& a, const CandTap& b) {
            return a.dirIdx < b.dirIdx;
        });
        broaudio::EarlyReflectionTap outTaps[broaudio::kMaxEarlyReflections];
        for (int k = 0; k < keepN; ++k) outTaps[k] = cands[k].tap;
        audio->setPlaybackEarlyReflections(t.playbackId, keepN > 0 ? outTaps : nullptr, keepN);
        st.tapCount = keepN;
    }

    // --- 3. Automatic AudioContext spatial playback occlusion bridge ---
    // When a SceneGraph is bound (`bro.audio.bindScene(scene)` or listener camera
    // binding), occlude standalone spatial AudioContext playbacks that are not
    // already driven by WorldAudio emitters or SceneAudioSync node attachments.
    int bridgedCount = 0;
    float bridgedOccSum = 0.0f;
    int bridgedDiffCount = 0;
    float bridgedDiffSum = 0.0f;
    if (SceneAudioSync::activeSceneGraph() != nullptr) {
        const auto activePbs = audio->activeSpatialPlaybacks();
        std::unordered_set<int> liveIds;
        liveIds.reserve(activePbs.size() * 2 + 4);
        for (const auto& pb : activePbs) {
            if (!pb.playing) continue;
            if (ownedPlaybacks.count(pb.instanceId) > 0) continue;
            if (SceneAudioSync::isPlaybackAttached(pb.instanceId)) continue;
            liveIds.insert(pb.instanceId);
            auto& st = playbackState_[pb.instanceId];
            if (raysUsed + 4 <= rayBudget) {
                const uint64_t pKey = 0x8000000000000000ull | static_cast<uint64_t>(static_cast<uint32_t>(pb.instanceId));
                evalOcclusion(pKey, pb.pos, 0.6f, st);
            }
            if (st.initialized) {
                audio->setPlaybackSpatialOcclusion(pb.instanceId, st.occlusion);
                ++bridgedCount;
                bridgedOccSum += st.occlusion;
                if (st.diffracted) {
                    ++bridgedDiffCount;
                    bridgedDiffSum += st.diffractionDeltaM;
                }
            }
        }
        for (auto it = playbackState_.begin(); it != playbackState_.end();) {
            if (liveIds.count(it->first) == 0) it = playbackState_.erase(it);
            else ++it;
        }
    } else {
        playbackState_.clear();
    }

    // Apply current environment reverb send across all voiced targets & collect stats.
    int totalTaps = 0;
    float occSum = bridgedOccSum;
    int diffCount = bridgedDiffCount;
    float diffDeltaSum = bridgedDiffSum;
    for (const auto& t : targets) {
        worldAudio.setEmitterReverbSend(t.emitterId, smoothedReverbSend_);
        if (busReverb > 0) {
            audio->setPlaybackSend(t.playbackId, busReverb, smoothedReverbSend_, 0.04f);
        }
        auto it = emitterState_.find(t.emitterId);
        if (it != emitterState_.end()) {
            totalTaps += it->second.tapCount;
            occSum += it->second.occlusion;
            if (it->second.diffracted) {
                ++diffCount;
                diffDeltaSum += it->second.diffractionDeltaM;
            }
        }
    }
    const size_t totalOccSources = nTargets + static_cast<size_t>(bridgedCount);
    stats_.raysCastLastFrame = raysUsed;
    stats_.activeReflectionTaps = totalTaps;
    stats_.meanOcclusion = totalOccSources > 0 ? (occSum / static_cast<float>(totalOccSources)) : 0.0f;
    stats_.diffractedEmitters = diffCount;
    stats_.meanDiffractionDeltaM = diffCount > 0 ? (diffDeltaSum / static_cast<float>(diffCount)) : 0.0f;

    queueGpuAcoustics(worldAudio, audio, lPos, std::max(2.0f, cfg_.maxReflectionDistanceM));
}

} // namespace bro::engine
