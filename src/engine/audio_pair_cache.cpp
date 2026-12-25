#include "engine/audio_pair_cache.h"

#include <broaudio/ear/ear.h>
#include <broaudio/reference/box.h>
#include <broaudio/reference/impact.h>
#include <broaudio/synth/synth_graph.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <unordered_map>

namespace bro::engine {

namespace {

uint64_t hashMix(uint64_t h, uint64_t v) noexcept {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h;
}

uint32_t stepRng(uint32_t& state) noexcept {
    state = state * 1664525u + 1013904223u;
    return state;
}

float rand01(uint32_t& state) noexcept {
    return static_cast<float>(stepRng(state) >> 8) * (1.0f / 16777216.0f);
}

broaudio::reference::Material toRefMaterial(const AudioMaterialDesc& d) {
    broaudio::reference::Material m;
    if (!broaudio::reference::namedMaterial(d.name, m)) {
        m.name = d.name.empty() ? "solid" : d.name;
        if (d.hardness < 0.35f) m.poisson = 0.38;
        else if (d.archetype == AudioMaterialArchetype::Masonry) m.poisson = 0.20;
        else if (d.archetype == AudioMaterialArchetype::Brittle) m.poisson = 0.22;
        else if (d.archetype == AudioMaterialArchetype::Sheet) m.poisson = 0.29;
        else m.poisson = 0.31;
    }
    if (d.youngPa > 0.0f) m.youngPa = static_cast<double>(d.youngPa);
    if (d.density > 0.0f) m.density = static_cast<double>(d.density);
    if (d.lossFactor > 0.0f) {
        m.lossFactor = std::clamp(static_cast<double>(d.lossFactor), 5e-5, 0.45);
    } else {
        // Infer realistic structural loss factor from damping [0..1] for custom materials.
        const double damp = std::clamp(static_cast<double>(d.damping), 0.02, 0.99);
        m.lossFactor = std::clamp(0.00025 * std::pow(400.0, damp), 1e-4, 0.25);
    }
    m.yieldPa = d.yieldPa > 0.0f ? static_cast<double>(d.yieldPa) : m.yieldPa;
    return m;
}

std::array<double, 3> inferBoxDimensions(dynamics::BodyShape shape,
                                         float sizeMetres,
                                         float massKg,
                                         float density) {
    const double L = std::clamp(static_cast<double>(sizeMetres), 0.02, 16.0);
    const double rho = std::max(50.0, static_cast<double>(density));
    const double cubeMass = rho * L * L * L;
    const double ratio = (massKg > 0.0f && cubeMass > 1e-9)
                             ? std::clamp(static_cast<double>(massKg) / cubeMass, 0.004, 2.5)
                             : -1.0;

    switch (shape) {
    case dynamics::BodyShape::Slab: {
        const double Ly = 0.72 * L;
        const double Lz = (ratio > 0.0)
                              ? std::clamp((ratio / 0.72) * L, 0.015 * L, 0.48 * L)
                              : (0.075 * L);
        return {L, Ly, Lz};
    }
    case dynamics::BodyShape::Rod: {
        const double d = (ratio > 0.0)
                             ? std::clamp(std::sqrt(ratio) * L, 0.025 * L, 0.45 * L)
                             : (0.11 * L);
        return {L, 1.15 * d, 0.87 * d};
    }
    case dynamics::BodyShape::Capsule: {
        const double d = (ratio > 0.0)
                             ? std::clamp(std::sqrt(ratio / 0.7854) * L, 0.10 * L, 0.65 * L)
                             : (0.36 * L);
        return {L, d, d};
    }
    default: {
        if (ratio > 0.0 && ratio < 0.72) {
            const double wy = std::clamp(0.52 + 0.60 * ratio, 0.52, 0.85);
            const double Ly = wy * L;
            const double Lz = std::clamp((ratio / wy) * L, 0.12 * L, 0.85 * L);
            return {L, Ly, Lz};
        }
        return {L, 0.82 * L, 0.82 * L};
    }
    }
}

struct ClipLevel {
    float lufs = -120.0f;
    float peak = 0.0f;
};

ClipLevel measureClipLevel(const std::vector<float>& pcm, int sr) {
    ClipLevel out;
    if (pcm.empty()) return out;
    for (float s : pcm) out.peak = std::max(out.peak, std::fabs(s));
    if (out.peak < 1e-8f) return out;
    const size_t cap = std::min(pcm.size(), static_cast<size_t>(sr * 0.45));
    broaudio::ear::Clip clip;
    clip.samples.assign(pcm.begin(), pcm.begin() + static_cast<std::ptrdiff_t>(cap));
    clip.sampleRate = sr;
    clip.channels = 1;
    const auto m = broaudio::ear::measure(clip);
    out.lufs = std::isfinite(m.loudness) ? static_cast<float>(m.loudness)
                                         : static_cast<float>(std::max(-120.0, m.rmsDb));
    return out;
}

ClipLevel staticReferenceLevel(const AudioMaterialLibrary& materials,
                               uint16_t matId,
                               float sizeMetres,
                               int sr) {
    const auto& graph = materials.bodyGraphForMaterial(matId);
    if (!graph) return {-24.0f, 0.25f};
    broaudio::SynthRenderOptions ro;
    ro.sampleRate = sr;
    ro.maxSeconds = 0.45;
    ro.compiled = false;
    ro.trigger = materials.buildBodyTrigger(matId, sizeMetres, dynamics::BodyShape::Box,
                                            materials.get(matId).hardness, 1, 0.0f);
    ro.excitations = {{0.005, 0, broaudio::SynthExciteMode::Impulse, 1.0f}};
    return measureClipLevel(broaudio::renderSynth(graph, ro), sr);
}

struct PairCacheTable {
    static constexpr size_t kMaxEntries = 384;
    std::mutex mu;
    std::unordered_map<uint64_t, std::shared_ptr<const std::vector<float>>> map;
};

PairCacheTable& cacheTable() {
    static PairCacheTable tbl;
    return tbl;
}

} // namespace

void AudioPairCache::clear() {
    auto& tbl = cacheTable();
    std::lock_guard<std::mutex> lk(tbl.mu);
    tbl.map.clear();
}

size_t AudioPairCache::size() {
    auto& tbl = cacheTable();
    std::lock_guard<std::mutex> lk(tbl.mu);
    return tbl.map.size();
}

std::vector<float> AudioPairCache::renderPairImpact(const AudioMaterialLibrary& materials,
                                                    const PairImpactSpec& spec,
                                                    float magnitude) {
    if (!(spec.massKg > 0.0f) || !(magnitude > 1e-4f)) return {};
    const AudioMaterialDesc& bodyDesc = materials.get(spec.bodyMatId);
    // Thin gauge sheet_metal uses its dedicated 16-mode Chladni + flexural wobble +
    // nonlinear von-Karman buckling shimmer graph; loose earth uses granular bed synthesis.
    if (bodyDesc.archetype == AudioMaterialArchetype::Sheet) return {};
    if (bodyDesc.hardness < 0.20f && bodyDesc.stopWeight <= 0.0f &&
        bodyDesc.archetype == AudioMaterialArchetype::Masonry) {
        return {};
    }

    const int sr = std::clamp(spec.sampleRate, 8000, 192000);
    const float sz = std::clamp(spec.sizeMetres, 0.02f, 16.0f);
    const uint16_t partnerId = (spec.partnerMatId < materials.count())
                                   ? spec.partnerMatId
                                   : materials.findOrDefault("concrete");
    const AudioMaterialDesc& partnerDesc = materials.get(partnerId);

    const float rawSpeed = spec.speedMps > 0.05f
                               ? std::clamp(spec.speedMps, 0.25f, 10.0f)
                               : std::clamp(3.4f * std::pow(std::max(0.05f, magnitude), 0.80f), 0.35f, 8.5f);
    const int32_t qSize = static_cast<int32_t>(std::lround(16.0f * std::log2(sz)));
    const float cubeMass = std::max(1.0f, bodyDesc.density) * sz * sz * sz;
    const float massRatio = std::clamp(spec.massKg / std::max(1e-7f, cubeMass), 1e-4f, 20.0f);
    const int32_t qMass = static_cast<int32_t>(std::lround(8.0f * std::log10(massRatio)));
    const int32_t qSpeed = static_cast<int32_t>(std::lround(4.0f * std::log2(rawSpeed)));
    const uint32_t variant = (spec.shape == dynamics::BodyShape::Sphere) ? 0u : (spec.variantSeed % 3u);

    uint64_t key = 0x7A41C9E3B5028D17ull;
    key = hashMix(key, spec.bodyMatId);
    key = hashMix(key, materials.revision(spec.bodyMatId));
    key = hashMix(key, partnerId);
    key = hashMix(key, materials.revision(partnerId));
    key = hashMix(key, static_cast<uint64_t>(spec.shape));
    key = hashMix(key, static_cast<uint64_t>(static_cast<uint32_t>(qSize)));
    key = hashMix(key, static_cast<uint64_t>(static_cast<uint32_t>(qMass)));
    key = hashMix(key, static_cast<uint64_t>(static_cast<uint32_t>(qSpeed)));
    key = hashMix(key, variant);
    key = hashMix(key, static_cast<uint64_t>(sr));

    std::shared_ptr<const std::vector<float>> cached;
    {
        auto& tbl = cacheTable();
        std::lock_guard<std::mutex> lk(tbl.mu);
        auto it = tbl.map.find(key);
        if (it != tbl.map.end()) cached = it->second;
    }

    if (!cached) {
        const double qSz = std::pow(2.0, static_cast<double>(qSize) / 16.0);
        const double qSpd = std::pow(2.0, static_cast<double>(qSpeed) / 4.0);
        const double qM = static_cast<double>(bodyDesc.density) * qSz * qSz * qSz *
                          std::pow(10.0, static_cast<double>(qMass) / 8.0);
        const double clipDur = std::clamp(
            static_cast<double>(materials.characteristicDecaySec(spec.bodyMatId, static_cast<float>(qSz))) * 2.2 + 0.35,
            0.45, 2.2);

        broaudio::reference::Material refBody = toRefMaterial(bodyDesc);
        broaudio::reference::Material refPartner = toRefMaterial(partnerDesc);
        // If caller explicitly overrode contactHardness (e.g. soft striker override), reflect it in partner stiffness.
        if (spec.contactHardness >= 0.0f && spec.partnerMatId >= materials.count()) {
            const double h = std::clamp(static_cast<double>(spec.contactHardness), 0.03, 1.0);
            refPartner.youngPa = std::clamp(1.0e8 * std::pow(2000.0, h), 5.0e7, 2.1e11);
            refPartner.yieldPa = std::clamp(1.0e7 * std::pow(80.0, h), 8.0e6, 9.0e8);
        }

        // Objects landing on loose soil/earth settle in the bed rather than rebounding into free air,
        // dissipating impact energy via Flores viscoplastic damping and bed-coupled modal damping.
        const bool granularBed = (partnerDesc.hardness < 0.25f && partnerDesc.stopWeight <= 0.0f);
        if (granularBed) refBody.lossFactor = std::max(refBody.lossFactor, 0.045);
        broaudio::reference::ImpactReference imp;
        bool ok = false;
        if (spec.shape == dynamics::BodyShape::Sphere) {
            broaudio::reference::SphereDrop sd;
            sd.sphere = refBody;
            sd.floor = refPartner;
            sd.radius = 0.5 * qSz;
            sd.mass = qM;
            sd.speed = qSpd;
            if (granularBed) sd.restitution = 0.08;
            sd.maxImpacts = 1;
            sd.observerDistance = std::max(1.0, 1.4 * qSz);
            sd.observerElevationDeg = 45.0;
            sd.floorMirror = true;
            sd.duration = clipDur;
            sd.sampleRate = sr;
            sd.maxModes = 48;
            ok = broaudio::reference::sphereDrop(sd, imp);
        } else {
            const auto dims = inferBoxDimensions(spec.shape, static_cast<float>(qSz),
                                                 static_cast<float>(qM), bodyDesc.density);
            broaudio::reference::BoxDrop bd;
            bd.body = refBody;
            bd.floor = refPartner;
            bd.size = dims;
            static constexpr double kRxBox[3] = {8.5, 11.5, 6.5};
            static constexpr double kRyBox[3] = {5.5, 4.0, 8.0};
            static constexpr double kRxThin[3] = {5.5, 7.0, 4.2};
            static constexpr double kRyThin[3] = {3.5, 2.8, 5.2};
            const bool thin = (spec.shape == dynamics::BodyShape::Slab ||
                               spec.shape == dynamics::BodyShape::Rod);
            bd.orientation = broaudio::reference::boxOrientationDeg(
                thin ? kRxThin[variant] : kRxBox[variant],
                thin ? kRyThin[variant] : kRyBox[variant], 0.0);
            bd.mass = qM;
            bd.speed = qSpd;
            if (granularBed) bd.restitution = 0.08;
            bd.maxImpacts = (thin && !granularBed) ? 2 : 1;
            bd.maxContactTime = thin ? 0.022 : 0.040;
            bd.observerDistance = std::max(1.0, 1.4 * qSz);
            bd.observerElevationDeg = 45.0;
            bd.floorMirror = true;
            bd.duration = clipDur;
            bd.sampleRate = sr;
            bd.maxModes = std::clamp(static_cast<int>(18.0 + 14.0 * qSz), 18, 28);
            ok = broaudio::reference::boxDrop(bd, imp);
        }

        std::vector<float> unitPcm;
        if (ok && !imp.pressure.empty() && imp.peakPa > 1e-10) {
            // Trim pre-arrival acoustic propagation lead-in so renderExcitationReplay's
            // own distance / c propagation delay lands the onset on the exact sample.
            const float thresh = static_cast<float>(imp.peakPa * 1.5e-4);
            size_t startIdx = 0;
            while (startIdx < imp.pressure.size() && std::fabs(imp.pressure[startIdx]) < thresh) {
                ++startIdx;
            }
            startIdx = startIdx > 4 ? (startIdx - 4) : 0;
            unitPcm.assign(imp.pressure.begin() + static_cast<std::ptrdiff_t>(startIdx), imp.pressure.end());

            // Calibrate cached waveform to the material's static 1 m reference strike
            // (matching AudioMaterialLibrary::stopMakeup's loudness + peak ceiling contract).
            const ClipLevel refLv = staticReferenceLevel(materials, spec.bodyMatId, static_cast<float>(qSz), sr);
            const ClipLevel curLv = measureClipLevel(unitPcm, sr);
            float gain = 1.0f;
            if (curLv.peak > 1e-9f && refLv.peak > 1e-6f) {
                gain = std::pow(10.0f, (refLv.lufs - curLv.lufs) / 20.0f);
                const float peakCeil = 0.96f * refLv.peak / curLv.peak;
                const float peakFloor = 0.44f * refLv.peak / curLv.peak;
                gain = std::clamp(gain, peakFloor, peakCeil);
            }
            for (float& s : unitPcm) s *= gain;

            // Add subtle surface mineral grain micro-crush on rocky masonry contacts (non-sphere),
            // which pure smooth-cap continuum contact omits.
            if (bodyDesc.archetype == AudioMaterialArchetype::Masonry &&
                spec.shape != dynamics::BodyShape::Sphere) {
                uint32_t rng = 0x9E3779B9u ^ static_cast<uint32_t>(key);
                const size_t crushLen = std::min(unitPcm.size(), static_cast<size_t>(0.018 * sr));
                const float crushAmp = 0.08f * refLv.peak * std::clamp(partnerDesc.hardness, 0.2f, 1.0f);
                float bp1 = 0.0f, bp2 = 0.0f;
                for (size_t i = 0; i < crushLen; ++i) {
                    const float env = std::exp(-static_cast<float>(i) / (0.0038f * static_cast<float>(sr)));
                    const float n = (rand01(rng) * 2.0f - 1.0f) * (rand01(rng) > 0.72f ? 1.0f : 0.18f);
                    bp1 += 0.34f * (n - bp1);
                    bp2 += 0.09f * (bp1 - bp2);
                    unitPcm[i] += crushAmp * env * (bp1 - bp2);
                }
            }
        }

        auto ptr = std::make_shared<const std::vector<float>>(std::move(unitPcm));
        {
            auto& tbl = cacheTable();
            std::lock_guard<std::mutex> lk(tbl.mu);
            if (tbl.map.size() >= PairCacheTable::kMaxEntries) tbl.map.clear();
            tbl.map[key] = ptr;
        }
        cached = std::move(ptr);
    }

    if (!cached || cached->empty()) return {};
    const float amp = std::clamp(magnitude, 0.0f, 4.0f);
    std::vector<float> out(cached->size());
    for (size_t i = 0; i < cached->size(); ++i) {
        out[i] = (*cached)[i] * amp;
    }
    return out;
}

std::vector<RecordedExcitation> AudioPairCache::expandFractureCascade(
    const AudioMaterialLibrary& materials,
    const RecordedExcitation& ev,
    uint32_t sequenceSalt) {
    std::vector<RecordedExcitation> out;
    if (!(ev.magnitude > 1e-4f)) return out;

    const AudioMaterialDesc& m = materials.get(ev.materialId);
    uint32_t rng = 0xA341316Cu ^ (ev.emitterId * 2654435761u) ^ (sequenceSalt * 2246822519u);
    const float baseSz = std::clamp(ev.sizeMetres, 0.06f, 12.0f);
    const float scatterR = std::clamp(baseSz * 0.85f, 0.22f, 1.45f);
    const float mag = ev.magnitude;

    // 1. Primary structural cleavage / crack event on the body itself.
    RecordedExcitation primary = ev;
    primary.magnitude = mag * 1.15f;
    out.push_back(primary);

    auto pushSub = [&](double dtSec, AudioExciteKind kind, float subSizeM, float ampScale,
                       dynamics::BodyShape subShape, bool withMass, uint32_t subIdOffset,
                       float posSpread = 1.0f) {
        RecordedExcitation sub = ev;
        sub.simTime = ev.simTime + std::max(0.0, dtSec);
        sub.emitterId = 0x80000000u | ((ev.emitterId * 131u + sequenceSalt * 17u + subIdOffset) & 0x7FFFFFFFu);
        sub.kind = kind;
        sub.shape = subShape;
        sub.sizeMetres = std::clamp(subSizeM, 0.025f, 8.0f);
        sub.explicitMass = withMass;
        sub.massKg = withMass
                         ? std::max(0.002f, m.density * sub.sizeMetres * sub.sizeMetres * sub.sizeMetres * 0.36f)
                         : 0.0f;
        sub.magnitude = mag * ampScale;
        if (posSpread > 0.0f) {
            sub.position[0] += (rand01(rng) - 0.5f) * scatterR * posSpread;
            sub.position[1] -= std::min(0.45f, static_cast<float>(dtSec) * 0.65f);
            sub.position[2] += (rand01(rng) - 0.5f) * scatterR * posSpread;
        }
        out.push_back(sub);
    };

    if (m.archetype == AudioMaterialArchetype::Brittle) {
        // Glass / ceramic: primary pane shatter + secondary cleavage + 9 crystalline shards scattering in 3D.
        static constexpr float kShardBuckets[3] = {0.042f, 0.064f, 0.092f};
        pushSub(0.011 + 0.006 * rand01(rng), AudioExciteKind::Fracture, baseSz * 0.58f, 0.68f, dynamics::BodyShape::Slab, false, 1, 0.35f);
        double t = 0.044;
        for (uint32_t k = 0; k < 9; ++k) {
            t += 0.024 + 0.052 * rand01(rng);
            const float shardSz = kShardBuckets[(k + static_cast<uint32_t>(rand01(rng) * 3.0f)) % 3u];
            const float decayEnv = std::exp(-static_cast<float>(k) * 0.19f);
            pushSub(t, AudioExciteKind::Impact, shardSz, (0.24f + 0.16f * rand01(rng)) * decayEnv,
                    dynamics::BodyShape::Sphere, true, 10u + k, 1.15f);
        }
    } else if (m.archetype == AudioMaterialArchetype::Masonry) {
        // Concrete / stone: deep structural split + secondary crack + 7 falling rubble/gravel chunks.
        static constexpr float kChunkBuckets[3] = {0.055f, 0.088f, 0.135f};
        pushSub(0.026 + 0.014 * rand01(rng), AudioExciteKind::Fracture, baseSz * 0.62f, 0.68f, dynamics::BodyShape::Box, false, 1, 0.35f);
        double t = 0.078;
        for (uint32_t k = 0; k < 7; ++k) {
            t += 0.034 + 0.064 * rand01(rng);
            const float chunkSz = kChunkBuckets[(k + static_cast<uint32_t>(rand01(rng) * 3.0f)) % 3u];
            const float decayEnv = std::exp(-static_cast<float>(k) * 0.22f);
            pushSub(t, AudioExciteKind::Impact, chunkSz, (0.28f + 0.16f * rand01(rng)) * decayEnv,
                    dynamics::BodyShape::Sphere, true, 20u + k, 1.10f);
        }
    } else if (m.hardness < 0.72f) {
        // Wood / plastic: sharp dry cellulose fiber snaps (thin splinters) + beam body crack + settling chips.
        pushSub(0.015 + 0.006 * rand01(rng), AudioExciteKind::Fracture, std::min(0.24f, baseSz * 0.42f), 0.92f, dynamics::BodyShape::Rod, false, 30u, 0.25f);
        pushSub(0.038 + 0.010 * rand01(rng), AudioExciteKind::Fracture, std::min(0.16f, baseSz * 0.28f), 0.78f, dynamics::BodyShape::Rod, false, 31u, 0.35f);
        pushSub(0.042 + 0.008 * rand01(rng), AudioExciteKind::Impact,   baseSz * 0.62f, 0.62f, dynamics::BodyShape::Rod, false, 32u, 0.30f);
        pushSub(0.074 + 0.016 * rand01(rng), AudioExciteKind::Fracture, std::min(0.11f, baseSz * 0.20f), 0.54f, dynamics::BodyShape::Rod, false, 33u, 0.50f);
        pushSub(0.270 + 0.045 * rand01(rng), AudioExciteKind::Impact, 0.068f, 0.16f, dynamics::BodyShape::Sphere, true, 50u, 0.95f);
        pushSub(0.390 + 0.060 * rand01(rng), AudioExciteKind::Impact, 0.048f, 0.10f, dynamics::BodyShape::Sphere, true, 51u, 1.05f);
    } else {
        // High-hardness metal shear snap + secondary buckle ring.
        pushSub(0.018 + 0.010 * rand01(rng), AudioExciteKind::Impact, baseSz * 0.56f, 0.62f, dynamics::BodyShape::Slab, false, 1, 0.3f);
        pushSub(0.052 + 0.018 * rand01(rng), AudioExciteKind::Impact, baseSz * 0.38f, 0.38f, dynamics::BodyShape::Rod, false, 2, 0.4f);
    }
    return out;
}

} // namespace bro::engine
