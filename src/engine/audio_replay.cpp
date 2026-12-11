#include "engine/audio_replay.h"
#include "engine/audio_acoustics.h"
#include "engine/audio_emitter_manager.h"

#include <broaudio/spatial/listener.h>
#include <broaudio/synth/synth_graph.h>

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace bro::engine {

namespace {

struct BiquadState {
    float s1 = 0.0f;
    float s2 = 0.0f;
    float process(float x, float b0, float b1, float b2, float a1, float a2) {
        const float y = b0 * x + s1;
        s1 = b1 * x - a1 * y + s2;
        s2 = b2 * x - a2 * y;
        return y;
    }
};

float sampleCubicDelay(const std::vector<float>& buf, double idx) {
    if (buf.empty() || idx < 0.0) return 0.0f;
    const size_t n = buf.size();
    if (idx >= static_cast<double>(n - 1)) return buf[n - 1];
    const size_t i1 = static_cast<size_t>(std::floor(idx));
    const double t = idx - static_cast<double>(i1);
    const size_t i0 = i1 > 0 ? i1 - 1 : 0;
    const size_t i2 = std::min(i1 + 1, n - 1);
    const size_t i3 = std::min(i1 + 2, n - 1);
    const double y0 = buf[i0], y1 = buf[i1], y2 = buf[i2], y3 = buf[i3];
    const double a0 = -0.5 * y0 + 1.5 * y1 - 1.5 * y2 + 0.5 * y3;
    const double a1 = y0 - 2.5 * y1 + 2.0 * y2 - 0.5 * y3;
    const double a2 = -0.5 * y0 + 0.5 * y2;
    const double a3 = y1;
    return static_cast<float>(((a0 * t + a1) * t + a2) * t + a3);
}

float raycastReplayOcclusion(const WorldAudio* worldAudio, const float lpos[3],
                             const float spos[3], float sizeMetres) {
    if (!worldAudio) return 0.0f;
    float toEmit[3] = {spos[0] - lpos[0], spos[1] - lpos[1], spos[2] - lpos[2]};
    const float dist = std::sqrt(toEmit[0] * toEmit[0] + toEmit[1] * toEmit[1] + toEmit[2] * toEmit[2]);
    if (dist <= 0.25f) return 0.0f;
    toEmit[0] /= dist; toEmit[1] /= dist; toEmit[2] /= dist;

    float refUp[3] = {0.0f, 1.0f, 0.0f};
    if (std::fabs(toEmit[1]) > 0.92f) { refUp[0] = 1.0f; refUp[1] = 0.0f; }
    float u[3] = {
        toEmit[1] * refUp[2] - toEmit[2] * refUp[1],
        toEmit[2] * refUp[0] - toEmit[0] * refUp[2],
        toEmit[0] * refUp[1] - toEmit[1] * refUp[0],
    };
    const float uLen = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    if (uLen > 1e-6f) { u[0] /= uLen; u[1] /= uLen; u[2] /= uLen; }
    float v[3] = {
        u[1] * toEmit[2] - u[2] * toEmit[1],
        u[2] * toEmit[0] - u[0] * toEmit[2],
        u[0] * toEmit[1] - u[1] * toEmit[0],
    };

    const float ap = std::clamp(0.45f * sizeMetres, 0.15f, 1.8f);
    const float offsets[4][2] = {
        {0.0f, 0.0f},
        {ap, 0.0f},
        {-0.5f * ap, 0.866f * ap},
        {-0.5f * ap, -0.866f * ap},
    };
    const float margin = std::clamp(0.35f * sizeMetres + 0.08f, 0.08f, std::min(1.5f, dist * 0.35f));
    float blockedWeight = 0.0f;
    for (int r = 0; r < 4; ++r) {
        float aim[3] = {
            spos[0] + u[0] * offsets[r][0] + v[0] * offsets[r][1] - lpos[0],
            spos[1] + u[1] * offsets[r][0] + v[1] * offsets[r][1] - lpos[1],
            spos[2] + u[2] * offsets[r][0] + v[2] * offsets[r][1] - lpos[2],
        };
        const float rDist = std::sqrt(aim[0] * aim[0] + aim[1] * aim[1] + aim[2] * aim[2]);
        const float checkMax = rDist - margin;
        if (rDist > 1e-5f && checkMax > 0.05f) {
            aim[0] /= rDist; aim[1] /= rDist; aim[2] /= rDist;
            const auto hit = worldAudio->acoustics().raycast(*worldAudio, lpos, aim, checkMax);
            if (hit.hit) {
                blockedWeight += 1.0f - std::clamp(hit.transmission, 0.0f, 0.95f);
            }
        }
    }
    if (blockedWeight <= 0.0f) return 0.0f;
    const float frac = std::clamp(blockedWeight * 0.25f, 0.0f, 1.0f);
    return 0.90f * std::pow(frac, 0.85f);
}

} // namespace

std::vector<float> renderExcitationReplay(const AudioMaterialLibrary& materials,
                                          const ReplayCapture& capture,
                                          const ReplayRenderOptions& opts) {
    const int sr = std::clamp(opts.sampleRate, 8000, 192000);
    const int ch = opts.channels >= 2 ? 2 : 1;
    const double dur = std::clamp(opts.durationSec, 0.01, 120.0);
    const size_t totalFrames = static_cast<size_t>(std::llround(dur * static_cast<double>(sr)));
    std::vector<float> mix(totalFrames * static_cast<size_t>(ch), 0.0f);
    if (capture.events.empty() || !materials.bodyGraph()) return mix;

    const float* lpos = opts.useListenerOverride ? opts.listenerPos : capture.listenerPos;
    const float c = std::max(1.0f, opts.speedOfSound);
    const float refDist = std::max(0.1f, opts.refDistance);

    broaudio::Listener listener;
    listener.posX.store(lpos[0], std::memory_order_relaxed);
    listener.posY.store(lpos[1], std::memory_order_relaxed);
    listener.posZ.store(lpos[2], std::memory_order_relaxed);
    listener.fwdX.store(opts.listenerFwd[0], std::memory_order_relaxed);
    listener.fwdY.store(opts.listenerFwd[1], std::memory_order_relaxed);
    listener.fwdZ.store(opts.listenerFwd[2], std::memory_order_relaxed);
    listener.upX.store(opts.listenerUp[0], std::memory_order_relaxed);
    listener.upY.store(opts.listenerUp[1], std::memory_order_relaxed);
    listener.upZ.store(opts.listenerUp[2], std::memory_order_relaxed);
    broaudio::HeadModel headModel;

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

        const RecordedExcitation* first = grp.evs[0];
        const float dx = first->position[0] - lpos[0];
        const float dy = first->position[1] - lpos[1];
        const float dz = first->position[2] - lpos[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float distGain = refDist / (refDist + std::max(0.0f, dist - refDist));
        const float matGain = materials.referenceGain(grp.materialId);
        const double propDelaySec = static_cast<double>(dist / c);

        const float occ = (opts.acoustics && opts.worldAudio)
                              ? raycastReplayOcclusion(opts.worldAudio, lpos, first->position, grp.sizeMetres)
                              : 0.0f;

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
            const uint8_t ech = e->kind == AudioExciteKind::Blast
                                    ? 0u
                                    : static_cast<uint8_t>(std::min<int>(static_cast<int>(e->kind), 3));
            oe.channel = ech;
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

        if (ch == 1) {
            if (occ > 0.0f) {
                const float occCutoff = 20000.0f * (1.0f - occ) + 400.0f * occ;
                const float coeff = broaudio::onePoleCoeff(occCutoff, sr);
                const float alpha = 1.0f - coeff;
                const float occGain = 1.0f - occ * 0.65f;
                float z = 0.0f;
                for (size_t i = 0; i < n; ++i) {
                    const float x = voicePcm[i] * gain * occGain;
                    z = z * coeff + x * alpha;
                    mix[i] += z;
                }
            } else {
                for (size_t i = 0; i < n; ++i) {
                    mix[i] += voicePcm[i] * gain;
                }
            }
        } else {
            broaudio::SpatialSource src;
            src.spatialEnabled.store(true, std::memory_order_relaxed);
            src.posX.store(first->position[0], std::memory_order_relaxed);
            src.posY.store(first->position[1], std::memory_order_relaxed);
            src.posZ.store(first->position[2], std::memory_order_relaxed);
            src.refDistance.store(refDist, std::memory_order_relaxed);

            const broaudio::SpatialResult sp = broaudio::computeSpatial(listener, src);
            const broaudio::HeadParams hp = broaudio::computeHeadParams(sp, headModel, sr, occ);
            const broaudio::HrtfParams hrtf = broaudio::computeHrtfParams(sp, sr);

            const float panAngle = (std::clamp(sp.pan, -1.0f, 1.0f) + 1.0f) * 0.7853981633974483f;
            const float panL = std::cos(panAngle);
            const float panR = std::sin(panAngle);

            std::vector<float> dryL(n, 0.0f), dryR(n, 0.0f);
            broaudio::SpatialFilter sf;
            BiquadState pinnaL, pinnaR, conchaL, conchaR;
            for (size_t i = 0; i < n; ++i) {
                const float s = voicePcm[i] * gain;
                float l = s * panL;
                float r = s * panR;
                sf.process(l, r, hp);
                l = pinnaL.process(l, hrtf.pB0, hrtf.pB1, hrtf.pB2, hrtf.pA1, hrtf.pA2);
                r = pinnaR.process(r, hrtf.pB0, hrtf.pB1, hrtf.pB2, hrtf.pA1, hrtf.pA2);
                l = conchaL.process(l, hrtf.cB0, hrtf.cB1, hrtf.cB2, hrtf.cA1, hrtf.cA2);
                r = conchaR.process(r, hrtf.cB0, hrtf.cB1, hrtf.cB2, hrtf.cA1, hrtf.cA2);
                dryL[i] = l;
                dryR[i] = r;
            }
            const double lagL = static_cast<double>(hrtf.itdLeftSamples);
            const double lagR = static_cast<double>(hrtf.itdRightSamples);
            for (size_t i = 0; i < totalFrames; ++i) {
                const double fi = static_cast<double>(i);
                const float l = (lagL > 0.0) ? sampleCubicDelay(dryL, fi - lagL)
                                             : (i < n ? dryL[i] : 0.0f);
                const float r = (lagR > 0.0) ? sampleCubicDelay(dryR, fi - lagR)
                                             : (i < n ? dryR[i] : 0.0f);
                mix[i * 2] += l;
                mix[i * 2 + 1] += r;
            }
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
