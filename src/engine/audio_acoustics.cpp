// Geometry raycasting, occlusion/diffraction, and bounce-to-listener validated
// early reflections for WorldAcoustics (environment/GPU/tick live in audio_acoustics_env.cpp).

#include "engine/audio_acoustics.h"
#include "engine/audio_dynamics_bridge.h"
#include "engine/audio_emitter_manager.h"
#include "engine/scene_audio_sync.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/scene_graph.h"

#include <bromath/mat.h>
#include <bromath/vec.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>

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

std::string toLowerCopy(const std::string& name) {
    std::string lower;
    lower.reserve(name.size());
    for (char c : name) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return lower;
}

void classifyMaterialAcoustics(const std::string& name, float alpha,
                               float& outTrans, float& outAbsMid, float& outAbsHf) {
    const std::string lower = toLowerCopy(name);
    const bool glassLike = lower.find("glass") != std::string::npos ||
                           lower.find("window") != std::string::npos ||
                           lower.find("pane") != std::string::npos ||
                           lower.find("glazing") != std::string::npos ||
                           lower.find("skylight") != std::string::npos;
    outTrans = (alpha < 0.92f || glassLike) ? 0.45f : 0.0f;

    if (glassLike || lower.find("metal") != std::string::npos || lower.find("steel") != std::string::npos) {
        outAbsMid = 0.04f;
        outAbsHf = 0.08f;
    } else if (lower.find("stone") != std::string::npos || lower.find("concrete") != std::string::npos ||
               lower.find("brick") != std::string::npos || lower.find("rock") != std::string::npos ||
               lower.find("marble") != std::string::npos || lower.find("wall") != std::string::npos) {
        outAbsMid = 0.05f;
        outAbsHf = 0.10f;
    } else if (lower.find("wood") != std::string::npos || lower.find("plank") != std::string::npos ||
               lower.find("timber") != std::string::npos || lower.find("floor") != std::string::npos) {
        outAbsMid = 0.15f;
        outAbsHf = 0.25f;
    } else if (lower.find("foliage") != std::string::npos || lower.find("leaf") != std::string::npos ||
               lower.find("leaves") != std::string::npos || lower.find("grass") != std::string::npos ||
               lower.find("carpet") != std::string::npos || lower.find("cloth") != std::string::npos ||
               lower.find("fabric") != std::string::npos || lower.find("soil") != std::string::npos ||
               lower.find("snow") != std::string::npos) {
        outAbsMid = 0.48f;
        outAbsHf = 0.68f;
    } else {
        outAbsMid = 0.14f;
        outAbsHf = 0.24f;
    }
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
            if (t1 > t2) { std::swap(t1, t2); s = 1.0f; }
            if (t1 > tmin) { tmin = t1; hitAxis = a; hitSign = s; }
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
                      AcousticRayHit& best) {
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
                const bromesh::RayHit hit = meshNode->bvh().raycast(
                    meshNode->mesh(), &localO.x, &localD.x, best.distance * localLen);
                if (hit.hit) {
                    const float worldDist = hit.distance / localLen;
                    if (worldDist > 1e-3f && worldDist < best.distance) {
                        best.distance = worldDist;
                        bromath::Vec3 wn = bromath::mtransformDir(wm, {hit.normal[0], hit.normal[1], hit.normal[2]});
                        const float nlen = bromath::vlen(wn);
                        if (nlen > 1e-5f) wn = wn * (1.0f / nlen);
                        best.normal[0] = wn.x; best.normal[1] = wn.y; best.normal[2] = wn.z;
                        classifyMaterialAcoustics(meshNode->name(), meshNode->color()[3],
                                                  best.transmission, best.absorptionMid, best.absorptionHf);
                        best.hit = true;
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
            float baseTrans = 0.0f, baseAbsMid = 0.14f, baseAbsHf = 0.24f;
            classifyMaterialAcoustics(im->name(), im->color()[3], baseTrans, baseAbsMid, baseAbsHf);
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
                const float localMax = best.distance * localLen;
                float slabT = 0.0f;
                bromath::Vec3 slabN{};
                if (!bromath::aisEmpty(lb)) {
                    const bool inside = localO.x >= lb.min.x && localO.x <= lb.max.x &&
                                        localO.y >= lb.min.y && localO.y <= lb.max.y &&
                                        localO.z >= lb.min.z && localO.z <= lb.max.z;
                    if (!inside && !raycastAabbSlab(localO, localD, lb.min, lb.max, localMax, slabT, slabN)) continue;
                }
                const bromesh::RayHit hit = bvh.raycast(im->mesh(), &localO.x, &localD.x, localMax);
                if (hit.hit) {
                    const float worldDist = hit.distance / localLen;
                    if (worldDist > 1e-3f && worldDist < best.distance) {
                        best.distance = worldDist;
                        bromath::Vec3 wn = bromath::mtransformDir(wm, {hit.normal[0], hit.normal[1], hit.normal[2]});
                        const float nlen = bromath::vlen(wn);
                        if (nlen > 1e-5f) wn = wn * (1.0f / nlen);
                        best.normal[0] = wn.x; best.normal[1] = wn.y; best.normal[2] = wn.z;
                        best.transmission = std::max(baseTrans, rec[15] < 0.92f ? 0.45f : 0.0f);
                        best.absorptionMid = baseAbsMid;
                        best.absorptionHf = baseAbsHf;
                        best.hit = true;
                    }
                }
            }
        }
    } else if (node->type() == scene::SceneNode::Type::VoxelWorld) {
        auto* vw = static_cast<scene::VoxelWorldNode*>(node);
        scene::VoxelWorldNode::VoxelRayHit vh;
        if (vw->raycast(o, d, best.distance, vh) && vh.distance > 1e-3f && vh.distance < best.distance) {
            best.distance = vh.distance;
            best.normal[0] = vh.normal[0]; best.normal[1] = vh.normal[1]; best.normal[2] = vh.normal[2];
            best.transmission = vh.transmission;
            float dummyT = 0.0f;
            classifyMaterialAcoustics(vw->name().empty() ? "stone" : vw->name(), 1.0f,
                                      dummyT, best.absorptionMid, best.absorptionHf);
            if (vh.transmission > 0.1f) {
                best.absorptionMid = 0.45f;
                best.absorptionHf = 0.65f;
            }
            best.hit = true;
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
                const auto hit = sn->proxyBvh().raycast(sn->proxyMesh(), &lo.x, &ld.x, best.distance * ldLen);
                if (hit.hit && hit.distance / ldLen > 1e-3f && hit.distance / ldLen < best.distance) {
                    best.distance = hit.distance / ldLen;
                    bromath::Vec3 wn = bromath::mtransformDir(wm, {hit.normal[0], hit.normal[1], hit.normal[2]});
                    const float nlen = bromath::vlen(wn);
                    if (nlen > 1e-5f) wn = wn * (1.0f / nlen);
                    best.normal[0] = wn.x; best.normal[1] = wn.y; best.normal[2] = wn.z;
                    classifyMaterialAcoustics(sn->name(), 1.0f, best.transmission, best.absorptionMid, best.absorptionHf);
                    best.hit = true;
                }
            }
        }
    }
    for (auto* child : node->children()) {
        raycastSceneNode(child, o, d, best);
    }
}

} // namespace

void WorldAcoustics::setOccupancyGrid(const AcousticOccupancyGrid& grid) {
    if (grid.valid()) grid_ = grid;
    else grid_ = AcousticOccupancyGrid{};
    invalidateGeometryCache();
}

void WorldAcoustics::clearOccupancyGrid() {
    grid_ = AcousticOccupancyGrid{};
    invalidateGeometryCache();
}

void WorldAcoustics::reset() {
    emitterState_.clear();
    playbackState_.clear();
    rrCursor_ = 0;
    gpuRrCursor_ = 0;
    lastGeometryGen_ = 0;
    smoothedReverbSend_ = 0.06f;
    smoothedRt60_ = 0.28f;
    smoothedRoomSize_ = 0.20f;
    smoothedHfDamping_ = 0.45f;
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

    int ix = std::clamp(static_cast<int>(std::floor((origin[0] + dir[0] * tStart - minB[0]) / cs)), 0, grid_.dims[0] - 1);
    int iy = std::clamp(static_cast<int>(std::floor((origin[1] + dir[1] * tStart - minB[1]) / cs)), 0, grid_.dims[1] - 1);
    int iz = std::clamp(static_cast<int>(std::floor((origin[2] + dir[2] * tStart - minB[2]) / cs)), 0, grid_.dims[2] - 1);

    int step[3];
    float tNext[3], tDelta[3];
    const int idx0[3] = {ix, iy, iz};
    for (int a = 0; a < 3; ++a) {
        if (dir[a] > 1e-7f) {
            step[a] = 1;
            tDelta[a] = cs / dir[a];
            tNext[a] = (minB[a] + (idx0[a] + 1) * cs - origin[a]) / dir[a];
        } else if (dir[a] < -1e-7f) {
            step[a] = -1;
            tDelta[a] = -cs / dir[a];
            tNext[a] = (minB[a] + idx0[a] * cs - origin[a]) / dir[a];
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
            out.absorptionMid = 0.10f;
            out.absorptionHf = 0.18f;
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
            cur[2] < 0 || cur[2] >= grid_.dims[2]) break;
    }
    return out;
}

AcousticRayHit WorldAcoustics::raycast(const WorldAudio& worldAudio,
                                       const float origin[3],
                                       const float dir[3],
                                       float maxDist) const {
    AcousticRayHit best;
    best.distance = maxDist;

    if (scene::SceneGraph* g = sceneAudioSync_ ? sceneAudioSync_->activeSceneGraph() : nullptr) {
        if (g->root()) {
            raycastSceneNode(g->root(), {origin[0], origin[1], origin[2]}, {dir[0], dir[1], dir[2]}, best);
        }
    }

    for (dynamics::World* w : worldAudio.dynamicsBridge().boundWorlds()) {
        const auto h = w->raycast(origin, dir, best.distance, ~0u);
        if (h.hit && h.distance > 1e-3f && h.distance < best.distance) {
            best.hit = true;
            best.distance = h.distance;
            best.normal[0] = h.normal[0]; best.normal[1] = h.normal[1]; best.normal[2] = h.normal[2];
            float dummyT = 0.0f;
            classifyMaterialAcoustics(w->bodyMaterial(h.body), 1.0f, dummyT, best.absorptionMid, best.absorptionHf);
            best.transmission = 0.0f;
        }
    }

    if (grid_.valid()) {
        const auto gh = raycastOccupancy(origin, dir, best.distance);
        if (gh.hit && gh.distance > 1e-3f && gh.distance < best.distance) best = gh;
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
            best.normal[0] = h.normal[0]; best.normal[1] = h.normal[1]; best.normal[2] = h.normal[2];
            float dummyT = 0.0f;
            classifyMaterialAcoustics(w->bodyMaterial(h.body), 1.0f, dummyT, best.absorptionMid, best.absorptionHf);
            best.transmission = 0.0f;
        }
    }
    if (grid_.valid()) {
        const auto gh = raycastOccupancy(origin, dir, best.distance);
        if (gh.hit && gh.distance > 1e-3f && gh.distance < best.distance) best = gh;
    }
    return best;
}

float WorldAcoustics::evalTargetOcclusion(const WorldAudio& worldAudio,
                                          const GpuTargetCache* gc,
                                          const float lPos[3],
                                          const float pos[3],
                                          float sizeMetres,
                                          int& raysUsed,
                                          int rayBudget,
                                          bool& outDiffracted,
                                          float& outDiffDeltaM,
                                          float& outDist) const {
    float toEmit[3] = {pos[0] - lPos[0], pos[1] - lPos[1], pos[2] - lPos[2]};
    const float dist = norm3(toEmit);
    outDist = dist;
    outDiffracted = false;
    outDiffDeltaM = 0.0f;
    if (dist <= 0.25f) return 0.0f;

    float refUp[3] = {0.0f, 1.0f, 0.0f};
    if (std::fabs(dot3(toEmit, refUp)) > 0.92f) { refUp[0] = 1.0f; refUp[1] = 0.0f; }
    float tangU[3], tangV[3];
    cross3(toEmit, refUp, tangU); norm3(tangU);
    cross3(tangU, toEmit, tangV); norm3(tangV);

    const float ap = std::clamp(0.45f * sizeMetres, 0.15f, 1.8f);
    const float offsets[4][2] = {
        {0.0f, 0.0f}, {ap, 0.0f}, {-0.5f * ap, 0.866f * ap}, {-0.5f * ap, -0.866f * ap},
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

    float targetOcc = 0.0f;
    if (blockedWeight > 0.0f) {
        const float frac = std::clamp(blockedWeight * 0.25f, 0.0f, 1.0f);
        targetOcc = 0.90f * std::pow(frac, 0.85f);
    }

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
            const float hc[3] = {lPos[0] + toEmit[0] * standOff, lPos[1] + toEmit[1] * standOff, lPos[2] + toEmit[2] * standOff};
            const float probes[8][3] = {
                {hc[0] + tangU[0] *  1.2f, hc[1] + tangU[1] *  1.2f, hc[2] + tangU[2] *  1.2f},
                {hc[0] + tangU[0] * -1.2f, hc[1] + tangU[1] * -1.2f, hc[2] + tangU[2] * -1.2f},
                {hc[0] + tangV[0] *  1.2f, hc[1] + tangV[1] *  1.2f, hc[2] + tangV[2] *  1.2f},
                {hc[0] + tangV[0] * -1.2f, hc[1] + tangV[1] * -1.2f, hc[2] + tangV[2] * -1.2f},
                {hc[0] + tangU[0] *  3.2f, hc[1] + tangU[1] *  3.2f, hc[2] + tangU[2] *  3.2f},
                {hc[0] + tangU[0] * -3.2f, hc[1] + tangU[1] * -3.2f, hc[2] + tangU[2] * -3.2f},
                {hc[0] + tangV[0] *  3.2f, hc[1] + tangV[1] *  3.2f, hc[2] + tangV[2] *  3.2f},
                {hc[0],                    hc[1] + 2.4f,             hc[2]},
            };
            for (int pi = 0; pi < 8 && raysUsed + 2 <= rayBudget; ++pi) {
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
                if (delta < bestDelta) { bestDelta = delta; foundBypass = true; }
            }
        }
        if (foundBypass) {
            const float fresnelN = (2.0f * bestDelta) / 0.343f;
            const float diffOcc = std::clamp(0.18f + 0.42f * std::log10(1.0f + 6.0f * fresnelN), 0.18f, 0.88f);
            if (diffOcc < targetOcc) {
                targetOcc = diffOcc;
                outDiffracted = true;
                outDiffDeltaM = bestDelta;
            }
        }
    }
    return targetOcc;
}

int WorldAcoustics::evalTargetReflections(const WorldAudio& worldAudio,
                                          const GpuTargetCache* gc,
                                          const float lPos[3],
                                          const float lRight[3],
                                          const float pos[3],
                                          float dist,
                                          float sizeMetres,
                                          float speedOfSound,
                                          float sampleRate,
                                          int& raysUsed,
                                          broaudio::EarlyReflectionTap outTaps[broaudio::kMaxEarlyReflections]) const {
    static constexpr float kReflDirs[6][3] = {
        {0.0f, -1.0f, 0.0f}, {0.0f,  1.0f, 0.0f}, { 1.0f, 0.0f, 0.0f},
        {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f,  1.0f}, { 0.0f, 0.0f, -1.0f},
    };
    struct CandTap {
        broaudio::EarlyReflectionTap tap;
        float energy = 0.0f;
        int dirIdx = 0;
    };
    CandTap cands[6];
    int candN = 0;
    const float maxR = std::max(2.0f, cfg_.maxReflectionDistanceM);
    const float refDist = std::max(1.5f, sizeMetres * 2.5f);

    for (int p = 0; p < 6; ++p) {
        AcousticRayHit h;
        if (gc) {
            h = gc->refl[p];
            const auto extra = raycastDynAndOcc(worldAudio, pos, kReflDirs[p], h.hit ? std::min(h.distance, maxR) : maxR);
            if (extra.hit && (!h.hit || extra.distance < h.distance)) h = extra;
        } else {
            h = raycast(worldAudio, pos, kReflDirs[p], maxR);
        }
        ++raysUsed;
        if (!h.hit || h.distance < 0.35f) continue;

        float hp[3] = {
            pos[0] + kReflDirs[p][0] * h.distance,
            pos[1] + kReflDirs[p][1] * h.distance,
            pos[2] + kReflDirs[p][2] * h.distance,
        };
        float n[3] = {h.normal[0], h.normal[1], h.normal[2]};
        if (norm3(n) < 0.5f) {
            n[0] = -kReflDirs[p][0]; n[1] = -kReflDirs[p][1]; n[2] = -kReflDirs[p][2];
        }
        const float srcOff[3] = {pos[0] - hp[0], pos[1] - hp[1], pos[2] - hp[2]};
        float dPlane = dot3(srcOff, n);
        if (dPlane < 0.0f) {
            n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2];
            dPlane = -dPlane;
        }
        const float lisOff[3] = {lPos[0] - hp[0], lPos[1] - hp[1], lPos[2] - hp[2]};
        if (dot3(lisOff, n) <= 0.05f) continue;

        // Bounce-to-listener visibility validation ray: prevents reflections from leaking through solid walls!
        const float bounceVis[3] = {hp[0] + n[0] * 0.06f, hp[1] + n[1] * 0.06f, hp[2] + n[2] * 0.06f};
        float toLis[3] = {lPos[0] - bounceVis[0], lPos[1] - bounceVis[1], lPos[2] - bounceVis[2]};
        const float distBL = norm3(toLis);
        float visAtten = 1.0f;
        if (distBL > 0.12f) {
            const AcousticRayHit visHit = raycast(worldAudio, bounceVis, toLis, distBL - 0.08f);
            ++raysUsed;
            if (visHit.hit) {
                if (visHit.transmission <= 0.05f) continue;
                visAtten = std::clamp(visHit.transmission, 0.0f, 0.95f);
            }
        }

        const float img[3] = {
            pos[0] - 2.0f * dPlane * n[0],
            pos[1] - 2.0f * dPlane * n[1],
            pos[2] - 2.0f * dPlane * n[2],
        };
        float toImg[3] = {img[0] - lPos[0], img[1] - lPos[1], img[2] - lPos[2]};
        const float dRefl = norm3(toImg);
        if (dRefl <= dist + 0.35f) continue;

        const float reflectivity = std::clamp(1.0f - h.absorptionMid, 0.12f, 0.96f);
        const float atten = cfg_.reflectionGain * 0.56f * reflectivity * visAtten *
                            (refDist / std::max(refDist, dRefl));
        if (atten < 0.005f) continue;
        const float pan = std::clamp(dot3(toImg, lRight), -1.0f, 1.0f);
        const float theta = (pan + 1.0f) * 0.78539816f;
        broaudio::EarlyReflectionTap tap;
        tap.delayFrames = (dRefl / speedOfSound) * sampleRate;
        tap.gainL = atten * std::cos(theta);
        tap.gainR = atten * std::sin(theta);
        tap.lpCoeff = std::clamp(0.30f + 0.42f * h.absorptionHf + 0.007f * dRefl, 0.25f, 0.85f);
        cands[candN++] = {tap, atten, p};
    }

    std::sort(cands, cands + candN, [](const CandTap& a, const CandTap& b) {
        return a.energy > b.energy;
    });
    const int keepN = std::min(candN, broaudio::kMaxEarlyReflections);
    std::sort(cands, cands + keepN, [](const CandTap& a, const CandTap& b) {
        return a.dirIdx < b.dirIdx;
    });
    for (int k = 0; k < keepN; ++k) outTaps[k] = cands[k].tap;
    return keepN;
}

PointAcousticsResult WorldAcoustics::evaluatePointAcoustics(const WorldAudio& worldAudio,
                                                            const float lPos[3],
                                                            const float lRight[3],
                                                            const float pos[3],
                                                            float sizeMetres,
                                                            float speedOfSound,
                                                            float sampleRate) const {
    PointAcousticsResult res;
    int raysUsed = 0;
    const int budget = 256;
    res.occlusion = evalTargetOcclusion(worldAudio, nullptr, lPos, pos, sizeMetres,
                                        raysUsed, budget, res.diffracted, res.diffractionDeltaM, res.distance);
    res.tapCount = evalTargetReflections(worldAudio, nullptr, lPos, lRight, pos, res.distance, sizeMetres,
                                         std::max(1.0f, speedOfSound), std::max(8000.0f, sampleRate),
                                         raysUsed, res.taps.data());
    return res;
}

} // namespace bro::engine
