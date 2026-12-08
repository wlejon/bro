#include "engine/audio_dynamics_bridge.h"
#include "engine/audio_emitter_manager.h"
#include "dynamics/structure.h"

#include <algorithm>
#include <cmath>

namespace bro::engine {

namespace {

float impactMagnitude(float reducedMass, float speed) {
    // Map kinetic impulse into perceptually well-behaved [0..2] excitation range.
    const float v = std::max(0.0f, speed - 0.15f);
    if (!(v > 0.0f)) return 0.0f;
    const float mEff = reducedMass > 0.0f ? reducedMass : 1.0f;
    const float ke = 0.5f * mEff * v * v;
    // Smooth logarithmic-power loudness curve: 1 kg @ 2 m/s (~2 J) -> ~0.45, 50 kg @ 5 m/s -> ~1.35.
    return std::clamp(0.28f * std::pow(ke, 0.30f), 0.0f, 2.2f);
}

float continuousMagnitude(float normalForce, float speed) {
    if (!(speed > 0.06f) || !(normalForce > 0.2f)) return 0.0f;
    const float power = normalForce * speed;
    return std::clamp(0.06f * std::pow(power, 0.28f), 0.0f, 1.4f);
}

float reducedMass(float mA, float mB) {
    return (mA > 0.0f && mB > 0.0f) ? (mA * mB) / (mA + mB) : std::max(mA, mB);
}

// An event at world time `eventTime`, heard on the bound clock: the clock's drawn
// time less how long before the world's newest step the event's step ended.
double stampOnClock(double clockNow, double worldNow, double eventTime) {
    return clockNow - std::max(0.0, worldNow - eventTime);
}

void silenceContinuous(WorldAudio& audio, uint32_t eid, double simTime) {
    if (!audio.hasEmitter(eid)) return;
    audio.exciteEmitter(eid, {AudioExciteKind::Slide, 0.0f, simTime});
    audio.exciteEmitter(eid, {AudioExciteKind::Roll, 0.0f, simTime});
}

} // namespace

void DynamicsAudioBridge::bindWorld(dynamics::World* world, uint32_t clockId) {
    if (!world) return;
    for (auto& bw : worlds_) {
        if (bw.world == world) { bw.clockId = clockId; return; }
    }
    world->setEventTap(true);
    BoundWorld bw;
    bw.world = world;
    bw.clockId = clockId;
    bw.lastStepCount = world->stepCount();
    worlds_.push_back(std::move(bw));
}

void DynamicsAudioBridge::unbindWorld(WorldAudio* audio, dynamics::World* world) {
    for (size_t i = 0; i < worlds_.size(); ++i) {
        if (worlds_[i].world == world) {
            if (audio) {
                for (const auto& [body, eid] : worlds_[i].bodyToEmitter) {
                    (void)body;
                    audio->destroyEmitter(eid);
                }
            }
            world->setEventTap(false);
            worlds_.erase(worlds_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

void DynamicsAudioBridge::bindSolid(dynamics::Solid* solid, uint32_t clockId) {
    if (!solid) return;
    for (auto& bs : solids_) {
        if (bs.solid == solid) { bs.clockId = clockId; return; }
    }
    solid->setEventTap(true);
    BoundSolid bs;
    bs.solid = solid;
    bs.clockId = clockId;
    bs.lastStepCount = solid->stepCount();
    solids_.push_back(std::move(bs));
}

void DynamicsAudioBridge::unbindSolid(WorldAudio* audio, dynamics::Solid* solid) {
    for (size_t i = 0; i < solids_.size(); ++i) {
        if (solids_[i].solid == solid) {
            if (audio) {
                for (const auto& [body, eid] : solids_[i].bodyToEmitter) {
                    (void)body;
                    audio->destroyEmitter(eid);
                }
            }
            solid->setEventTap(false);
            solids_.erase(solids_.begin() + static_cast<std::ptrdiff_t>(i));
            return;
        }
    }
}

uint32_t DynamicsAudioBridge::ensureWorldEmitter(WorldAudio& audio, BoundWorld& bw, uint32_t body) {
    auto it = bw.bodyToEmitter.find(body);
    const auto info = bw.world->bodyShapeInfo(body);
    const std::string& mat = bw.world->bodyMaterial(body);
    const auto pose = bw.world->pose(body);
    float lin[3] = {0, 0, 0}, ang[3] = {0, 0, 0};
    bw.world->velocity(body, lin, ang);
    if (it != bw.bodyToEmitter.end() && audio.hasEmitter(it->second)) {
        audio.setEmitterPose(it->second, pose.p, lin);
        if (!mat.empty()) audio.setEmitterMaterial(it->second, mat);
        audio.setEmitterGeometry(it->second, info.extentSize, info.shape, info.mass);
        return it->second;
    }
    EmitterDesc desc;
    desc.material = mat.empty() ? "concrete" : mat;
    desc.sizeMetres = info.extentSize;
    desc.massKg = info.mass;
    desc.shape = info.shape;
    desc.clockId = bw.clockId;
    for (int i = 0; i < 3; ++i) { desc.position[i] = pose.p[i]; desc.velocity[i] = lin[i]; }
    const uint32_t eid = audio.createEmitter(desc);
    bw.bodyToEmitter[body] = eid;
    return eid;
}

uint32_t DynamicsAudioBridge::ensureSolidEmitter(WorldAudio& audio, BoundSolid& bs, uint32_t body) {
    auto it = bs.bodyToEmitter.find(body);
    const auto info = bs.solid->bodyShapeInfo(body);
    const std::string& mat = bs.solid->bodyMaterial(body);
    float p[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1}, v[3] = {0, 0, 0}, w[3] = {0, 0, 0};
    bs.solid->pose(body, p, q);
    bs.solid->velocity(body, v, w);
    if (it != bs.bodyToEmitter.end() && audio.hasEmitter(it->second)) {
        audio.setEmitterPose(it->second, p, v);
        if (!mat.empty()) audio.setEmitterMaterial(it->second, mat);
        return it->second;
    }
    EmitterDesc desc;
    desc.material = mat.empty() ? "concrete" : mat;
    desc.sizeMetres = info.extentSize;
    desc.massKg = info.mass;
    desc.shape = info.shape;
    desc.clockId = bs.clockId;
    for (int i = 0; i < 3; ++i) { desc.position[i] = p[i]; desc.velocity[i] = v[i]; }
    const uint32_t eid = audio.createEmitter(desc);
    bs.bodyToEmitter[body] = eid;
    return eid;
}

void DynamicsAudioBridge::tickWorld(WorldAudio& audio, BoundWorld& bw) {
    dynamics::World& w = *bw.world;
    if (w.stepping()) return; // Do not stall async physics steps; harvest next frame once joined.
    const uint64_t stepNow = w.stepCount();
    if (stepNow == bw.lastStepCount) return;
    bw.lastStepCount = stepNow;

    const double clockNow = audio.clockNow(bw.clockId);
    const double worldNow = w.simTime();
    w.takeEvents(worldEvents_);

    // 1. Update poses for all moved bodies with existing emitters.
    for (const dynamics::Moved& m : w.moved()) {
        auto it = bw.bodyToEmitter.find(m.body);
        if (it == bw.bodyToEmitter.end()) continue;
        float lin[3], ang[3];
        w.velocity(m.body, lin, ang);
        audio.setEmitterPose(it->second, m.pose.p, lin);
    }

    // 2. Impacts from every step's hits: pairwise contact hardness + admittance split.
    for (const dynamics::TappedHit& th : worldEvents_.hits) {
        const dynamics::Hit& h = th.hit;
        if (!w.hasBody(h.a) || !w.hasBody(h.b)) continue;
        const auto infoA = w.bodyShapeInfo(h.a);
        const auto infoB = w.bodyShapeInfo(h.b);
        const float mag = impactMagnitude(reducedMass(infoA.mass, infoB.mass), h.speed);
        if (mag < 0.01f) continue;
        const double simTime = stampOnClock(clockNow, worldNow, th.time);

        const uint16_t matA = audio.materials().findOrDefault(w.bodyMaterial(h.a));
        const uint16_t matB = audio.materials().findOrDefault(w.bodyMaterial(h.b));
        const auto pair = audio.materials().contactPair(matA, matB);

        // Large static world surfaces (e.g. an 84 m floor slab) emit localized
        // stationary contact-point voices instead of teleporting one shared emitter
        // across the map; dynamic bodies and compact static props keep their smooth
        // body pose (no Mach-speed contact-corner Doppler pitch warping).
        auto exciteHitBody = [&](uint32_t body, const dynamics::BodyShapeInfo& info,
                                 const dynamics::BodyShapeInfo& otherInfo, float share) {
            const float hitMag = mag * (0.4f + 0.85f * share);
            const bool largeStatic = (info.mass <= 0.0f && info.extentSize > 4.0f);
            uint32_t eid = 0;
            if (largeStatic) {
                EmitterDesc desc;
                const std::string& mat = w.bodyMaterial(body);
                desc.material = mat.empty() ? "concrete" : mat;
                desc.sizeMetres = std::clamp(otherInfo.extentSize * 1.25f, 0.4f, 2.5f);
                desc.shape = dynamics::BodyShape::Slab;
                desc.clockId = bw.clockId;
                desc.autoPrune = true;
                desc.position[0] = h.point[0];
                desc.position[1] = h.point[1];
                desc.position[2] = h.point[2];
                eid = audio.createEmitter(desc);
            } else {
                eid = ensureWorldEmitter(audio, bw, body);
            }
            EmitterExciteInput ex;
            ex.kind = AudioExciteKind::Impact;
            ex.magnitude = hitMag;
            ex.simTime = simTime;
            ex.contactHardness = pair.effectiveHardness;
            audio.exciteEmitter(eid, ex);
        };

        exciteHitBody(h.a, infoA, infoB, pair.energyShareA);
        exciteHitBody(h.b, infoB, infoA, pair.energyShareB);
    }

    // 3. Continuous sliding & rolling from activeContacts() (the newest step's state).
    w.activeContacts(contactScratch_);
    std::unordered_set<uint32_t> activeCont;
    for (const dynamics::ContactState& c : contactScratch_) {
        const float slideMag = continuousMagnitude(c.normalForce, c.slideSpeed);
        const float rollMag = continuousMagnitude(c.normalForce, c.rollSpeed);
        if (slideMag < 0.005f && rollMag < 0.005f) continue;
        // Drive the moving body's emitter (or body A if both move).
        const uint32_t body = w.bodyShapeInfo(c.a).mass > 0.0f ? c.a : c.b;
        const uint32_t eid = ensureWorldEmitter(audio, bw, body);
        activeCont.insert(body);
        bw.hadContinuous.insert(body);

        const uint16_t matA = audio.materials().findOrDefault(w.bodyMaterial(c.a));
        const uint16_t matB = audio.materials().findOrDefault(w.bodyMaterial(c.b));
        const auto pair = audio.materials().contactPair(matA, matB);

        EmitterExciteInput ex;
        ex.simTime = clockNow;
        ex.contactHardness = pair.effectiveHardness;
        ex.kind = AudioExciteKind::Slide;
        ex.magnitude = slideMag >= 0.005f ? slideMag : 0.0f;
        audio.exciteEmitter(eid, ex);
        ex.kind = AudioExciteKind::Roll;
        ex.magnitude = rollMag >= 0.005f ? rollMag : 0.0f;
        audio.exciteEmitter(eid, ex);
    }
    // Silence continuous channels for bodies that left sliding/rolling contact.
    for (auto it = bw.hadContinuous.begin(); it != bw.hadContinuous.end();) {
        if (activeCont.count(*it)) { ++it; continue; }
        auto eit = bw.bodyToEmitter.find(*it);
        if (eit != bw.bodyToEmitter.end()) silenceContinuous(audio, eit->second, clockNow);
        it = bw.hadContinuous.erase(it);
    }

    // 4. Structural fractures from every step.
    for (const dynamics::TappedFracture& tf : worldEvents_.fractures) {
        const dynamics::FractureInfo& f = tf.info;
        EmitterDesc desc;
        desc.material = tf.material.empty() ? "concrete" : tf.material;
        desc.sizeMetres = std::max(0.3f, f.size);
        desc.shape = dynamics::BodyShape::Slab;
        desc.clockId = bw.clockId;
        desc.autoPrune = true;
        desc.position[0] = f.point[0]; desc.position[1] = f.point[1]; desc.position[2] = f.point[2];
        const uint32_t eid = audio.createEmitter(desc);
        EmitterExciteInput ex;
        ex.kind = AudioExciteKind::Fracture;
        ex.magnitude = std::clamp(0.30f * std::pow(std::max(0.1f, f.area * 10.0f + f.energy * 1e-4f), 0.30f),
                                  0.1f, 2.0f);
        ex.simTime = stampOnClock(clockNow, worldNow, tf.time);
        audio.exciteEmitter(eid, ex);
    }

    // Prune emitters whose World body was removed.
    for (auto it = bw.bodyToEmitter.begin(); it != bw.bodyToEmitter.end();) {
        if (!w.hasBody(it->first)) {
            audio.destroyEmitter(it->second);
            bw.hadContinuous.erase(it->first);
            it = bw.bodyToEmitter.erase(it);
        } else {
            ++it;
        }
    }
}

void DynamicsAudioBridge::tickSolid(WorldAudio& audio, BoundSolid& bs) {
    dynamics::Solid& s = *bs.solid;
    const uint64_t stepNow = s.stepCount();
    if (stepNow == bs.lastStepCount) return;
    bs.lastStepCount = stepNow;

    const double clockNow = audio.clockNow(bs.clockId);
    const double solidNow = s.simTime();
    s.takeEvents(solidEvents_);

    // Poses of awake bodies that have emitters (a body heard only on contact would otherwise
    // keep the pose of its last contact).
    for (const uint32_t body : s.awakeBodies()) {
        auto it = bs.bodyToEmitter.find(body);
        if (it == bs.bodyToEmitter.end()) continue;
        float p[3], q[4], v[3], w[3];
        s.pose(body, p, q);
        s.velocity(body, v, w);
        audio.setEmitterPose(it->second, p, v);
    }

    // Impacts from every step; sliding from the newest step only (it is a state, not an event).
    std::unordered_set<uint32_t> activeCont;
    for (const dynamics::TappedSolidContact& tc : solidEvents_.contacts) {
        const dynamics::SolidContactEvent& c = tc.ev;
        const bool newest = tc.time >= solidNow;
        const auto infoA = s.bodyShapeInfo(c.a);
        const auto infoB = s.bodyShapeInfo(c.b);
        const float impMag = impactMagnitude(reducedMass(infoA.mass, infoB.mass), c.approachSpeed);
        const float slMag = newest ? continuousMagnitude(c.normalForce, c.slideSpeed) : 0.0f;
        if (impMag < 0.015f && slMag < 0.01f) continue;

        const uint16_t matA = audio.materials().findOrDefault(s.bodyMaterial(c.a));
        const uint16_t matB = audio.materials().findOrDefault(s.bodyMaterial(c.b));
        const auto pair = audio.materials().contactPair(matA, matB);
        const uint32_t body = c.a != dynamics::Solid::kGround ? c.a : c.b;
        const uint32_t eid = ensureSolidEmitter(audio, bs, body);
        if (impMag >= 0.015f) {
            EmitterExciteInput ex;
            ex.kind = AudioExciteKind::Impact;
            ex.magnitude = impMag;
            ex.simTime = stampOnClock(clockNow, solidNow, tc.time);
            ex.contactHardness = pair.effectiveHardness;
            ex.hasPoint = true;
            ex.point[0] = c.point[0]; ex.point[1] = c.point[1]; ex.point[2] = c.point[2];
            audio.exciteEmitter(eid, ex);
        }
        if (slMag >= 0.01f) {
            EmitterExciteInput ex;
            ex.kind = AudioExciteKind::Slide;
            ex.magnitude = slMag;
            ex.simTime = clockNow;
            ex.contactHardness = pair.effectiveHardness;
            audio.exciteEmitter(eid, ex);
            activeCont.insert(body);
            bs.hadContinuous.insert(body);
        }
    }
    for (auto it = bs.hadContinuous.begin(); it != bs.hadContinuous.end();) {
        if (activeCont.count(*it)) { ++it; continue; }
        auto eit = bs.bodyToEmitter.find(*it);
        if (eit != bs.bodyToEmitter.end()) silenceContinuous(audio, eit->second, clockNow);
        it = bs.hadContinuous.erase(it);
    }

    for (const dynamics::TappedSolidBreak& tb : solidEvents_.breaks) {
        const dynamics::SolidBreakEvent& b = tb.ev;
        const uint32_t body = b.a != dynamics::Solid::kGround ? b.a : b.b;
        const uint32_t eid = ensureSolidEmitter(audio, bs, body);
        EmitterExciteInput ex;
        ex.kind = AudioExciteKind::Fracture;
        ex.magnitude = std::clamp(0.25f * std::pow(std::max(1.0f, b.energy * 1e-3f), 0.25f), 0.1f, 2.0f);
        ex.simTime = stampOnClock(clockNow, solidNow, tb.time);
        ex.hasPoint = true;
        ex.point[0] = b.point[0]; ex.point[1] = b.point[1]; ex.point[2] = b.point[2];
        audio.exciteEmitter(eid, ex);
    }
}

void DynamicsAudioBridge::tick(WorldAudio& audio) {
    for (auto& bw : worlds_) tickWorld(audio, bw);
    for (auto& bs : solids_) tickSolid(audio, bs);
}

std::vector<dynamics::World*> DynamicsAudioBridge::boundWorlds() const {
    std::vector<dynamics::World*> out;
    out.reserve(worlds_.size());
    for (const auto& bw : worlds_) {
        if (bw.world && !bw.world->stepping()) out.push_back(bw.world);
    }
    return out;
}

} // namespace bro::engine
