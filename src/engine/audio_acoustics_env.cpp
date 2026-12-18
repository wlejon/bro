// Spherical room Eyring/Sabine RT60 environment probe, GPU ray batching with
// VoxelWorldNode::regionsGeneration() cache invalidation & round-robin scheduling,
// and per-frame WorldAcoustics::tick().

#include "engine/audio_acoustics.h"
#include "engine/audio_emitter_manager.h"
#include "engine/scene_audio_sync.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"

#include <broaudio/engine.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace bro::engine {

namespace {

// 16 spherical probe directions: zenith, 8 horizon, 4 upper-diagonal, 3 lower-diagonal/floor.
constexpr float kInvSqrt2 = 0.70710678f;
constexpr float kEnvDirs[WorldAcoustics::kEnvProbeCount][3] = {
    { 0.0f,       1.0f,       0.0f},        // 0: zenith (sky/ceiling)
    { 1.0f,       0.0f,       0.0f},        // 1..4: cardinal horizon
    {-1.0f,       0.0f,       0.0f},
    { 0.0f,       0.0f,       1.0f},
    { 0.0f,       0.0f,      -1.0f},
    { kInvSqrt2,  0.0f,       kInvSqrt2},   // 5..8: diagonal horizon
    {-kInvSqrt2,  0.0f,       kInvSqrt2},
    { kInvSqrt2,  0.0f,      -kInvSqrt2},
    {-kInvSqrt2,  0.0f,      -kInvSqrt2},
    { kInvSqrt2,  kInvSqrt2,  0.0f},        // 9..12: upper 45 deg
    {-kInvSqrt2,  kInvSqrt2,  0.0f},
    { 0.0f,       kInvSqrt2,  kInvSqrt2},
    { 0.0f,       kInvSqrt2, -kInvSqrt2},
    { 0.0f,      -1.0f,       0.0f},        // 13: floor
    { kInvSqrt2, -kInvSqrt2,  0.0f},        // 14..15: lower 45 deg
    { 0.0f,      -kInvSqrt2,  kInvSqrt2},
};

constexpr float kReflDirs[6][3] = {
    {0.0f, -1.0f, 0.0f}, {0.0f,  1.0f, 0.0f}, { 1.0f, 0.0f, 0.0f},
    {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f,  1.0f}, { 0.0f, 0.0f, -1.0f},
};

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
    if (len > 1e-6f) { v[0] /= len; v[1] /= len; v[2] /= len; }
    return len;
}

inline uint64_t hashMix(uint64_t h, uint64_t v) noexcept {
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h;
}

void hashSceneGeometry(const scene::SceneNode* node, uint64_t& h) {
    if (!node) return;
    if (node->type() == scene::SceneNode::Type::VoxelWorld) {
        auto* vw = static_cast<const scene::VoxelWorldNode*>(node);
        h = hashMix(h, vw->regionsGeneration());
        h = hashMix(h, vw->pool().generation());
        h = hashMix(h, vw->visible() ? 1ULL : 0ULL);
    } else if (node->type() == scene::SceneNode::Type::GaussianSplat) {
        auto* sn = static_cast<const scene::GaussianSplatNode*>(node);
        h = hashMix(h, sn->raytraceProxy() ? 1ULL : 0ULL);
        h = hashMix(h, sn->proxyMesh().positions.size());
    } else if (node->type() == scene::SceneNode::Type::Mesh) {
        auto* mn = static_cast<const scene::MeshNode*>(node);
        h = hashMix(h, mn->visible() ? 1ULL : 0ULL);
        h = hashMix(h, mn->mesh().positions.size());
    }
    for (const auto* child : node->children()) {
        hashSceneGeometry(child, h);
    }
}

EnvironmentProbeResult computeEnvFromHits(const AcousticRayHit hits[WorldAcoustics::kEnvProbeCount],
                                          float reverbGain) {
    EnvironmentProbeResult out;
    const AcousticRayHit& sky = hits[0];
    int nearWalls = 0;
    int cardinalClose = 0;
    int enclosedHits = 0;
    int upperHits = 0;
    float hitDistSum = 0.0f;
    float absMidSum = 0.0f;
    float absHfSum = 0.0f;

    for (int i = 0; i < WorldAcoustics::kEnvProbeCount; ++i) {
        const auto& h = hits[i];
        const float maxCheck = (i == 0 || (i >= 9 && i <= 12)) ? 30.0f : 40.0f;
        if (h.hit && h.distance < maxCheck) {
            ++enclosedHits;
            if (i <= 12) ++upperHits;
            hitDistSum += std::max(0.4f, h.distance);
            absMidSum += std::clamp(h.absorptionMid, 0.03f, 0.90f);
            absHfSum += std::clamp(h.absorptionHf, 0.05f, 0.95f);
        }
        if (i >= 1 && i <= 8 && h.hit && h.distance < 25.0f) {
            ++nearWalls;
            if (i <= 4 && h.distance < 18.0f) ++cardinalClose;
        }
    }

    const float enclosure = static_cast<float>(enclosedHits) / static_cast<float>(WorldAcoustics::kEnvProbeCount);
    const float meanFreePath = enclosedHits > 0 ? (hitDistSum / static_cast<float>(enclosedHits)) : 0.0f;
    const float meanAbsMid = enclosedHits > 0 ? (absMidSum / static_cast<float>(enclosedHits)) : 0.35f;
    const float meanAbsHf = enclosedHits > 0 ? (absHfSum / static_cast<float>(enclosedHits)) : 0.50f;

    AcousticEnvironment env = AcousticEnvironment::Open;
    float targetSend = 0.06f;
    float roofShelter = 0.0f;
    if (sky.hit && sky.distance < 16.0f) {
        roofShelter = std::clamp(1.0f - sky.distance / 16.0f, 0.2f, 1.0f);
        // Walls and roof, not the ground every outdoor probe also hits: the
        // horizon and upward probes (0..12) tell a room from a porch.
        const float upperEnclosure = static_cast<float>(upperHits) / 13.0f;
        if (cardinalClose >= 3 || upperEnclosure >= 0.65f) {
            env = AcousticEnvironment::Interior;
            targetSend = 0.48f + 0.22f * std::clamp(enclosure, 0.0f, 1.0f);
        } else {
            env = AcousticEnvironment::Canopy;
            targetSend = 0.18f + 0.08f * static_cast<float>(cardinalClose);
        }
    } else if (nearWalls >= 2) {
        env = AcousticEnvironment::StreetCanyon;
        targetSend = 0.28f;
    }

    // Eyring/Sabine RT60 from spherical mean free path & mean surface absorption.
    float rt60 = 0.18f;
    if (enclosedHits > 0 && enclosure >= 0.20f) {
        const float eyringDen = std::max(0.05f, -std::log(1.0f - std::clamp(meanAbsMid, 0.03f, 0.90f)));
        // Mean free path l_bar = 4V/S => RT60 = 0.161 * (V/S) / (-ln(1-a)) = 0.04025 * l_bar / eyringDen,
        // boosted for enclosed reverberant rooms so a 6m stone chamber yields ~1.2-2.0s RT60.
        const float rawRt60 = (0.161f * meanFreePath) / eyringDen;
        rt60 = std::clamp(rawRt60 * std::clamp(enclosure * 1.15f, 0.18f, 1.0f), 0.15f, 4.5f);
    }

    out.environment = env;
    out.reverbSend = std::clamp(targetSend * reverbGain, 0.0f, 1.0f);
    out.roofShelter = roofShelter;
    out.rt60Sec = rt60;
    out.roomSize = std::clamp((rt60 - 0.12f) / 3.0f, 0.08f, 0.95f);
    out.hfDamping = std::clamp(0.15f + 0.80f * meanAbsHf, 0.12f, 0.92f);
    out.meanFreePathM = meanFreePath;
    out.enclosure = enclosure;
    return out;
}

} // namespace

uint64_t WorldAcoustics::computeSceneGeometryGen() const {
    uint64_t h = 0xcbf29ce484222325ULL;
    if (scene::SceneGraph* g = sceneAudioSync_ ? sceneAudioSync_->activeSceneGraph() : nullptr) {
        if (g->root()) hashSceneGeometry(g->root(), h);
    }
    if (grid_.valid()) {
        h = hashMix(h, static_cast<uint64_t>(grid_.dims[0]) ^ (static_cast<uint64_t>(grid_.dims[1]) << 16));
    }
    return h;
}

void WorldAcoustics::invalidateGeometryCache() {
    gpuEnvReady_ = false;
    gpuTargetHits_.clear();
    pendingGpuBatches_.clear();
    // Reset smoothing initialization so topology changes (e.g. carving a doorway) take effect immediately.
    for (auto& [_, st] : emitterState_) st.initialized = false;
    for (auto& [_, st] : playbackState_) st.initialized = false;
    envInitialized_ = false;
}

EnvironmentProbeResult WorldAcoustics::probeEnvironmentAt(const WorldAudio& worldAudio,
                                                          const float lPos[3]) const {
    AcousticRayHit hits[kEnvProbeCount];
    for (int i = 0; i < kEnvProbeCount; ++i) {
        const float maxD = (i == 0 || (i >= 9 && i <= 12)) ? 30.0f : 45.0f;
        hits[i] = raycast(worldAudio, lPos, kEnvDirs[i], maxD);
    }
    return computeEnvFromHits(hits, cfg_.reverbGain);
}

void WorldAcoustics::pollGpuAcoustics() {
    scene::SceneGraph* g = sceneAudioSync_ ? sceneAudioSync_->activeSceneGraph() : nullptr;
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

    // Drop stale GPU ray batches produced before a voxel/scene geometry mutation.
    if (it->geometryGen != lastGeometryGen_) {
        pendingGpuBatches_.erase(
            std::remove_if(pendingGpuBatches_.begin(), pendingGpuBatches_.end(),
                           [doneBatchId](const PendingGpuBatch& b) { return b.batchId <= doneBatchId; }),
            pendingGpuBatches_.end());
        return;
    }

    auto toAcoustic = [](const scene::RtRayQueryHit& rh) -> AcousticRayHit {
        AcousticRayHit out;
        if (rh.hit && rh.distance > 1e-3f) {
            out.hit = true;
            out.distance = rh.distance;
            out.normal[0] = rh.normal[0]; out.normal[1] = rh.normal[1]; out.normal[2] = rh.normal[2];
            out.transmission = rh.transmission;
            if (rh.transmission > 0.1f) {
                out.absorptionMid = 0.45f;
                out.absorptionHf = 0.65f;
            }
        }
        return out;
    };

    if (hits.size() >= static_cast<size_t>(kEnvProbeCount)) {
        for (int i = 0; i < kEnvProbeCount; ++i) {
            gpuEnvHits_[static_cast<size_t>(i)] = toAcoustic(hits[static_cast<size_t>(i)]);
        }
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
                                       const float lPos[3], float maxR, uint64_t geomGen) {
    scene::SceneGraph* g = sceneAudioSync_ ? sceneAudioSync_->activeSceneGraph() : nullptr;
    if (!g || !g->renderer().hasGpuRayWorld()) return;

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

    for (int i = 0; i < kEnvProbeCount; ++i) {
        pushRay(lPos, kEnvDirs[i], (i == 0 || (i >= 9 && i <= 12)) ? 30.0f : 45.0f);
    }

    struct QueueEntry {
        uint64_t key = 0;
        float pos[3] = {};
        float sizeMetres = 0.6f;
    };
    std::vector<QueueEntry> allEntries;
    const auto targets = worldAudio.voicedTargets();
    std::unordered_set<int> owned;
    for (const auto& t : targets) {
        owned.insert(t.playbackId);
        allEntries.push_back({static_cast<uint64_t>(t.emitterId), {t.pos[0], t.pos[1], t.pos[2]}, t.sizeMetres});
    }
    if (audio) {
        for (const auto& pb : audio->activeSpatialPlaybacks()) {
            if (!pb.playing || owned.count(pb.instanceId) > 0) continue;
            allEntries.push_back({0x8000000000000000ull | static_cast<uint64_t>(static_cast<uint32_t>(pb.instanceId)),
                                  {pb.pos[0], pb.pos[1], pb.pos[2]}, 0.6f});
        }
    }

    PendingGpuBatch batch;
    batch.geometryGen = geomGen;
    const size_t totalE = allEntries.size();
    const size_t batchCap = std::min<size_t>(totalE, 8u);
    for (size_t k = 0; k < batchCap; ++k) {
        const QueueEntry& qe = allEntries[(gpuRrCursor_ + k) % totalE];
        PendingGpuTarget pt;
        pt.key = qe.key;
        pt.rayOffset = static_cast<int>(rays.size());
        std::memcpy(pt.lPos, lPos, sizeof(pt.lPos));
        std::memcpy(pt.pos, qe.pos, sizeof(pt.pos));

        float toEmit[3] = {qe.pos[0] - lPos[0], qe.pos[1] - lPos[1], qe.pos[2] - lPos[2]};
        const float dist = norm3(toEmit);
        pt.dist = dist;
        const float margin = std::clamp(0.35f * qe.sizeMetres + 0.08f, 0.08f, std::min(1.5f, dist * 0.35f));
        pt.margin = margin;

        float refUp[3] = {0.0f, 1.0f, 0.0f};
        if (std::fabs(dot3(toEmit, refUp)) > 0.92f) { refUp[0] = 1.0f; refUp[1] = 0.0f; }
        float tangU[3], tangV[3];
        cross3(toEmit, refUp, tangU); norm3(tangU);
        cross3(tangU, toEmit, tangV); norm3(tangV);

        const float ap = std::clamp(0.45f * qe.sizeMetres, 0.15f, 1.8f);
        const float offsets[4][2] = {{0.0f, 0.0f}, {ap, 0.0f}, {-0.5f * ap, 0.866f * ap}, {-0.5f * ap, -0.866f * ap}};
        for (int r = 0; r < 4; ++r) {
            float aim[3] = {
                qe.pos[0] + tangU[0] * offsets[r][0] + tangV[0] * offsets[r][1] - lPos[0],
                qe.pos[1] + tangU[1] * offsets[r][0] + tangV[1] * offsets[r][1] - lPos[1],
                qe.pos[2] + tangU[2] * offsets[r][0] + tangV[2] * offsets[r][1] - lPos[2],
            };
            const float rDist = norm3(aim);
            pushRay(lPos, aim, dist > 0.25f ? (rDist - margin) : 0.0f);
        }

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
            float d2[3] = {qe.pos[0] - apx[pi][0], qe.pos[1] - apx[pi][1], qe.pos[2] - apx[pi][2]};
            const float dAS = norm3(d2);
            pushRay(apx[pi], d2, dist > 0.25f && dAS > margin + 0.08f ? (dAS - margin) : 0.0f);
        }
        for (int p = 0; p < 6; ++p) pushRay(qe.pos, kReflDirs[p], maxR);
        batch.targets.push_back(pt);
    }
    if (totalE > 0) gpuRrCursor_ = (gpuRrCursor_ + batchCap) % totalE;

    const uint64_t bid = g->renderer().queueAsyncRays(rays, 1u);
    if (bid != 0) {
        batch.batchId = bid;
        if (pendingGpuBatches_.size() >= 6) pendingGpuBatches_.erase(pendingGpuBatches_.begin());
        pendingGpuBatches_.push_back(std::move(batch));
    }
}

void WorldAcoustics::updateEnvironment(const WorldAudio& worldAudio, broaudio::Engine* audio,
                                       float dtSec, int& raysUsed) {
    float lPos[3], lFwd[3], lUp[3];
    worldAudio.listenerPose(lPos, lFwd, lUp);

    AcousticRayHit hits[kEnvProbeCount];
    for (int i = 0; i < kEnvProbeCount; ++i) {
        const float maxD = (i == 0 || (i >= 9 && i <= 12)) ? 30.0f : 45.0f;
        if (gpuEnvReady_) {
            AcousticRayHit best = gpuEnvHits_[static_cast<size_t>(i)];
            const float cap = best.hit ? std::min(best.distance, maxD) : maxD;
            const auto extra = raycastDynAndOcc(worldAudio, lPos, kEnvDirs[i], cap);
            if (extra.hit && (!best.hit || extra.distance < best.distance)) best = extra;
            hits[i] = best;
        } else {
            hits[i] = raycast(worldAudio, lPos, kEnvDirs[i], maxD);
        }
        ++raysUsed;
    }

    const EnvironmentProbeResult env = computeEnvFromHits(hits, cfg_.reverbGain);
    const float effDt = dtSec > 1e-4f ? dtSec : (1.0f / 60.0f);
    if (!envInitialized_) {
        smoothedReverbSend_ = env.reverbSend;
        smoothedRt60_ = env.rt60Sec;
        smoothedRoomSize_ = env.roomSize;
        smoothedHfDamping_ = env.hfDamping;
        envInitialized_ = true;
    } else {
        const float alpha = std::clamp(effDt * 8.0f, 0.0f, 1.0f);
        smoothedReverbSend_ += (env.reverbSend - smoothedReverbSend_) * alpha;
        smoothedRt60_ += (env.rt60Sec - smoothedRt60_) * alpha;
        smoothedRoomSize_ += (env.roomSize - smoothedRoomSize_) * alpha;
        smoothedHfDamping_ += (env.hfDamping - smoothedHfDamping_) * alpha;
    }

    if (audio) {
        const int busReverb = worldAudio.stats().busReverb;
        if (busReverb > 0) {
            audio->setBusReverbEnabled(busReverb, true);
            audio->setBusReverbRoomSize(busReverb, smoothedRoomSize_);
            audio->setBusReverbDamping(busReverb, smoothedHfDamping_);
        }
    }

    stats_.environment = env.environment;
    stats_.reverbSend = smoothedReverbSend_;
    stats_.roofShelter = env.roofShelter;
    stats_.rt60Sec = smoothedRt60_;
    stats_.roomSize = smoothedRoomSize_;
    stats_.hfDamping = smoothedHfDamping_;
    stats_.meanFreePathM = env.meanFreePathM;
    stats_.enclosure = env.enclosure;
}

void WorldAcoustics::tick(WorldAudio& worldAudio, broaudio::Engine* audio, float dtSec) {
    stats_.enabled = cfg_.enabled;
    stats_.raysCastLastFrame = 0;
    if (!cfg_.enabled || !audio) return;

    const uint64_t curGeomGen = computeSceneGeometryGen();
    if (curGeomGen != lastGeometryGen_) {
        lastGeometryGen_ = curGeomGen;
        invalidateGeometryCache();
    }
    stats_.geometryGen = curGeomGen;

    pollGpuAcoustics();

    int raysUsed = 0;
    updateEnvironment(worldAudio, audio, dtSec, raysUsed);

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
    const int rayBudget = std::max(32, cfg_.rayBudgetPerFrame);
    const float effDt = dtSec > 1e-4f ? dtSec : (1.0f / 60.0f);

    auto smoothOcc = [&](EmitterAcousticState& st, float targetOcc) {
        if (!st.initialized) {
            st.occlusion = targetOcc;
            st.initialized = true;
        } else {
            const float alpha = std::clamp(effDt * 12.0f, 0.0f, 1.0f);
            st.occlusion += (targetOcc - st.occlusion) * alpha;
        }
    };

    const auto targets = worldAudio.voicedTargets();
    std::unordered_set<int> ownedPlaybacks;
    ownedPlaybacks.reserve(targets.size() * 2 + 4);
    for (const auto& t : targets) ownedPlaybacks.insert(t.playbackId);

    const size_t nTargets = targets.size();
    size_t visited = 0;
    while (visited < nTargets && raysUsed + 10 <= rayBudget) {
        const auto& t = targets[rrCursor_ % nTargets];
        rrCursor_ = (rrCursor_ + 1) % nTargets;
        ++visited;

        auto& st = emitterState_[t.emitterId];
        const uint64_t tKey = static_cast<uint64_t>(t.emitterId);
        const GpuTargetCache* gc = nullptr;
        if (auto it = gpuTargetHits_.find(tKey); it != gpuTargetHits_.end() && it->second.valid) gc = &it->second;

        float dist = 0.0f;
        const float targetOcc = evalTargetOcclusion(worldAudio, gc, lPos, t.pos, t.sizeMetres,
                                                    raysUsed, rayBudget, st.diffracted, st.diffractionDeltaM, dist);
        smoothOcc(st, targetOcc);
        worldAudio.setEmitterOcclusion(t.emitterId, st.occlusion);
        audio->setPlaybackSpatialOcclusion(t.playbackId, st.occlusion);

        broaudio::EarlyReflectionTap outTaps[broaudio::kMaxEarlyReflections];
        const int keepN = evalTargetReflections(worldAudio, gc, lPos, lRight, t.pos, dist,
                                                t.sizeMetres, cSound, sr, raysUsed, outTaps);
        audio->setPlaybackEarlyReflections(t.playbackId, keepN > 0 ? outTaps : nullptr, keepN);
        st.tapCount = keepN;
    }

    // Unified spatial playback bridge: handles BOTH standalone AudioContext playbacks
    // AND SceneAudioSync-attached playbacks with full diffraction, validated early reflections, and reverb.
    int bridgedCount = 0;
    int bridgedTaps = 0;
    float bridgedOccSum = 0.0f;
    int bridgedDiffCount = 0;
    float bridgedDiffSum = 0.0f;
    if (sceneAudioSync_ && sceneAudioSync_->activeSceneGraph() != nullptr) {
        const auto activePbs = audio->activeSpatialPlaybacks();
        std::unordered_set<int> liveIds;
        liveIds.reserve(activePbs.size() * 2 + 4);
        for (const auto& pb : activePbs) {
            if (!pb.playing || ownedPlaybacks.count(pb.instanceId) > 0) continue;
            liveIds.insert(pb.instanceId);
            auto& st = playbackState_[pb.instanceId];
            if (raysUsed + 4 <= rayBudget) {
                const uint64_t pKey = 0x8000000000000000ull | static_cast<uint64_t>(static_cast<uint32_t>(pb.instanceId));
                const GpuTargetCache* gc = nullptr;
                if (auto it = gpuTargetHits_.find(pKey); it != gpuTargetHits_.end() && it->second.valid) gc = &it->second;
                float dist = 0.0f;
                const float targetOcc = evalTargetOcclusion(worldAudio, gc, lPos, pb.pos, 0.6f,
                                                            raysUsed, rayBudget, st.diffracted, st.diffractionDeltaM, dist);
                smoothOcc(st, targetOcc);
                if (raysUsed + 6 <= rayBudget) {
                    broaudio::EarlyReflectionTap outTaps[broaudio::kMaxEarlyReflections];
                    const int keepN = evalTargetReflections(worldAudio, gc, lPos, lRight, pb.pos, dist,
                                                            0.6f, cSound, sr, raysUsed, outTaps);
                    audio->setPlaybackEarlyReflections(pb.instanceId, keepN > 0 ? outTaps : nullptr, keepN);
                    st.tapCount = keepN;
                }
            }
            if (st.initialized) {
                audio->setPlaybackSpatialOcclusion(pb.instanceId, st.occlusion);
                if (busReverb > 0) {
                    audio->setPlaybackSend(pb.instanceId, busReverb, smoothedReverbSend_, 0.04f);
                }
                ++bridgedCount;
                bridgedTaps += st.tapCount;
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

    int totalTaps = bridgedTaps;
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

    queueGpuAcoustics(worldAudio, audio, lPos, std::max(2.0f, cfg_.maxReflectionDistanceM), curGeomGen);
}

} // namespace bro::engine
