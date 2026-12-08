#include "engine/audio_acoustics.h"
#include "engine/audio_dynamics_bridge.h"
#include "engine/audio_emitter_manager.h"
#include "engine/scene_audio_sync.h"
#include "scene/nodes/mesh_node.h"
#include "scene/scene_graph.h"

#include <broaudio/engine.h>
#include <broaudio/spatial/spatial_chain.h>
#include <bromath/mat.h>
#include <bromath/vec.h>

#include <algorithm>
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

void raycastSceneNode(scene::SceneNode* node,
                      const bromath::Vec3& o,
                      const bromath::Vec3& d,
                      float& bestDist,
                      float bestNormal[3],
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
                        anyHit = true;
                    }
                }
            }
        }
    }
    for (auto* child : node->children()) {
        raycastSceneNode(child, o, d, bestDist, bestNormal, anyHit);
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
    rrCursor_ = 0;
    smoothedReverbSend_ = 0.06f;
    envInitialized_ = false;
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

    // 1. Active / bound SceneGraph mesh BVHs.
    if (scene::SceneGraph* g = SceneAudioSync::activeSceneGraph()) {
        if (g->root()) {
            raycastSceneNode(g->root(), {origin[0], origin[1], origin[2]},
                             {dir[0], dir[1], dir[2]}, best.distance, best.normal, best.hit);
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
    const auto sky = raycast(worldAudio, lPos, kDirs[0], 30.0f);
    ++raysUsed;
    int nearWalls = 0;
    int closeWalls = 0;
    for (int i = 1; i < 8; ++i) {
        const auto h = raycast(worldAudio, lPos, kDirs[i], 45.0f);
        ++raysUsed;
        if (h.hit && h.distance < 25.0f) ++nearWalls;
        if (h.hit && h.distance < 18.0f) ++closeWalls;
    }

    AcousticEnvironment env = AcousticEnvironment::Open;
    float targetSend = 0.06f;
    if (sky.hit && sky.distance < 14.0f && closeWalls >= 3) {
        env = AcousticEnvironment::Interior;
        targetSend = 0.55f;
    } else if ((!sky.hit || sky.distance >= 14.0f) && nearWalls >= 2) {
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
}

void WorldAcoustics::tick(WorldAudio& worldAudio, broaudio::Engine* audio, float dtSec) {
    stats_.enabled = cfg_.enabled;
    stats_.raysCastLastFrame = 0;
    if (!cfg_.enabled || !audio) return;

    int raysUsed = 0;
    updateEnvironment(worldAudio, dtSec, raysUsed);

    const auto targets = worldAudio.voicedTargets();
    if (targets.empty()) {
        stats_.raysCastLastFrame = raysUsed;
        stats_.activeReflectionTaps = 0;
        stats_.meanOcclusion = 0.0f;
        stats_.diffractedEmitters = 0;
        stats_.meanDiffractionDeltaM = 0.0f;
        return;
    }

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

        // --- 1. Graded 4-ray aperture occlusion + Kurze-Anderson wedge diffraction ---
        float toEmit[3] = {t.pos[0] - lPos[0], t.pos[1] - lPos[1], t.pos[2] - lPos[2]};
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

            const float ap = std::clamp(0.45f * t.sizeMetres, 0.15f, 1.8f);
            const float offsets[4][2] = {
                {0.0f, 0.0f},
                {ap, 0.0f},
                {-0.5f * ap, 0.866f * ap},
                {-0.5f * ap, -0.866f * ap},
            };
            int blocked = 0;
            float minHitDist = dist;
            const float margin = std::clamp(0.35f * t.sizeMetres + 0.08f, 0.08f, std::min(1.5f, dist * 0.35f));
            for (int r = 0; r < 4; ++r) {
                float aim[3] = {
                    t.pos[0] + tangU[0] * offsets[r][0] + tangV[0] * offsets[r][1] - lPos[0],
                    t.pos[1] + tangU[1] * offsets[r][0] + tangV[1] * offsets[r][1] - lPos[1],
                    t.pos[2] + tangU[2] * offsets[r][0] + tangV[2] * offsets[r][1] - lPos[2],
                };
                const float rDist = norm3(aim);
                const float checkMax = rDist - margin;
                if (checkMax > 0.05f) {
                    const auto hit = raycast(worldAudio, lPos, aim, checkMax);
                    ++raysUsed;
                    if (hit.hit) {
                        ++blocked;
                        if (hit.distance < minHitDist) minHitDist = hit.distance;
                    }
                }
            }
            if (blocked > 0) {
                const float frac = static_cast<float>(blocked) * 0.25f;
                targetOcc = 0.90f * std::pow(frac, 0.85f);
            }
            // Probe bypass paths around the blocker's corner / top edge when >=2 rays hit.
            if (blocked >= 2 && minHitDist > 0.2f && minHitDist < dist - 0.1f && raysUsed + 10 <= rayBudget) {
                const float standOff = std::max(0.10f, minHitDist - 0.18f);
                const float hitCenter[3] = {
                    lPos[0] + toEmit[0] * standOff,
                    lPos[1] + toEmit[1] * standOff,
                    lPos[2] + toEmit[2] * standOff,
                };
                // 8 apex probes: ±1.2m U/V, ±3.6m U, +3.6m V (overhead), +2.4m world +Y.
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
                bool foundBypass = false;
                float bestDelta = std::numeric_limits<float>::infinity();
                for (int pi = 0; pi < 8 && raysUsed + 8 <= rayBudget; ++pi) {
                    const float* apex = probes[pi];
                    float d1[3] = {apex[0] - lPos[0], apex[1] - lPos[1], apex[2] - lPos[2]};
                    const float dLA = norm3(d1);
                    if (dLA <= 0.15f) continue;
                    const auto h1 = raycast(worldAudio, lPos, d1, dLA);
                    ++raysUsed;
                    if (h1.hit) continue;

                    float d2[3] = {t.pos[0] - apex[0], t.pos[1] - apex[1], t.pos[2] - apex[2]};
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
                if (foundBypass) {
                    // 1 kHz Fresnel number (lambda = 0.343 m) + Kurze-Anderson barrier attenuation.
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
        const float effDt = dtSec > 1e-4f ? dtSec : (1.0f / 60.0f);
        if (!st.initialized) {
            st.occlusion = targetOcc;
            st.initialized = true;
        } else {
            const float alpha = std::clamp(effDt * 12.0f, 0.0f, 1.0f);
            st.occlusion += (targetOcc - st.occlusion) * alpha;
        }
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
        for (int p = 0; p < 6; ++p) {
            const auto h = raycast(worldAudio, t.pos, kReflDirs[p], maxR);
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
            // Ensure normal faces the emitter side.
            const float srcOff[3] = {t.pos[0] - hp[0], t.pos[1] - hp[1], t.pos[2] - hp[2]};
            float dPlane = dot3(srcOff, n);
            if (dPlane < 0.0f) {
                n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2];
                dPlane = -dPlane;
            }
            const float lisOff[3] = {lPos[0] - hp[0], lPos[1] - hp[1], lPos[2] - hp[2]};
            if (dot3(lisOff, n) <= 0.05f) continue; // listener on opposite side of reflector

            // Mirror emitter across reflector plane.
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
            const float theta = (pan + 1.0f) * 0.78539816f; // [0, pi/2]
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
        // Stabilize slot assignment by cardinal reflector direction so walls/floor
        // do not swap tap slots mid-ring when two reflections have similar energy.
        std::sort(cands, cands + keepN, [](const CandTap& a, const CandTap& b) {
            return a.dirIdx < b.dirIdx;
        });
        broaudio::EarlyReflectionTap outTaps[broaudio::kMaxEarlyReflections];
        for (int k = 0; k < keepN; ++k) outTaps[k] = cands[k].tap;
        audio->setPlaybackEarlyReflections(t.playbackId, keepN > 0 ? outTaps : nullptr, keepN);
        st.tapCount = keepN;
    }

    // Apply current environment reverb send across all voiced targets & collect stats.
    int totalTaps = 0;
    float occSum = 0.0f;
    int diffCount = 0;
    float diffDeltaSum = 0.0f;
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
    stats_.raysCastLastFrame = raysUsed;
    stats_.activeReflectionTaps = totalTaps;
    stats_.meanOcclusion = occSum / static_cast<float>(nTargets);
    stats_.diffractedEmitters = diffCount;
    stats_.meanDiffractionDeltaM = diffCount > 0 ? (diffDeltaSum / static_cast<float>(diffCount)) : 0.0f;
}

} // namespace bro::engine
