#include "engine/audio_replay.h"
#include "engine/audio_acoustics.h"
#include "engine/audio_emitter_manager.h"
#include "engine/audio_pair_cache.h"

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

// Deterministic modulated 8-line true-stereo Hadamard FDN late reverb with
// 2-stage stereo allpass input diffusion and mean-free-path pre-delay.
void applyOfflineLateReverb(std::vector<float>& mix, int ch, int sr,
                            float reverbSend, float rt60Sec, float hfDamping,
                            float meanFreePathM, float speedOfSound) {
    if (reverbSend <= 0.02f || mix.empty()) return;
    const size_t totalFrames = mix.size() / static_cast<size_t>(ch);
    const float srScale = static_cast<float>(sr) / 48000.0f;
    static constexpr float kBase48k[8] = {941.0f, 1153.0f, 1399.0f, 1667.0f, 1949.0f, 2237.0f, 2503.0f, 2777.0f};
    static constexpr float kAp48k[2][2] = {{149.0f, 223.0f}, {163.0f, 241.0f}};
    static constexpr float kLfoHz[8] = {0.31f, 0.43f, 0.57f, 0.71f, 0.83f, 0.97f, 1.13f, 1.27f};
    static constexpr float kHadamardNorm = 0.35355339f;

    size_t dLens[8], bufCaps[8];
    std::vector<float> lines[8];
    float lp[8] = {}, fb[8] = {}, lfoC[8] = {}, lfoS[8] = {}, lfoStep[8] = {};
    size_t wIdx[8] = {};
    const float safeRt = std::clamp(rt60Sec, 0.12f, 4.5f);
    const float damp = std::clamp(hfDamping, 0.05f, 0.92f);
    const float modDepth = 4.5f * srScale;
    for (int k = 0; k < 8; ++k) {
        dLens[k] = std::max<size_t>(64, static_cast<size_t>(std::llround(kBase48k[k] * srScale)) | 1u);
        bufCaps[k] = dLens[k] + static_cast<size_t>(std::ceil(modDepth * 2.0f)) + 8u;
        lines[k].assign(bufCaps[k], 0.0f);
        const float delaySec = static_cast<float>(dLens[k]) / static_cast<float>(sr);
        fb[k] = std::clamp(std::pow(10.0f, -3.0f * delaySec / safeRt), 0.12f, 0.975f);
        const float ph0 = 0.78539816f * static_cast<float>(k);
        lfoC[k] = std::cos(ph0);
        lfoS[k] = std::sin(ph0);
        lfoStep[k] = 6.2831853f * kLfoHz[k] / static_cast<float>(sr);
    }

    std::vector<float> apBuf[2][2];
    size_t apLen[2][2] = {}, apPos[2][2] = {};
    for (int cIdx = 0; cIdx < 2; ++cIdx) {
        for (int st = 0; st < 2; ++st) {
            apLen[cIdx][st] = std::max<size_t>(17, static_cast<size_t>(std::llround(kAp48k[cIdx][st] * srScale)) | 1u);
            apBuf[cIdx][st].assign(apLen[cIdx][st], 0.0f);
        }
    }
    auto runAllpass = [&](int cIdx, float x) noexcept {
        for (int st = 0; st < 2; ++st) {
            auto& b = apBuf[cIdx][st];
            const size_t p = apPos[cIdx][st];
            const float d = b[p];
            const float v = x - 0.62f * d;
            b[p] = v;
            x = d + 0.62f * v;
            apPos[cIdx][st] = (p + 1) % apLen[cIdx][st];
        }
        return x;
    };

    const size_t preDelay = std::clamp<size_t>(
        static_cast<size_t>(std::llround((std::max(0.0f, meanFreePathM) * 0.5f / std::max(50.0f, speedOfSound)) * sr)),
        1, static_cast<size_t>(0.045f * sr));
    std::vector<float> preL(preDelay, 0.0f), preR(preDelay, 0.0f);
    size_t prePos = 0;

    const float wet = std::clamp(reverbSend * 0.36f, 0.0f, 0.60f);
    for (size_t i = 0; i < totalFrames; ++i) {
        const float rawL = (ch == 2) ? mix[i * 2] : mix[i];
        const float rawR = (ch == 2) ? mix[i * 2 + 1] : mix[i];
        const float inL = runAllpass(0, preL[prePos]);
        const float inR = runAllpass(1, preR[prePos]);
        preL[prePos] = rawL;
        preR[prePos] = rawR;
        if (++prePos >= preDelay) prePos = 0;

        float r[8];
        for (int k = 0; k < 8; ++k) {
            const float eps = lfoStep[k];
            const float nc = lfoC[k] - eps * lfoS[k];
            const float ns = lfoS[k] + eps * nc;
            lfoC[k] = nc;
            lfoS[k] = ns;

            const float dSamp = static_cast<float>(dLens[k]) + modDepth * ns;
            const size_t cap = bufCaps[k];
            float rPos = static_cast<float>(wIdx[k]) - dSamp;
            while (rPos < 0.0f) rPos += static_cast<float>(cap);
            const size_t i0 = static_cast<size_t>(rPos) % cap;
            const size_t i1 = (i0 + 1) % cap;
            const float frac = rPos - std::floor(rPos);
            const float raw = lines[k][i0] + frac * (lines[k][i1] - lines[k][i0]);
            lp[k] = lp[k] * damp + raw * (1.0f - damp);
            r[k] = lp[k] * fb[k];
        }
        const float a0 = r[0] + r[1], a1 = r[0] - r[1];
        const float a2 = r[2] + r[3], a3 = r[2] - r[3];
        const float a4 = r[4] + r[5], a5 = r[4] - r[5];
        const float a6 = r[6] + r[7], a7 = r[6] - r[7];
        const float b0 = a0 + a2, b1 = a1 + a3, b2 = a0 - a2, b3 = a1 - a3;
        const float b4 = a4 + a6, b5 = a5 + a7, b6 = a4 - a6, b7 = a5 - a7;
        const float h[8] = {
            (b0 + b4) * kHadamardNorm, (b1 + b5) * kHadamardNorm,
            (b2 + b6) * kHadamardNorm, (b3 + b7) * kHadamardNorm,
            (b0 - b4) * kHadamardNorm, (b1 - b5) * kHadamardNorm,
            (b2 - b6) * kHadamardNorm, (b3 - b7) * kHadamardNorm,
        };
        const float xL = (inL + 0.16f * inR) * 0.25f;
        const float xR = (inR + 0.16f * inL) * 0.25f;
        const float inj[8] = {xL, xR, xL, -xR, -xL, xR, xL, xR};
        for (int k = 0; k < 8; ++k) {
            lines[k][wIdx[k]] = h[k] + inj[k];
            wIdx[k] = (wIdx[k] + 1) % bufCaps[k];
        }
        if (ch == 2) {
            mix[i * 2]     += wet * (r[0] + r[2] - r[4] + r[6] + 0.25f * (r[1] - r[5]));
            mix[i * 2 + 1] += wet * (r[1] - r[3] + r[5] + r[7] + 0.25f * (r[0] + r[4]));
        } else {
            mix[i] += wet * (b0 + b4) * 0.25f;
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

    // If all captured events carry explicit 0-based timestamps earlier than
    // capture.startSimTime (e.g. `{ simTime: 0.05 }` after the session clock moved),
    // interpret timestamps relative to 0.0 rather than collapsing them onto sample 0.
    double timeOrigin = capture.startSimTime;
    if (timeOrigin > 0.0 && !capture.events.empty()) {
        double maxEvTime = -1.0;
        for (const RecordedExcitation& e : capture.events) maxEvTime = std::max(maxEvTime, e.simTime);
        if (maxEvTime >= 0.0 && maxEvTime < timeOrigin) timeOrigin = 0.0;
    }
    // Expand single structural fracture excitations into multi-stage cleavage + debris cascades
    // when rendering in film or auto quality mode.
    std::vector<RecordedExcitation> expandedEvents;
    const std::vector<RecordedExcitation>* eventStream = &capture.events;
    if (opts.quality != ReplayQualityMode::Realtime) {
        bool hasFracture = false;
        for (const RecordedExcitation& e : capture.events) {
            if (e.kind == AudioExciteKind::Fracture && e.magnitude > 1e-4f) {
                hasFracture = true;
                break;
            }
        }
        if (hasFracture) {
            expandedEvents.reserve(capture.events.size() * 4);
            uint32_t fracSalt = 0;
            for (const RecordedExcitation& e : capture.events) {
                if (e.kind == AudioExciteKind::Fracture && e.magnitude > 1e-4f) {
                    const auto sub = AudioPairCache::expandFractureCascade(materials, e, ++fracSalt);
                    expandedEvents.insert(expandedEvents.end(), sub.begin(), sub.end());
                } else {
                    expandedEvents.push_back(e);
                }
            }
            eventStream = &expandedEvents;
        }
    }

    struct EmitterGroup {
        uint32_t emitterId = 0;
        uint16_t materialId = 0;
        uint16_t partnerMaterialId = 0xFFFFu;
        dynamics::BodyShape shape = dynamics::BodyShape::Box;
        float sizeMetres = 1.0f;
        float massKg = 0.0f;
        bool explicitMass = false;
        float contactHardness = -1.0f;
        std::vector<const RecordedExcitation*> evs;
    };
    std::unordered_map<uint32_t, EmitterGroup> byEmitter;
    for (const RecordedExcitation& e : *eventStream) {
        auto& g = byEmitter[e.emitterId];
        if (g.evs.empty()) {
            g.emitterId = e.emitterId;
            g.materialId = e.materialId;
            g.partnerMaterialId = e.partnerMaterialId;
            g.shape = e.shape;
            g.sizeMetres = e.sizeMetres;
            g.massKg = e.massKg;
            g.explicitMass = e.explicitMass;
            g.contactHardness = e.contactHardness;
        }
        if (e.contactHardness >= 0.0f) g.contactHardness = e.contactHardness;
        if (e.partnerMaterialId < materials.count()) g.partnerMaterialId = e.partnerMaterialId;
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

        const bool wantContinuum =
            (opts.quality == ReplayQualityMode::Film && grp.massKg > 0.0f) ||
            (opts.quality == ReplayQualityMode::Auto && grp.explicitMass && grp.massKg > 0.0f);

        std::vector<float> voicePcm;
        broaudio::SynthRenderOptions ro;
        ro.sampleRate = sr;
        ro.maxSeconds = dur;
        ro.compiled = opts.compiled;
        ro.persistent = true;
        ro.trigger = materials.buildBodyTrigger(grp.materialId, grp.sizeMetres, grp.shape,
                                                grp.contactHardness, id + 1u, grp.massKg,
                                                true, grp.partnerMaterialId);
        ro.excitations.reserve(grp.evs.size());

        uint32_t hitIdx = 0;
        for (const RecordedExcitation* e : grp.evs) {
            const double oeTime = std::max(0.0, (e->simTime - timeOrigin) + propDelaySec);
            if (oeTime >= dur) continue;

            if (wantContinuum && e->kind == AudioExciteKind::Impact && e->magnitude > 1e-4f) {
                float effMass = grp.massKg;
                if (!grp.explicitMass) {
                    const float rho = std::max(100.0f, materials.get(grp.materialId).density);
                    const float sz = std::clamp(grp.sizeMetres, 0.02f, 16.0f);
                    const float volFactor = (grp.shape == dynamics::BodyShape::Slab)   ? 0.055f
                                          : (grp.shape == dynamics::BodyShape::Rod)    ? 0.012f
                                          : (grp.shape == dynamics::BodyShape::Sphere) ? 0.5236f
                                                                                       : 0.32f;
                    effMass = std::max(0.005f, rho * sz * sz * sz * volFactor);
                }
                AudioPairCache::PairImpactSpec ps;
                ps.bodyMatId = grp.materialId;
                ps.partnerMatId = e->partnerMaterialId < materials.count() ? e->partnerMaterialId : grp.partnerMaterialId;
                ps.shape = grp.shape;
                ps.sizeMetres = grp.sizeMetres;
                ps.massKg = effMass;
                ps.speedMps = e->impactSpeed;
                ps.contactHardness = e->contactHardness >= 0.0f ? e->contactHardness : grp.contactHardness;
                ps.variantSeed = hitIdx++;
                ps.sampleRate = sr;

                const std::vector<float> pairPcm = AudioPairCache::renderPairImpact(materials, ps, e->magnitude);
                if (!pairPcm.empty()) {
                    if (voicePcm.empty()) voicePcm.assign(totalFrames, 0.0f);
                    const size_t offset = static_cast<size_t>(std::llround(oeTime * static_cast<double>(sr)));
                    if (offset < totalFrames) {
                        const size_t copyN = std::min(pairPcm.size(), totalFrames - offset);
                        for (size_t i = 0; i < copyN; ++i) voicePcm[offset + i] += pairPcm[i];
                    }
                    continue;
                }
            }

            broaudio::SynthOfflineExcitation oe;
            oe.time = oeTime;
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
        if (!ro.excitations.empty()) {
            const std::vector<float> synthPcm = broaudio::renderSynth(graph, ro);
            if (voicePcm.empty()) {
                voicePcm = synthPcm;
            } else {
                const size_t addN = std::min(voicePcm.size(), synthPcm.size());
                for (size_t i = 0; i < addN; ++i) voicePcm[i] += synthPcm[i];
            }
        }
        if (voicePcm.empty()) continue;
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

        // Mix bounce-to-listener validated early reflection taps with Woodworth binaural ITD & head shadow.
        if (useFullAcoustics && ptAc.tapCount > 0) {
            const double maxHalfItd = 0.00033 * static_cast<double>(sr);
            for (int ti = 0; ti < ptAc.tapCount; ++ti) {
                const auto& tap = ptAc.taps[static_cast<size_t>(ti)];
                const double baseDelay = std::max(0.0, static_cast<double>(tap.delayFrames));
                const float baseLp = std::clamp(tap.lpCoeff, 0.05f, 0.94f);
                if (ch == 2) {
                    const float eL = tap.gainL * tap.gainL, eR = tap.gainR * tap.gainR;
                    const float lat = (eL + eR > 1e-12f) ? std::clamp((eR - eL) / (eL + eR), -1.0f, 1.0f) : 0.0f;
                    const float absLat = std::fabs(lat);
                    const double halfItd = (lat >= 0.0f ? 1.0 : -1.0) * maxHalfItd *
                                           static_cast<double>((std::asin(absLat) + absLat) * 0.3889845f);
                    const double dL = std::max(0.0, baseDelay + halfItd);
                    const double dR = std::max(0.0, baseDelay - halfItd);
                    const float lpL = lat > 0.0f ? std::clamp(baseLp + 0.28f * lat * (0.96f - baseLp), 0.05f, 0.96f) : baseLp;
                    const float lpR = lat < 0.0f ? std::clamp(baseLp - 0.28f * lat * (0.96f - baseLp), 0.05f, 0.96f) : baseLp;
                    float zL = 0.0f, zR = 0.0f;
                    for (size_t i = 0; i < totalFrames; ++i) {
                        const double fi = static_cast<double>(i);
                        const float xL = sampleCubicDelay(voicePcm, fi - dL) * matGain;
                        const float xR = sampleCubicDelay(voicePcm, fi - dR) * matGain;
                        zL = zL * lpL + xL * (1.0f - lpL);
                        zR = zR * lpR + xR * (1.0f - lpR);
                        mix[i * 2]     += zL * tap.gainL;
                        mix[i * 2 + 1] += zR * tap.gainR;
                    }
                } else {
                    const size_t delay = static_cast<size_t>(baseDelay);
                    const float lpA = 1.0f - baseLp;
                    float z = 0.0f;
                    for (size_t i = 0; i < n && (i + delay) < totalFrames; ++i) {
                        z = z * baseLp + (voicePcm[i] * matGain) * lpA;
                        mix[i + delay] += z * 0.5f * (tap.gainL + tap.gainR);
                    }
                }
            }
        }
    }

    if (useFullAcoustics) {
        applyOfflineLateReverb(mix, ch, sr, envProbe.reverbSend, envProbe.rt60Sec,
                               envProbe.hfDamping, envProbe.meanFreePathM, c);
    }

    // Soft-limit safety ceiling on offline mix to avoid hard digital clipping.
    for (float& s : mix) {
        if (s > 0.98f) s = 0.98f + 0.02f * std::tanh((s - 0.98f) * 5.0f);
        else if (s < -0.98f) s = -0.98f + 0.02f * std::tanh((s + 0.98f) * 5.0f);
    }
    return mix;
}

} // namespace bro::engine
