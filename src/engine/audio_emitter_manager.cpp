#include "engine/audio_emitter_manager.h"
#include "engine/audio_acoustics.h"
#include "engine/audio_dynamics_bridge.h"

#include <broaudio/engine.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace bro::engine {

namespace {

uint64_t clusterCellKey(uint16_t matId, int32_t cx, int32_t cy, int32_t cz) {
    const uint64_t m = static_cast<uint64_t>(matId & 0x3FFu);
    const uint64_t x = static_cast<uint64_t>(static_cast<uint32_t>(cx + (1 << 17)) & 0x3FFFFu);
    const uint64_t y = static_cast<uint64_t>(static_cast<uint32_t>(cy + (1 << 17)) & 0x3FFFFu);
    const uint64_t z = static_cast<uint64_t>(static_cast<uint32_t>(cz + (1 << 17)) & 0x3FFFFu);
    return (m << 54) | (x << 36) | (y << 18) | z;
}

uint64_t mix64(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h;
}

// Material, clock, shape, half-octave of size, and kContactCellM cell of a contact point.
uint64_t contactCellKey(uint16_t materialId, uint32_t clockId, dynamics::BodyShape shape,
                        float sizeMetres, const float pos[3]) {
    const auto cell = [](float v) {
        return static_cast<int64_t>(std::floor(v / WorldAudio::kContactCellM));
    };
    const auto sizeBucket = static_cast<int64_t>(std::lround(std::log2(sizeMetres) * 2.0f));
    uint64_t h = 0x51ED270B27C3A9F1ull;
    h = mix64(h, materialId);
    h = mix64(h, clockId);
    h = mix64(h, static_cast<uint64_t>(shape));
    h = mix64(h, static_cast<uint64_t>(sizeBucket));
    h = mix64(h, static_cast<uint64_t>(cell(pos[0])));
    h = mix64(h, static_cast<uint64_t>(cell(pos[1])));
    h = mix64(h, static_cast<uint64_t>(cell(pos[2])));
    return h;
}

float dist3(const float a[3], const float b[3]) {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

} // namespace

WorldAudio::WorldAudio()
    : dynamics_(std::make_unique<DynamicsAudioBridge>()),
      acoustics_(std::make_unique<WorldAcoustics>()) {}
WorldAudio::~WorldAudio() = default;

void WorldAudio::setListenerPose(const float pos[3], const float fwd[3], const float up[3], const float vel[3]) {
    for (int i = 0; i < 3; ++i) {
        listenerPos_[i] = pos[i];
        listenerFwd_[i] = fwd[i];
        listenerUp_[i] = up[i];
        listenerVel_[i] = vel[i];
    }
}

void WorldAudio::listenerPosition(float out[3]) const noexcept {
    out[0] = listenerPos_[0];
    out[1] = listenerPos_[1];
    out[2] = listenerPos_[2];
}

void WorldAudio::listenerPose(float pos[3], float fwd[3], float up[3]) const noexcept {
    for (int i = 0; i < 3; ++i) {
        pos[i] = listenerPos_[i];
        fwd[i] = listenerFwd_[i];
        up[i] = listenerUp_[i];
    }
}

uint32_t WorldAudio::createEmitter(const EmitterDesc& desc) {
    const uint16_t materialId = materials_.findOrDefault(desc.material);
    const float sizeMetres = std::clamp(desc.sizeMetres, 0.05f, 32.0f);
    uint64_t contactKey = 0;
    if (desc.autoPrune) {
        contactKey = contactCellKey(materialId, desc.clockId, desc.shape, sizeMetres, desc.position);
        auto hit = contactEmitters_.find(contactKey);
        if (hit != contactEmitters_.end()) {
            auto eit = emitters_.find(hit->second);
            if (eit != emitters_.end() && eit->second.materialId == materialId &&
                eit->second.clockId == desc.clockId && eit->second.shape == desc.shape) {
                eit->second.lastActiveSec = lastSimTime_;
                return eit->second.id;
            }
        }
    }
    const uint32_t id = nextEmitterId_++;
    Emitter e;
    e.id = id;
    e.materialId = materialId;
    e.shape = desc.shape;
    e.sizeMetres = sizeMetres;
    e.contactKey = contactKey;
    if (desc.autoPrune) contactEmitters_[contactKey] = id;
    e.massKg = std::max(0.0f, desc.massKg);
    e.explicitMass = desc.explicitMass;
    if (materials_.hearsStop(materialId, e.shape, e.massKg)) materials_.prepareStops(materialId);
    for (int i = 0; i < 3; ++i) {
        e.pos[i] = desc.position[i];
        e.vel[i] = desc.velocity[i];
    }
    e.clockId = desc.clockId;
    e.autoPrune = desc.autoPrune;
    e.lastActiveSec = lastSimTime_;
    emitters_.emplace(id, std::move(e));
    return id;
}

void WorldAudio::destroyEmitter(uint32_t emitterId) {
    auto it = emitters_.find(emitterId);
    if (it == emitters_.end()) return;
    if (it->second.voiceSlot >= 0 && static_cast<size_t>(it->second.voiceSlot) < voicePool_.size()) {
        voicePool_[static_cast<size_t>(it->second.voiceSlot)].ownerEmitterId = 0;
    }
    eraseEmitter(it);
}

void WorldAudio::eraseEmitter(std::unordered_map<uint32_t, Emitter>::iterator it) {
    if (it->second.autoPrune) {
        auto c = contactEmitters_.find(it->second.contactKey);
        if (c != contactEmitters_.end() && c->second == it->first) contactEmitters_.erase(c);
    }
    emitters_.erase(it);
}

bool WorldAudio::hasEmitter(uint32_t emitterId) const {
    return emitters_.find(emitterId) != emitters_.end();
}

void WorldAudio::setEmitterPose(uint32_t emitterId, const float pos[3], const float vel[3]) {
    auto it = emitters_.find(emitterId);
    if (it == emitters_.end()) return;
    for (int i = 0; i < 3; ++i) {
        it->second.pos[i] = pos[i];
        it->second.vel[i] = vel[i];
    }
}

void WorldAudio::setEmitterMaterial(uint32_t emitterId, std::string_view materialName) {
    auto it = emitters_.find(emitterId);
    if (it == emitters_.end()) return;
    const uint16_t newMat = materials_.findOrDefault(materialName);
    it->second.materialId = newMat;
    if (it->second.voiceSlot >= 0 && static_cast<size_t>(it->second.voiceSlot) < voicePool_.size()) {
        VoiceSlot& sl = voicePool_[static_cast<size_t>(it->second.voiceSlot)];
        if (sl.archetype != materials_.get(newMat).archetype) {
            sl.ownerEmitterId = 0;
            it->second.voiceSlot = -1;
        }
    }
}

void WorldAudio::setEmitterGeometry(uint32_t emitterId, float sizeMetres, dynamics::BodyShape shape,
                                    float massKg, bool explicitMass) {
    auto it = emitters_.find(emitterId);
    if (it == emitters_.end()) return;
    it->second.sizeMetres = std::clamp(sizeMetres, 0.05f, 32.0f);
    it->second.shape = shape;
    it->second.massKg = std::max(0.0f, massKg);
    it->second.explicitMass = explicitMass;
}

void WorldAudio::setEmitterOcclusion(uint32_t emitterId, float occlusion) {
    auto it = emitters_.find(emitterId);
    if (it == emitters_.end()) return;
    it->second.occlusion = std::clamp(occlusion, 0.0f, 1.0f);
}

void WorldAudio::setEmitterReverbSend(uint32_t emitterId, float sendAmount) {
    auto it = emitters_.find(emitterId);
    if (it == emitters_.end()) return;
    it->second.reverbSend = std::clamp(sendAmount, 0.0f, 1.0f);
}

float WorldAudio::emitterOcclusion(uint32_t emitterId) const {
    auto it = emitters_.find(emitterId);
    return it != emitters_.end() ? it->second.occlusion : 0.0f;
}

float WorldAudio::emitterReverbSend(uint32_t emitterId) const {
    auto it = emitters_.find(emitterId);
    return it != emitters_.end() ? it->second.reverbSend : 0.0f;
}

void WorldAudio::exciteEmitter(uint32_t emitterId, const EmitterExciteInput& input) {
    auto it = emitters_.find(emitterId);
    if (it == emitters_.end()) return;
    if (!(input.magnitude >= 0.0f) || !std::isfinite(input.magnitude)) return;
    Emitter& e = it->second;
    // Only adopt a contact point before the emitter is actively ringing: yanking
    // an already-voiced emitter across contact corners causes Mach-speed Doppler
    // pitch warping in PropagationDelayBuffer.
    if (input.hasPoint && e.voiceSlot < 0 && e.virtualEnergy < 1e-4f) {
        e.pos[0] = input.point[0];
        e.pos[1] = input.point[1];
        e.pos[2] = input.point[2];
    }
    const bool hasPartner = input.partnerMaterialId < materials_.count();
    float effHardness = input.contactHardness;
    ContactPairAcoustics pair{};
    if (hasPartner) {
        pair = materials_.contactPair(e.materialId, input.partnerMaterialId);
        if (effHardness < 0.0f) effHardness = pair.effectiveHardness;
        e.lastPartnerMaterialId = input.partnerMaterialId;
    }

    const double t = input.simTime >= 0.0 ? input.simTime : clockNow(e.clockId);
    if (e.pending.size() < 16) {
        e.pending.push_back({input.kind, input.magnitude, t, effHardness});
    } else {
        // Full (a shared contact point struck many times in a frame): an impulse joins the
        // latest queued one of its kind, as two strikes that close together sum.
        bool merged = false;
        const bool continuous = input.kind == AudioExciteKind::Slide || input.kind == AudioExciteKind::Roll;
        for (auto p = e.pending.rbegin(); !continuous && p != e.pending.rend(); ++p) {
            if (p->kind != input.kind) continue;
            p->magnitude = std::min(4.0f, p->magnitude + input.magnitude);
            merged = true;
            break;
        }
        if (!merged) ++stats_.droppedExcitations;
    }
    if (input.kind == AudioExciteKind::Slide) {
        e.continuousSlide = input.magnitude;
    } else if (input.kind == AudioExciteKind::Roll) {
        e.continuousRoll = input.magnitude;
    } else {
        e.virtualEnergy = std::min(4.0f, e.virtualEnergy + input.magnitude);
    }
    if (effHardness >= 0.0f) e.lastContactHardness = effHardness;
    e.lastActiveSec = t;

    const uint16_t selfMat = e.materialId;
    const float selfSize = e.sizeMetres;
    const uint32_t selfClock = e.clockId;
    const float selfPos[3] = {e.pos[0], e.pos[1], e.pos[2]};

    if (capturing_) {
        RecordedExcitation rec;
        rec.simTime = t;
        rec.emitterId = e.id;
        rec.materialId = e.materialId;
        rec.partnerMaterialId = input.partnerMaterialId;
        rec.shape = e.shape;
        rec.kind = input.kind;
        rec.sizeMetres = e.sizeMetres;
        rec.massKg = e.massKg;
        rec.explicitMass = e.explicitMass;
        rec.magnitude = input.magnitude;
        rec.contactHardness = effHardness;
        rec.impactSpeed = input.impactSpeed;
        for (int i = 0; i < 3; ++i) {
            rec.position[i] = e.pos[i];
            rec.velocity[i] = e.vel[i];
        }
        capture_.events.push_back(rec);
    }

    // When a single emitter is struck with an explicit `strikerMaterial` (not already voiced
    // as a separate physics body), excite a localized static partner surface response so
    // both colliding materials are heard in the contact.
    if (hasPartner && !input.partnerAlreadyVoiced &&
        input.kind == AudioExciteKind::Impact && input.magnitude >= 0.02f) {
        EmitterDesc pDesc;
        pDesc.material = materials_.get(input.partnerMaterialId).name;
        pDesc.sizeMetres = std::clamp(selfSize * 1.35f, 0.22f, 2.4f);
        pDesc.massKg = 0.0f;
        pDesc.explicitMass = true;
        pDesc.shape = dynamics::BodyShape::Slab;
        pDesc.clockId = selfClock;
        pDesc.autoPrune = true;
        pDesc.position[0] = selfPos[0];
        pDesc.position[1] = selfPos[1];
        pDesc.position[2] = selfPos[2];
        const uint32_t pid = createEmitter(pDesc);
        EmitterExciteInput pEx;
        pEx.kind = AudioExciteKind::Impact;
        pEx.magnitude = input.magnitude * (0.26f + 0.58f * pair.energyShareB);
        pEx.simTime = t;
        pEx.contactHardness = effHardness;
        pEx.partnerMaterialId = selfMat;
        pEx.impactSpeed = input.impactSpeed;
        pEx.partnerAlreadyVoiced = true;
        exciteEmitter(pid, pEx);
    }
}

double WorldAudio::clockNow(uint32_t clockId) const {
    if (timeline_ && clockId != AudioTimeline::kEngineClockId) {
        if (const DrawClockInfo* clk = timeline_->findClock(clockId)) return clk->simTimeSec;
    }
    return lastSimTime_;
}

void WorldAudio::submitClusterEnergy(uint16_t materialId, const float pos[3],
                                     float energy, float eventCount, float meanSizeM) {
    if (!(energy > 1e-5f) || !(eventCount > 0.0f)) return;
    const float cellSz = std::max(1.0f, budget_.clusterCellSize);
    const int32_t cx = static_cast<int32_t>(std::floor(pos[0] / cellSz));
    const int32_t cy = static_cast<int32_t>(std::floor(pos[1] / cellSz));
    const int32_t cz = static_cast<int32_t>(std::floor(pos[2] / cellSz));
    const uint64_t key = clusterCellKey(materialId, cx, cy, cz);
    ClusterCell& cell = clusters_[key];
    cell.materialId = materialId;
    cell.cx = cx; cell.cy = cy; cell.cz = cz;
    const float w = std::max(1e-4f, energy);
    cell.posSum[0] += pos[0] * w;
    cell.posSum[1] += pos[1] * w;
    cell.posSum[2] += pos[2] * w;
    cell.weightSum += w;
    cell.energy = std::min(8.0f, cell.energy + energy);
    cell.rateAccum = std::min(500.0f, cell.rateAccum + eventCount);
    cell.sizeAccum += std::clamp(meanSizeM, 0.05f, 16.0f) * w;
}

void WorldAudio::setBudget(const AudioBudgetConfig& cfg) {
    budget_.maxRealVoices = std::clamp(cfg.maxRealVoices, 1, 256);
    budget_.maxClusterVoices = std::clamp(cfg.maxClusterVoices, 0, 64);
    budget_.cpuBudgetShare = std::clamp(cfg.cpuBudgetShare, 0.02f, 0.90f);
    budget_.clusterCellSize = std::clamp(cfg.clusterCellSize, 2.0f, 100.0f);
    budget_.clusterDistanceM = std::clamp(cfg.clusterDistanceM, 2.0f, 500.0f);
    budget_.maxAudibleDistanceM = std::clamp(cfg.maxAudibleDistanceM, 10.0f, 5000.0f);
}

std::vector<WorldAudio::VoicedTarget> WorldAudio::voicedTargets() const {
    std::vector<VoicedTarget> out;
    out.reserve(voicePool_.size());
    for (const VoiceSlot& s : voicePool_) {
        if (s.ownerEmitterId == 0 || s.playbackId <= 0) continue;
        auto it = emitters_.find(s.ownerEmitterId);
        if (it == emitters_.end()) continue;
        VoicedTarget t;
        t.emitterId = it->second.id;
        t.playbackId = s.playbackId;
        t.pos[0] = it->second.pos[0];
        t.pos[1] = it->second.pos[1];
        t.pos[2] = it->second.pos[2];
        t.sizeMetres = it->second.sizeMetres;
        out.push_back(t);
    }
    return out;
}

void WorldAudio::startCapture(double startSimTime) {
    capturing_ = true;
    capture_ = ReplayCapture{};
    capture_.startSimTime = startSimTime;
    capture_.listenerPos[0] = listenerPos_[0];
    capture_.listenerPos[1] = listenerPos_[1];
    capture_.listenerPos[2] = listenerPos_[2];
}

ReplayCapture WorldAudio::stopCapture() {
    capturing_ = false;
    return capture_;
}

void WorldAudio::ensureBuses(broaudio::Engine* audio) {
    if (!audio || busesInit_) return;
    busesInit_ = true;
    // Create category buses with calibrated dynamics so the master limiter stays a safety net.
    stats_.busImpacts = audio->createBus();
    audio->setBusCompressorEnabled(stats_.busImpacts, true);
    audio->setBusCompressorThreshold(stats_.busImpacts, 0.65f);
    audio->setBusCompressorRatio(stats_.busImpacts, 4.0f);
    audio->setBusCompressorAttack(stats_.busImpacts, 1.5f);
    audio->setBusCompressorRelease(stats_.busImpacts, 90.0f);

    stats_.busContinuous = audio->createBus();
    audio->setBusCompressorEnabled(stats_.busContinuous, true);
    audio->setBusCompressorThreshold(stats_.busContinuous, 0.55f);
    audio->setBusCompressorRatio(stats_.busContinuous, 3.0f);
    audio->setBusCompressorAttack(stats_.busContinuous, 8.0f);
    audio->setBusCompressorRelease(stats_.busContinuous, 160.0f);

    stats_.busFracture = audio->createBus();
    audio->setBusCompressorEnabled(stats_.busFracture, true);
    audio->setBusCompressorThreshold(stats_.busFracture, 0.70f);
    audio->setBusCompressorRatio(stats_.busFracture, 4.5f);
    audio->setBusCompressorAttack(stats_.busFracture, 1.0f);
    audio->setBusCompressorRelease(stats_.busFracture, 110.0f);

    stats_.busClusters = audio->createBus();
    audio->setBusCompressorEnabled(stats_.busClusters, true);
    audio->setBusCompressorThreshold(stats_.busClusters, 0.50f);
    audio->setBusCompressorRatio(stats_.busClusters, 3.5f);
    audio->setBusCompressorAttack(stats_.busClusters, 12.0f);
    audio->setBusCompressorRelease(stats_.busClusters, 200.0f);

    stats_.busReverb = audio->createBus();
    audio->setBusReverbEnabled(stats_.busReverb, true);
    audio->setBusReverbRoomSize(stats_.busReverb, 0.78f);
    audio->setBusReverbDamping(stats_.busReverb, 0.45f);
    audio->setBusReverbMix(stats_.busReverb, 1.0f);
    audio->setBusGain(stats_.busReverb, 0.65f);

    // Ensure engine spatial defaults support physical distance propagation and HRTF.
    audio->setSpatialMetresPerUnit(1.0f);
    audio->setSpatialMaxPropagationDelay(1.5f);
    audio->setSpatialPanningModel(hrtfEnabled_);
}

void WorldAudio::setSpatialHrtf(bool enabled, broaudio::Engine* audio) {
    hrtfEnabled_ = enabled;
    if (audio) audio->setSpatialPanningModel(enabled);
}

int WorldAudio::spawnArchetypeVoice(broaudio::Engine* audio, AudioMaterialArchetype arch, uint32_t seed) {
    const auto& graph = materials_.bodyGraph(arch);
    if (!graph) return -1;
    // Pick any built-in material matching `arch` for initial default trigger params.
    uint16_t initMat = 0;
    for (size_t i = 0; i < materials_.count(); ++i) {
        if (materials_.get(static_cast<uint16_t>(i)).archetype == arch) {
            initMat = static_cast<uint16_t>(i);
            break;
        }
    }
    broaudio::Engine::SynthPlayOptions po;
    po.persistent = true;
    po.spatial = true;
    po.gain = 0.0f;
    po.busId = stats_.busImpacts;
    po.trigger = materials_.buildBodyTrigger(initMat, 1.0f, dynamics::BodyShape::Box, -1.0f, seed);
    const int pb = audio->playSynth(graph, po);
    if (pb <= 0) return -1;
    audio->setPlaybackSpatialRefDistance(pb, 2.0f);
    audio->setPlaybackSpatialMaxDistance(pb, budget_.maxAudibleDistanceM);
    audio->setPlaybackSpatialRolloff(pb, 1.0f);
    audio->setPlaybackSpatialAirAbsorption(pb, true, /*waitForTable=*/false);
    audio->setPlaybackSpatialPropagationDelay(pb, true);
    return pb;
}

int WorldAudio::acquireVoiceSlot(broaudio::Engine* audio, AudioMaterialArchetype arch, bool wantFar) {
    // 1. Prefer an unowned slot matching both archetype and distance tier.
    for (size_t i = 0; i < voicePool_.size(); ++i) {
        if (voicePool_[i].ownerEmitterId == 0 &&
            voicePool_[i].archetype == arch &&
            voicePool_[i].farTier == wantFar) {
            return static_cast<int>(i);
        }
    }
    // 2. Any unowned slot matching the archetype (keeps SIMD batching intact).
    for (size_t i = 0; i < voicePool_.size(); ++i) {
        if (voicePool_[i].ownerEmitterId == 0 && voicePool_[i].archetype == arch) {
            return static_cast<int>(i);
        }
    }
    // 3. Grow the pool if below maxRealVoices.
    if (static_cast<int>(voicePool_.size()) < budget_.maxRealVoices) {
        const int pb = spawnArchetypeVoice(audio, arch, static_cast<uint32_t>(voicePool_.size() + 1));
        if (pb <= 0) return -1;
        VoiceSlot slot;
        slot.playbackId = pb;
        slot.archetype = arch;
        slot.farTier = wantFar;
        voicePool_.push_back(slot);
        return static_cast<int>(voicePool_.size() - 1);
    }
    // 4. Pool is full: repurpose an unowned slot of another archetype in-place.
    for (size_t i = 0; i < voicePool_.size(); ++i) {
        if (voicePool_[i].ownerEmitterId == 0) {
            if (voicePool_[i].playbackId > 0) audio->stopPlayback(voicePool_[i].playbackId);
            const int pb = spawnArchetypeVoice(audio, arch, static_cast<uint32_t>(i + 1));
            if (pb <= 0) {
                voicePool_[i].playbackId = -1;
                return -1;
            }
            VoiceSlot fresh;
            fresh.playbackId = pb;
            fresh.archetype = arch;
            fresh.farTier = wantFar;
            voicePool_[i] = fresh;
            return static_cast<int>(i);
        }
    }
    return -1;
}

void WorldAudio::configureSlotForEmitter(broaudio::Engine* audio, VoiceSlot& slot,
                                         const Emitter& e, float hardness, bool snapState) {
    const float h = hardness >= 0.0f ? hardness : materials_.get(e.materialId).hardness;
    const bool needsReconfig =
        slot.configuredMat != e.materialId ||
        slot.configuredRev != materials_.revision(e.materialId) ||
        slot.configuredPartnerMat != e.lastPartnerMaterialId ||
        slot.configuredShape != e.shape ||
        std::fabs(slot.configuredSize - e.sizeMetres) > 0.04f * std::max(0.2f, slot.configuredSize) ||
        std::fabs(slot.configuredHardness - h) > 0.08f ||
        std::fabs(slot.configuredMass - e.massKg) > 0.1f * std::max(0.1f, slot.configuredMass);
    if (needsReconfig) {
        const auto trig = materials_.buildBodyTrigger(
            e.materialId, e.sizeMetres, e.shape, h, e.id + 1u, e.massKg, true, e.lastPartnerMaterialId);
        slot.configuredMass = e.massKg;
        slot.configuredPartnerMat = e.lastPartnerMaterialId;
        audio->reconfigureSynth(slot.playbackId, trig);
        slot.configuredMat = e.materialId;
        slot.configuredShape = e.shape;
        slot.configuredSize = e.sizeMetres;
        slot.configuredHardness = h;
        slot.configuredRev = materials_.revision(e.materialId);
    }
    audio->setPlaybackSpatialPosition(slot.playbackId, e.pos[0], e.pos[1], e.pos[2]);
    audio->setPlaybackSpatialVelocity(slot.playbackId, e.vel[0], e.vel[1], e.vel[2]);
    audio->setPlaybackSpatialOcclusion(slot.playbackId, e.occlusion);
    if (snapState) {
        // Freshly assigned pooled voice slot: clear stale delay-line / air / HRTF /
        // resonator state and snap gain immediately (0.0 s) so sub-ms impact transients
        // neither slew from a prior emitter's distance nor get muted by an 8 ms fade-in.
        audio->resetPlaybackSpatialState(slot.playbackId, /*clearSynthState=*/true);
    }
    const float refGain = materials_.referenceGain(e.materialId);
    audio->setPlaybackGain(slot.playbackId, refGain, snapState ? 0.0f : 0.008f);
    slot.muted = false;
    if (stats_.busReverb > 0) {
        audio->setPlaybackSend(slot.playbackId, stats_.busReverb, e.reverbSend, snapState ? 0.0f : 0.04f);
    }
}

void WorldAudio::releaseVoice(broaudio::Engine* audio, Emitter& e) {
    if (e.voiceSlot < 0) return;
    VoiceSlot& sl = voicePool_[static_cast<size_t>(e.voiceSlot)];
    if (audio && sl.playbackId > 0) {
        audio->setPlaybackGain(sl.playbackId, 0.0f, 0.015f);
        audio->exciteSynth(sl.playbackId, {0, 1, broaudio::SynthExciteMode::Continuous, 0.0f});
        audio->exciteSynth(sl.playbackId, {0, 2, broaudio::SynthExciteMode::Continuous, 0.0f});
        audio->setPlaybackEarlyReflections(sl.playbackId, nullptr, 0);
    }
    sl.ownerEmitterId = 0;
    sl.muted = true;
    e.voiceSlot = -1;
}

void WorldAudio::updateClusters(broaudio::Engine* audio, float dtSec) {
    if (!audio || budget_.maxClusterVoices <= 0) {
        clusters_.clear();
        stats_.clusteredVoices = 0;
        return;
    }

    // Rank active clusters by audibility.
    struct RankedCluster {
        uint64_t key;
        float score;
        float dist;
    };
    std::vector<RankedCluster> ranked;
    ranked.reserve(clusters_.size());
    const float decay = std::exp(-dtSec / 0.25f);
    for (auto it = clusters_.begin(); it != clusters_.end();) {
        ClusterCell& c = it->second;
        c.energy *= decay;
        c.rateAccum *= decay;
        if (c.energy < 0.003f && c.smoothedGain < 0.002f) {
            if (c.playbackId > 0) {
                audio->setPlaybackGain(c.playbackId, 0.0f, 0.02f);
                freeClusterPbs_.push_back(c.playbackId);
            }
            it = clusters_.erase(it);
            continue;
        }
        float pos[3];
        if (c.weightSum > 1e-5f) {
            const float invW = 1.0f / c.weightSum;
            pos[0] = c.posSum[0] * invW;
            pos[1] = c.posSum[1] * invW;
            pos[2] = c.posSum[2] * invW;
        } else {
            const float cs = budget_.clusterCellSize;
            pos[0] = (static_cast<float>(c.cx) + 0.5f) * cs;
            pos[1] = (static_cast<float>(c.cy) + 0.5f) * cs;
            pos[2] = (static_cast<float>(c.cz) + 0.5f) * cs;
        }
        const float d = dist3(pos, listenerPos_);
        const float falloff = 2.0f / (2.0f + std::max(0.0f, d - 2.0f));
        ranked.push_back({it->first, c.energy * falloff, d});
        ++it;
    }

    std::sort(ranked.begin(), ranked.end(), [](const RankedCluster& a, const RankedCluster& b) {
        return a.score > b.score;
    });

    int activeClusters = 0;
    for (size_t i = 0; i < ranked.size(); ++i) {
        ClusterCell& c = clusters_[ranked[i].key];
        const bool keep = static_cast<int>(i) < budget_.maxClusterVoices && c.energy >= 0.004f;
        if (!keep) {
            if (c.playbackId > 0) {
                audio->setPlaybackGain(c.playbackId, 0.0f, 0.02f);
                freeClusterPbs_.push_back(c.playbackId);
                c.playbackId = -1;
                c.smoothedGain = 0.0f;
            }
            continue;
        }
        float pos[3];
        const float invW = c.weightSum > 1e-5f ? (1.0f / c.weightSum) : 0.0f;
        if (invW > 0.0f) {
            pos[0] = c.posSum[0] * invW;
            pos[1] = c.posSum[1] * invW;
            pos[2] = c.posSum[2] * invW;
        } else {
            const float cs = budget_.clusterCellSize;
            pos[0] = (static_cast<float>(c.cx) + 0.5f) * cs;
            pos[1] = (static_cast<float>(c.cy) + 0.5f) * cs;
            pos[2] = (static_cast<float>(c.cz) + 0.5f) * cs;
        }
        const float meanSz = invW > 0.0f ? (c.sizeAccum * invW) : 0.4f;
        const float rateHz = std::clamp(c.rateAccum / std::max(0.016f, dtSec), 4.0f, 200.0f);
        if (c.playbackId <= 0) {
            if (!freeClusterPbs_.empty()) {
                c.playbackId = freeClusterPbs_.back();
                freeClusterPbs_.pop_back();
            } else {
                broaudio::Engine::SynthPlayOptions po;
                po.persistent = true;
                po.spatial = true;
                po.gain = 0.0f;
                po.busId = stats_.busClusters;
                po.trigger = materials_.buildClusterTrigger(c.materialId, rateHz, c.energy, meanSz,
                                                            static_cast<uint32_t>(ranked[i].key));
                c.playbackId = audio->playSynth(materials_.clusterGraph(), po);
                if (c.playbackId > 0) {
                    audio->setPlaybackSpatialRefDistance(c.playbackId, 6.0f);
                    audio->setPlaybackSpatialMaxDistance(c.playbackId, budget_.maxAudibleDistanceM);
                    audio->setPlaybackSpatialAirAbsorption(c.playbackId, true, /*waitForTable=*/false);
                    audio->setPlaybackSpatialPropagationDelay(c.playbackId, true);
                }
            }
        }
        if (c.playbackId > 0) {
            const auto trig = materials_.buildClusterTrigger(c.materialId, rateHz, c.energy, meanSz,
                                                             static_cast<uint32_t>(ranked[i].key));
            audio->reconfigureSynth(c.playbackId, trig);
            const float targetGain = std::clamp(std::sqrt(c.energy) * 0.45f * materials_.referenceGain(c.materialId),
                                                0.0f, 1.5f);
            c.smoothedGain += (targetGain - c.smoothedGain) * std::clamp(dtSec * 12.0f, 0.0f, 1.0f);
            audio->setPlaybackGain(c.playbackId, c.smoothedGain, 0.025f);
            audio->setPlaybackSpatialPosition(c.playbackId, pos[0], pos[1], pos[2]);
            ++activeClusters;
        }
        // Softly decay positional accumulator so cluster center tracks moving rubble.
        c.posSum[0] *= 0.6f; c.posSum[1] *= 0.6f; c.posSum[2] *= 0.6f;
        c.sizeAccum *= 0.6f;
        c.weightSum *= 0.6f;
    }
    stats_.clusteredVoices = activeClusters;
}

void WorldAudio::tick(broaudio::Engine* audio, AudioTimeline& timeline, double simTimeSec, float dtSec) {
    lastSimTime_ = simTimeSec;
    timeline_ = &timeline;
    const float dt = std::clamp(dtSec, 0.0f, 0.25f);

    if (audio) {
        ensureBuses(audio);
        // The air table is fitted on a thread (voices are heard without air until it
        // is published), so no frame waits for it.
        audio->prepareAirTable();
        // Immediately silence any pooled voice slots orphaned by destroyEmitter()
        // or setEmitterMaterial() so destroyed sliding/rolling bodies never keep roaring.
        for (VoiceSlot& sl : voicePool_) {
            if (sl.ownerEmitterId == 0 && !sl.muted && sl.playbackId > 0) {
                audio->setPlaybackGain(sl.playbackId, 0.0f, 0.010f);
                audio->exciteSynth(sl.playbackId, {0, 1, broaudio::SynthExciteMode::Continuous, 0.0f});
                audio->exciteSynth(sl.playbackId, {0, 2, broaudio::SynthExciteMode::Continuous, 0.0f});
                audio->setPlaybackEarlyReflections(sl.playbackId, nullptr, 0);
                sl.muted = true;
            }
        }
    }

    // Pull fresh excitations from bound dynamics::World instances.
    dynamics_->tick(*this);

    // Compute dynamic voice allowance from measured per-shape CPU cost.
    int allowedVoices = budget_.maxRealVoices;
    double nsPerVoice128 = 1500.0; // conservative initial estimate (1.5 us / 128 frames)
    if (audio) {
        const auto shapeStats = audio->synthShapeStats();
        double maxMeasuredNs = 0.0;
        for (uint8_t a = 0; a < static_cast<uint8_t>(AudioMaterialArchetype::Count); ++a) {
            const auto& g = materials_.bodyGraph(static_cast<AudioMaterialArchetype>(a));
            if (!g || g->layerCount() <= 0) continue;
            const std::string bodyKey = g->layerShapeKey(0);
            for (const auto& sc : shapeStats) {
                if (sc.key == bodyKey && sc.nsPer128Frames > 100.0) {
                    maxMeasuredNs = std::max(maxMeasuredNs, sc.nsPer128Frames);
                    break;
                }
            }
        }
        if (maxMeasuredNs > 100.0) nsPerVoice128 = maxMeasuredNs;
        const double sr = static_cast<double>(audio->sampleRate() > 0 ? audio->sampleRate() : 48000);
        const double blockPeriodNs = (128.0 / sr) * 1e9;
        const double budgetNs = blockPeriodNs * static_cast<double>(budget_.cpuBudgetShare);
        if (nsPerVoice128 > 100.0) {
            const int cpuCap = std::max(4, static_cast<int>(std::floor(budgetNs / nsPerVoice128)));
            allowedVoices = std::min(allowedVoices, cpuCap);
        }
    }

    // 1. Decay analytic virtual energy and rank active emitters by audibility.
    struct Candidate {
        uint32_t id = 0;
        float score = 0.0f;
        float dist = 0.0f;
        bool hasNewExcite = false;
    };
    std::vector<Candidate> active;
    active.reserve(emitters_.size());
    std::vector<uint32_t> toPrune;

    for (auto& [id, e] : emitters_) {
        if (dt > 0.0f && e.virtualEnergy > 0.0f) {
            const float decaySec = materials_.characteristicDecaySec(e.materialId, e.sizeMetres);
            e.virtualEnergy *= std::exp(-dt / std::max(0.02f, decaySec));
            if (e.virtualEnergy < 1e-4f) e.virtualEnergy = 0.0f;
        }
        const float totalE = e.virtualEnergy + e.continuousSlide * 0.7f + e.continuousRoll * 0.7f;
        if (e.voiceSlot < 0) {
            // A slide or roll set to 0 is already in continuousSlide / continuousRoll; queued
            // for an emitter with no voice it would only take one to play silence.
            std::erase_if(e.pending, [](const PendingExcite& p) {
                return (p.kind == AudioExciteKind::Slide || p.kind == AudioExciteKind::Roll) &&
                       !(p.magnitude > 0.0f);
            });
        }
        const bool hasPending = !e.pending.empty();
        if (totalE < 1e-4f && !hasPending) {
            releaseVoice(audio, e);
            if (e.autoPrune && (simTimeSec - e.lastActiveSec) > 5.0) {
                toPrune.push_back(id);
            }
            continue;
        }

        const float d = dist3(e.pos, listenerPos_);
        if (d > budget_.maxAudibleDistanceM && !hasPending) {
            // Out of earshot: give its voice back rather than hold it, frozen where it left.
            releaseVoice(audio, e);
            continue;
        }
        const float falloff = 2.0f / (2.0f + std::max(0.0f, d - 2.0f));
        const float occFactor = 1.0f - 0.7f * e.occlusion;
        const float matLoud = std::pow(10.0f, materials_.get(e.materialId).loudnessDb / 20.0f);
        // Hysteresis bonus (1.25x) for already-voiced emitters prevents two
        // equal-loudness bodies from ping-pong evicting each other every frame.
        const float hysteresis = e.voiceSlot >= 0 ? 1.25f : 1.0f;
        const float score = std::max(totalE, 0.001f) * falloff * occFactor * matLoud * hysteresis;
        active.push_back({id, score, d, hasPending});
    }
    for (uint32_t pid : toPrune) eraseEmitter(emitters_.find(pid));

    std::sort(active.begin(), active.end(), [](const Candidate& a, const Candidate& b) {
        return a.score > b.score;
    });
    heard_.clear();
    for (size_t i = 0; i < active.size() && heard_.size() < 8; ++i) {
        const Emitter& e = emitters_[active[i].id];
        HeardSound h;
        for (int k = 0; k < 3; ++k) h.pos[k] = e.pos[k];
        h.level = 1.0f - std::exp(-2.0f * active[i].score / (e.voiceSlot >= 0 ? 1.25f : 1.0f));
        if (h.level < 0.05f) break;
        h.material = materials_.get(e.materialId).name;
        heard_.push_back(std::move(h));
    }

    // 2. Partition into top `allowedVoices` (voiced) vs virtual/clustered.
    const size_t voiceCut = std::min(active.size(), static_cast<size_t>(std::max(0, allowedVoices)));

    // First evict any voice slots held by emitters outside top `voiceCut`.
    for (size_t i = voiceCut; i < active.size(); ++i) {
        Emitter& e = emitters_[active[i].id];
        releaseVoice(audio, e);
        // Fold overflow excitations into regional clusters so meteor-scale rubble keeps its texture!
        for (const PendingExcite& p : e.pending) {
            if (p.magnitude > 0.005f) {
                submitClusterEnergy(e.materialId, e.pos, p.magnitude, 1.0f, e.sizeMetres);
            }
        }
        e.pending.clear();
    }

    // Assign & drive voiced emitters.
    int activeVoiceCount = 0;
    for (size_t i = 0; i < voiceCut; ++i) {
        Emitter& e = emitters_[active[i].id];
        const float d = active[i].dist;
        // Its material was registered again as another archetype: that voice cannot play it.
        if (e.voiceSlot >= 0 &&
            voicePool_[static_cast<size_t>(e.voiceSlot)].archetype != materials_.get(e.materialId).archetype) {
            releaseVoice(audio, e);
        }
        // Far small excitations automatically fold into regional clusters once beyond clusterDistanceM
        // when the scene already has many active voices.
        if (active.size() > static_cast<size_t>(allowedVoices / 2) &&
            d > budget_.clusterDistanceM && e.sizeMetres < 0.8f && e.voiceSlot < 0) {
            for (const PendingExcite& p : e.pending) {
                submitClusterEnergy(e.materialId, e.pos, p.magnitude, 1.0f, e.sizeMetres);
            }
            e.pending.clear();
            continue;
        }

        if (!audio) {
            e.pending.clear();
            continue;
        }

        // Determine latest contact hardness from pending events before configuring slot.
        float batchHardness = e.lastContactHardness;
        for (const PendingExcite& p : e.pending) {
            if (p.contactHardness >= 0.0f) batchHardness = p.contactHardness;
        }

        const bool wasVirtual = (e.voiceSlot < 0);
        if (wasVirtual) {
            const bool wantFar = d > 180.0f;
            const auto arch = materials_.get(e.materialId).archetype;
            const int slotIdx = acquireVoiceSlot(audio, arch, wantFar);
            if (slotIdx < 0) {
                for (const PendingExcite& p : e.pending) {
                    submitClusterEnergy(e.materialId, e.pos, p.magnitude, 1.0f, e.sizeMetres);
                }
                e.pending.clear();
                continue;
            }
            VoiceSlot& sl = voicePool_[static_cast<size_t>(slotIdx)];
            sl.ownerEmitterId = e.id;
            e.voiceSlot = slotIdx;
            configureSlotForEmitter(audio, sl, e, batchHardness, /*snapState=*/true);
            // Mid-ring promotion: if this emitter was already ringing analytically while virtual,
            // seed its persistent voice so it enters mid-ring instead of from silence!
            if (e.virtualEnergy > 0.01f && e.pending.empty()) {
                audio->seedSynthEnergy(sl.playbackId, 0, e.virtualEnergy * 0.5f);
                ++stats_.promotedFromVirtual;
            }
            if (e.continuousSlide > 1e-4f) {
                audio->exciteSynth(sl.playbackId, {0, 1, broaudio::SynthExciteMode::Continuous, e.continuousSlide});
            }
            if (e.continuousRoll > 1e-4f) {
                audio->exciteSynth(sl.playbackId, {0, 2, broaudio::SynthExciteMode::Continuous, e.continuousRoll});
            }
        } else {
            VoiceSlot& sl = voicePool_[static_cast<size_t>(e.voiceSlot)];
            configureSlotForEmitter(audio, sl, e, batchHardness, /*snapState=*/false);
        }

        VoiceSlot& sl = voicePool_[static_cast<size_t>(e.voiceSlot)];

        // Route to category bus according to dominant excitation kind.
        int targetBus = stats_.busImpacts;
        if (e.continuousSlide > 0.05f || e.continuousRoll > 0.05f) targetBus = stats_.busContinuous;
        for (const PendingExcite& p : e.pending) {
            if (p.kind == AudioExciteKind::Fracture) { targetBus = stats_.busFracture; break; }
        }
        if (targetBus > 0) audio->setPlaybackBus(sl.playbackId, targetBus);

        // Flush sample-timed excitations through the unified AudioTimeline!
        for (const PendingExcite& p : e.pending) {
            const auto sched = timeline.scheduleForSimTime(audio, e.clockId, p.simTime, static_cast<double>(d));
            broaudio::SynthExcitation se;
            se.engineSample = sched.emitSample;
            se.channel = p.kind == AudioExciteKind::Blast
                             ? 0u
                             : static_cast<uint8_t>(std::min<int>(static_cast<int>(p.kind), 3));
            se.mode = (p.kind == AudioExciteKind::Slide || p.kind == AudioExciteKind::Roll)
                          ? broaudio::SynthExciteMode::Continuous
                          : broaudio::SynthExciteMode::Impulse;
            se.amplitude = p.magnitude;
            audio->exciteSynth(sl.playbackId, se);
        }
        e.pending.clear();
        ++activeVoiceCount;
    }

    // 3. Update regional cluster texture voices & world acoustics.
    updateClusters(audio, dt);
    if (acoustics_) acoustics_->tick(*this, audio, dt);

    // 4. Update telemetry.
    stats_.activeVoices = activeVoiceCount;
    stats_.virtualEmitters = static_cast<int>(active.size()) - activeVoiceCount;
    stats_.totalEmitters = static_cast<int>(emitters_.size());
    stats_.pooledSlots = static_cast<int>(voicePool_.size());
    if (audio) {
        const double sr = static_cast<double>(audio->sampleRate() > 0 ? audio->sampleRate() : 48000);
        const double blockPeriodNs = (128.0 / sr) * 1e9;
        stats_.estimatedCpuLoad = (static_cast<double>(activeVoiceCount + stats_.clusteredVoices) * nsPerVoice128) /
                                  std::max(1.0, blockPeriodNs);
    }
}

void WorldAudio::audioEngineReplaced() {
    voicePool_.clear();
    clusters_.clear();
    freeClusterPbs_.clear();
    for (auto& [id, e] : emitters_) e.voiceSlot = -1;
    if (acoustics_) acoustics_->reset();
    busesInit_ = false;
    stats_.busImpacts = stats_.busContinuous = stats_.busFracture = stats_.busClusters = stats_.busReverb = 0;
}

void WorldAudio::shutdown(broaudio::Engine* audio) {
    if (audio) {
        for (const VoiceSlot& s : voicePool_) {
            if (s.playbackId > 0) audio->stopPlayback(s.playbackId);
        }
        for (const auto& [_, c] : clusters_) {
            if (c.playbackId > 0) audio->stopPlayback(c.playbackId);
        }
        for (int pb : freeClusterPbs_) {
            if (pb > 0) audio->stopPlayback(pb);
        }
    }
    voicePool_.clear();
    clusters_.clear();
    freeClusterPbs_.clear();
    emitters_.clear();
    contactEmitters_.clear();
    if (acoustics_) acoustics_->reset();
    busesInit_ = false;
}

} // namespace bro::engine
