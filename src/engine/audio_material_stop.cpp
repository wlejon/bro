// A body heard stopping (AudioMaterialDesc::stopWeight): which bodies are, and the level
// make-up that keeps one as loud as the same body static, whatever its mass.

#include "engine/audio_materials.h"

#include <broaudio/ear/ear.h>

#if defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace bro::engine {

namespace {

constexpr float kStopSize0 = 0.05f;                          // StopLevels' first size; each next doubles
constexpr float kStopMassFactor0 = 0.001f;                   // first mass, of the solid's; each next x10
constexpr dynamics::BodyShape kStopShape = dynamics::BodyShape::Box;

float solidMass(float density, float size) { return std::max(1.0f, density) * size * size * size; }

struct Level {
    float lufs = -120.0f;
    float peak = 0.0f;
};

// One strike of `trigger` (as calibration strikes: 0.45 s, impulse at 5 ms): its loudness
// (LUFS, else RMS where too short to gate) and peak.
Level strike(const std::shared_ptr<const broaudio::SynthGraph>& graph, broaudio::SynthTrigger trigger) {
    Level out;
    if (!graph) return out;
    broaudio::SynthRenderOptions ro;
    ro.sampleRate = 48000;
    ro.maxSeconds = 0.45;
    ro.compiled = false;
    ro.trigger = std::move(trigger);
    ro.excitations = {{0.005, 0, broaudio::SynthExciteMode::Impulse, 1.0f}};
    const std::vector<float> pcm = broaudio::renderSynth(graph, ro);
    if (pcm.empty()) return out;
    for (float s : pcm) out.peak = std::max(out.peak, std::fabs(s));
    broaudio::ear::Clip clip;
    clip.samples = pcm;
    clip.sampleRate = 48000;
    clip.channels = 1;
    const auto meas = broaudio::ear::measure(clip);
    out.lufs = std::isfinite(meas.loudness) ? static_cast<float>(meas.loudness)
                                            : static_cast<float>(std::max(-120.0, meas.rmsDb));
    return out;
}

// A measuring thread yields to the audio thread, the frame and the GPU driver: on a
// machine with few cores it otherwise slows them all.
void lowerThreadPriority() {
#if defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);
#elif defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
}

// The make-up that brings `lv` to `ref`'s loudness, its peak never above ref's.
float makeupFor(const Level& ref, const Level& lv) {
    float g = std::pow(10.0f, (ref.lufs - lv.lufs) / 20.0f);
    if (lv.peak > 1e-9f && ref.peak > 0.0f) g = std::min(g, ref.peak / lv.peak);
    return std::clamp(g, 1e-3f, 1e5f);
}

} // namespace

bool AudioMaterialLibrary::hearsStop(uint16_t materialId, dynamics::BodyShape shape, float massKg) const {
    // Only a compact body (sphere, box, capsule) meets the floor with its whole mass behind
    // the contact; a slab, rod or mesh strikes with an edge or a span that rings.
    const bool compact = shape == dynamics::BodyShape::Sphere || shape == dynamics::BodyShape::Box ||
                         shape == dynamics::BodyShape::Capsule;
    return compact && massKg > 0.0f && get(materialId).stopWeight > 0.0f;
}

void AudioMaterialLibrary::resetStopLevels(uint16_t id) {
    stopLevelsReady_[id] = 0;
    stopLevels_[id] = StopLevels{};
    pendingStopLevels_[id] = {};
    stopDirect_.clear();
}

// Each cell: the static box of that size struck, and the same box of that mass heard
// stopping, unlevelled; the make-up brings the stop's loudness to the static's, but never
// its peak above the static's (the calibration's headroom holds). Measured on a thread
// from the material's first stop, so an app that never stops a body pays nothing.
void AudioMaterialLibrary::startStopLevels(uint16_t id) const {
    const AudioMaterialDesc& m = materials_[id];
    if (m.stopWeight <= 0.0f) return;
    std::vector<broaudio::SynthTrigger> statics, stops;
    for (int i = 0; i < StopLevels::kSizes; ++i) {
        const float size = kStopSize0 * std::ldexp(1.0f, i);
        statics.push_back(buildBodyTrigger(id, size, kStopShape, m.hardness, 1));
        for (int j = 0; j < StopLevels::kMasses; ++j) {
            const float mass = solidMass(m.density, size) * kStopMassFactor0 * std::pow(10.0f, static_cast<float>(j));
            stops.push_back(buildBodyTrigger(id, size, kStopShape, m.hardness, 1, mass, /*levelled=*/false));
        }
    }
    auto measure = [](std::shared_ptr<const broaudio::SynthGraph> graph, std::vector<broaudio::SynthTrigger> st,
                      std::vector<broaudio::SynthTrigger> sp) {
        lowerThreadPriority();
        StopLevels out;
        for (int i = 0; i < StopLevels::kSizes; ++i) {
            const Level ref = strike(graph, std::move(st[static_cast<size_t>(i)]));
            for (int j = 0; j < StopLevels::kMasses; ++j) {
                const size_t k = static_cast<size_t>(i * StopLevels::kMasses + j);
                out.gain[k] = makeupFor(ref, strike(graph, std::move(sp[k])));
            }
        }
        out.valid = true;
        return out;
    };
    pendingStopLevels_[id] =
        std::async(std::launch::async, measure, bodyGraphForMaterial(id), std::move(statics), std::move(stops)).share();
}

float AudioMaterialLibrary::stopMakeup(uint16_t materialId, float sizeMetres, float massKg) const {
    const uint16_t id = materialId < materials_.size() ? materialId : 0;
    if (!stopLevelsReady_[id]) {
        if (!pendingStopLevels_[id].valid()) startStopLevels(id);
        // Struck while the table is still being measured: measure this cell alone
        // (two strikes) rather than hold the hit until all 48 are done.
        if (!pendingStopLevels_[id].valid() ||
            pendingStopLevels_[id].wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return stopMakeupDirect(id, sizeMetres, massKg);
        }
        stopLevels_[id] = pendingStopLevels_[id].get();
        stopLevelsReady_[id] = 1;
        stopDirect_.clear();
    }
    const StopLevels& L = stopLevels_[id];
    if (!L.valid) return 1.0f;
    // Bilinear in log size and log mass (of the solid's at that size), held at the edges.
    const float size = std::max(1e-3f, sizeMetres);
    const float x = std::clamp(std::log2(size / kStopSize0), 0.0f, static_cast<float>(StopLevels::kSizes - 1));
    const float factor = std::max(1e-9f, massKg) / solidMass(materials_[id].density, size);
    const float y = std::clamp(std::log10(factor / kStopMassFactor0), 0.0f, static_cast<float>(StopLevels::kMasses - 1));
    const int x0 = std::min(static_cast<int>(x), StopLevels::kSizes - 2);
    const int y0 = std::min(static_cast<int>(y), StopLevels::kMasses - 2);
    const float fx = x - static_cast<float>(x0), fy = y - static_cast<float>(y0);
    auto at = [&](int i, int j) { return std::log(L.gain[static_cast<size_t>(i * StopLevels::kMasses + j)]); };
    const float lg = (1 - fx) * ((1 - fy) * at(x0, y0) + fy * at(x0, y0 + 1)) +
                     fx * ((1 - fy) * at(x0 + 1, y0) + fy * at(x0 + 1, y0 + 1));
    return std::exp(lg);
}

void AudioMaterialLibrary::prepareStops(uint16_t id) const {
    if (id >= materials_.size() || stopLevelsReady_[id] || pendingStopLevels_[id].valid()) return;
    if (materials_[id].stopWeight > 0.0f) startStopLevels(id);
}

float AudioMaterialLibrary::stopMakeupDirect(uint16_t id, float sizeMetres, float massKg) const {
    const float size = std::max(1e-3f, sizeMetres);
    const auto qs = static_cast<int32_t>(std::lround(4.0f * std::log2(size)));
    const auto qm = static_cast<int32_t>(std::lround(4.0f * std::log10(std::max(1e-9f, massKg))));
    const uint64_t key = (static_cast<uint64_t>(id) << 48) | (static_cast<uint64_t>(static_cast<uint16_t>(qs)) << 16) |
                         static_cast<uint64_t>(static_cast<uint16_t>(qm));
    if (auto it = stopDirect_.find(key); it != stopDirect_.end()) return it->second;
    const AudioMaterialDesc& m = materials_[id];
    const auto graph = bodyGraphForMaterial(id);
    const Level ref = strike(graph, buildBodyTrigger(id, size, kStopShape, m.hardness, 1));
    const Level lv = strike(graph, buildBodyTrigger(id, size, kStopShape, m.hardness, 1, massKg, /*levelled=*/false));
    const float g = makeupFor(ref, lv);
    stopDirect_.emplace(key, g);
    return g;
}

} // namespace bro::engine
