#include "engine/audio_replay.h"

#include <broaudio/synth/synth_graph.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace bro::engine {

std::vector<float> renderExcitationReplay(const AudioMaterialLibrary& materials,
                                          const ReplayCapture& capture,
                                          const ReplayRenderOptions& opts) {
    const int sr = std::clamp(opts.sampleRate, 8000, 192000);
    const double dur = std::clamp(opts.durationSec, 0.01, 120.0);
    const size_t totalFrames = static_cast<size_t>(std::llround(dur * static_cast<double>(sr)));
    std::vector<float> mix(totalFrames, 0.0f);
    if (capture.events.empty() || !materials.bodyGraph()) return mix;

    const float* lpos = opts.useListenerOverride ? opts.listenerPos : capture.listenerPos;
    const float c = std::max(1.0f, opts.speedOfSound);
    const float refDist = std::max(0.1f, opts.refDistance);

    // Group events by emitterId in deterministic sorted emitterId order so
    // multiple knocks on one emitter superpose on a single SynthVoice.
    struct EmitterGroup {
        uint32_t emitterId = 0;
        uint16_t materialId = 0;
        dynamics::BodyShape shape = dynamics::BodyShape::Box;
        float sizeMetres = 1.0f;
        float massKg = 0.0f;
        float contactHardness = -1.0f;
        std::vector<const RecordedExcitation*> evs;
    };
    std::unordered_map<uint32_t, EmitterGroup> byEmitter;
    for (const RecordedExcitation& e : capture.events) {
        auto& g = byEmitter[e.emitterId];
        if (g.evs.empty()) {
            g.emitterId = e.emitterId;
            g.materialId = e.materialId;
            g.shape = e.shape;
            g.sizeMetres = e.sizeMetres;
            g.massKg = e.massKg;
            g.contactHardness = e.contactHardness;
        }
        if (e.contactHardness >= 0.0f) g.contactHardness = e.contactHardness;
        g.evs.push_back(&e);
    }

    std::vector<uint32_t> order;
    order.reserve(byEmitter.size());
    for (const auto& [id, _] : byEmitter) order.push_back(id);
    std::sort(order.begin(), order.end());

    if (opts.compiled) {
        for (uint8_t a = 0; a < static_cast<uint8_t>(AudioMaterialArchetype::Count); ++a) {
            if (const auto& g = materials.bodyGraph(static_cast<AudioMaterialArchetype>(a))) {
                g->precompile();
            }
        }
    }

    for (uint32_t id : order) {
        EmitterGroup& grp = byEmitter[id];
        const auto& graph = materials.bodyGraphForMaterial(grp.materialId);
        if (!graph) continue;
        std::stable_sort(grp.evs.begin(), grp.evs.end(), [](const RecordedExcitation* a, const RecordedExcitation* b) {
            return a->simTime < b->simTime;
        });

        // Compute average distance attenuation and air propagation delay for this emitter.
        const RecordedExcitation* first = grp.evs[0];
        const float dx = first->position[0] - lpos[0];
        const float dy = first->position[1] - lpos[1];
        const float dz = first->position[2] - lpos[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float distGain = refDist / (refDist + std::max(0.0f, dist - refDist));
        const float matGain = materials.referenceGain(grp.materialId);
        const double propDelaySec = static_cast<double>(dist / c);

        broaudio::SynthRenderOptions ro;
        ro.sampleRate = sr;
        ro.maxSeconds = dur;
        ro.compiled = opts.compiled;
        ro.persistent = true;
        ro.trigger = materials.buildBodyTrigger(grp.materialId, grp.sizeMetres, grp.shape,
                                                grp.contactHardness, id + 1u, grp.massKg);
        ro.excitations.reserve(grp.evs.size());
        for (const RecordedExcitation* e : grp.evs) {
            broaudio::SynthOfflineExcitation oe;
            oe.time = std::max(0.0, (e->simTime - capture.startSimTime) + propDelaySec);
            if (oe.time >= dur) continue;
            const uint8_t ch = e->kind == AudioExciteKind::Blast
                                   ? 0u
                                   : static_cast<uint8_t>(std::min<int>(static_cast<int>(e->kind), 3));
            oe.channel = ch;
            oe.mode = (e->kind == AudioExciteKind::Slide || e->kind == AudioExciteKind::Roll)
                          ? broaudio::SynthExciteMode::Continuous
                          : broaudio::SynthExciteMode::Impulse;
            oe.amplitude = e->magnitude;
            ro.excitations.push_back(oe);
        }
        if (ro.excitations.empty()) continue;

        const std::vector<float> voicePcm = broaudio::renderSynth(graph, ro);
        const float gain = distGain * matGain;
        const size_t n = std::min(totalFrames, voicePcm.size());
        for (size_t i = 0; i < n; ++i) {
            mix[i] += voicePcm[i] * gain;
        }
    }

    // Soft-limit safety ceiling on offline mix to avoid hard digital clipping.
    for (float& s : mix) {
        if (s > 0.98f) s = 0.98f + 0.02f * std::tanh((s - 0.98f) * 5.0f);
        else if (s < -0.98f) s = -0.98f + 0.02f * std::tanh((s + 0.98f) * 5.0f);
    }
    return mix;
}

} // namespace bro::engine
