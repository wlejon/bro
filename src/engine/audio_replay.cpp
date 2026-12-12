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

// Deterministic 4-delay Hadamard FDN late reverb tail parameterized by Eyring/Sabine RT60 + HF damping.
void applyOfflineLateReverb(std::vector<float>& mix, int ch, int sr,
                            float reverbSend, float rt60Sec, float hfDamping) {
    if (reverbSend <= 0.02f || mix.empty()) return;
    const size_t totalFrames = mix.size() / static_cast<size_t>(ch);
    const float srScale = static_cast<float>(sr) / 48000.0f;
    const size_t dLens[4] = {
        std::max<size_t>(64, static_cast<size_t>(std::llround(1423.0f * srScale))),
        std::max<size_t>(64, static_cast<size_t>(std::llround(1913.0f * srScale))),
        std::max<size_t>(64, static_cast<size_t>(std::llround(2389.0f * srScale))),
        std::max<size_t>(64, static_cast<size_t>(std::llround(2903.0f * srScale))),
    };
    std::vector<float> lines[4];
    float lp[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float fb[4];
    size_t idx[4] = {0, 0, 0, 0};
    const float safeRt = std::clamp(rt60Sec, 0.12f, 4.5f);
    const float damp = std::clamp(hfDamping, 0.05f, 0.90f);
    for (int k = 0; k < 4; ++k) {
        lines[k].assign(dLens[k], 0.0f);
        const float delaySec = static_cast<float>(dLens[k]) / static_cast<float>(sr);
        fb[k] = std::clamp(std::pow(10.0f, -3.0f * delaySec / safeRt), 0.15f, 0.96f);
    }

    const float wet = std::clamp(reverbSend * 0.45f, 0.0f, 0.65f);
    for (size_t i = 0; i < totalFrames; ++i) {
        const float inMono = (ch == 2) ? 0.5f * (mix[i * 2] + mix[i * 2 + 1]) : mix[i];
        float r[4];
        for (int k = 0; k < 4; ++k) {
            const float raw = lines[k][idx[k]];
            lp[k] = lp[k] * damp + raw * (1.0f - damp);
            r[k] = lp[k] * fb[k];
        }
        // 4x4 orthogonal Hadamard mixing matrix (1/2 factor preserves energy)
        const float h0 = 0.5f * (r[0] + r[1] + r[2] + r[3]);
        const float h1 = 0.5f * (r[0] - r[1] + r[2] - r[3]);
        const float h2 = 0.5f * (r[0] + r[1] - r[2] - r[3]);
        const float h3 = 0.5f * (r[0] - r[1] - r[2] + r[3]);
        const float next[4] = {h0 + inMono * 0.5f, h1 + inMono * 0.5f, h2 + inMono * 0.5f, h3 + inMono * 0.5f};
        for (int k = 0; k < 4; ++k) {
            lines[k][idx[k]] = next[k];
            idx[k] = (idx[k] + 1) % dLens[k];
        }
        if (ch == 2) {
            mix[i * 2]     += wet * (r[0] + r[2]) * 0.5f;
            mix[i * 2 + 1] += wet * (r[1] + r[3]) * 0.5f;
        } else {
            mix[i] += wet * (r[0] + r[1] + r[2] + r[3]) * 0.25f;
        }
    }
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

    float lRight[3] = {
        opts.listenerFwd[1] * opts.listenerUp[2] - opts.listenerFwd[2] * opts.listenerUp[1],
        opts.listenerFwd[2] * opts.listenerUp[0] - opts.listenerFwd[0] * opts.listenerUp[2],
        opts.listenerFwd[0] * opts.listenerUp[1] - opts.listenerFwd[1] * opts.listenerUp[0],
    };
    const float rLen = std::sqrt(lRight[0] * lRight[0] + lRight[1] * lRight[1] + lRight[2] * lRight[2]);
    if (rLen > 1e-5f) { lRight[0] /= rLen; lRight[1] /= rLen; lRight[2] /= rLen; }
    else { lRight[0] = 1.0f; lRight[1] = 0.0f; lRight[2] = 0.0f; }

    EnvironmentProbeResult envProbe;
    const bool useFullAcoustics = (opts.acoustics && opts.worldAudio != nullptr);
    if (useFullAcoustics) {
        envProbe = opts.worldAudio->acoustics().probeEnvironmentAt(*opts.worldAudio, lpos);
    }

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

        PointAcousticsResult ptAc;
        if (useFullAcoustics) {
            ptAc = opts.worldAudio->acoustics().evaluatePointAcoustics(
                *opts.worldAudio, lpos, lRight, first->position, grp.sizeMetres, c, static_cast<float>(sr));
        }
        const float occ = ptAc.occlusion;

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

        // Mix bounce-to-listener validated early reflection taps when acoustics is enabled.
        if (useFullAcoustics && ptAc.tapCount > 0) {
            for (int ti = 0; ti < ptAc.tapCount; ++ti) {
                const auto& tap = ptAc.taps[static_cast<size_t>(ti)];
                const size_t delay = static_cast<size_t>(std::max(0.0f, tap.delayFrames));
                const float lpC = std::clamp(tap.lpCoeff, 0.05f, 0.92f);
                const float lpA = 1.0f - lpC;
                float z = 0.0f;
                for (size_t i = 0; i < n && (i + delay) < totalFrames; ++i) {
                    z = z * lpC + (voicePcm[i] * matGain) * lpA;
                    const size_t dst = i + delay;
                    if (ch == 2) {
                        mix[dst * 2]     += z * tap.gainL;
                        mix[dst * 2 + 1] += z * tap.gainR;
                    } else {
                        mix[dst] += z * 0.5f * (tap.gainL + tap.gainR);
                    }
                }
            }
        }
    }

    if (useFullAcoustics) {
        applyOfflineLateReverb(mix, ch, sr, envProbe.reverbSend, envProbe.rt60Sec, envProbe.hfDamping);
    }

    // Soft-limit safety ceiling on offline mix to avoid hard digital clipping.
    for (float& s : mix) {
        if (s > 0.98f) s = 0.98f + 0.02f * std::tanh((s - 0.98f) * 5.0f);
        else if (s < -0.98f) s = -0.98f + 0.02f * std::tanh((s + 0.98f) * 5.0f);
    }
    return mix;
}

} // namespace bro::engine
