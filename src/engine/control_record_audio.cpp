#include "engine/control_record_audio.h"
#include "gfx/canvas.h"
#include "render/drawing.h"
#include "util/json_out.h"


#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>

namespace bro::engine {

namespace {

inline float clampSample(float v) {
    if (!std::isfinite(v)) return 0.0f;
    return std::clamp(v, -1.0f, 1.0f);
}

inline void writeLe16(std::ofstream& out, uint16_t v) {
    const char b[2] = {static_cast<char>(v & 0xFFu), static_cast<char>((v >> 8) & 0xFFu)};
    out.write(b, 2);
}

inline void writeLe32(std::ofstream& out, uint32_t v) {
    const char b[4] = {static_cast<char>(v & 0xFFu), static_cast<char>((v >> 8) & 0xFFu),
                       static_cast<char>((v >> 16) & 0xFFu), static_cast<char>((v >> 24) & 0xFFu)};
    out.write(b, 4);
}

int mapEarMsToFrame(double earMs, const std::vector<double>& frameVblankMs, double refreshMs) {
    for (size_t fi = 0; fi < frameVblankMs.size(); ++fi) {
        const double f0 = frameVblankMs[fi];
        const double f1 = (fi + 1 < frameVblankMs.size()) ? frameVblankMs[fi + 1] : (f0 + refreshMs);
        if (earMs >= f0 && earMs < f1) return static_cast<int>(fi);
    }
    if (!frameVblankMs.empty() && earMs >= frameVblankMs.back() && earMs <= frameVblankMs.back() + refreshMs * 1.5) {
        return static_cast<int>(frameVblankMs.size() - 1);
    }
    return -1;
}

// Detect transient onsets in aligned stereo PCM using 1 ms short-term RMS vs a
// trailing 15 ms energy floor (> +12 dB jump and peak > -45 dBFS, 25 ms refractory).
void detectAudioOnsets(RecordAudioAnalysis& out,
                       const std::vector<double>& frameVblankMs,
                       double refreshMs) {
    const int sr = out.sampleRate > 0 ? out.sampleRate : 48000;
    const size_t totalFrames = out.alignedStereo.size() / 2;
    if (totalFrames < 16 || frameVblankMs.empty()) return;

    const size_t winShort = std::max<size_t>(8, static_cast<size_t>(std::lround(sr * 0.001))); // 1 ms
    const size_t hop = std::max<size_t>(4, winShort / 2);                                     // 0.5 ms
    const size_t winBg = std::max<size_t>(winShort * 4, static_cast<size_t>(std::lround(sr * 0.015)));
    const size_t refractory = static_cast<size_t>(std::lround(sr * 0.025));                   // 25 ms

    constexpr float kMinPeak = 0.006f; // ~ -44.4 dBFS
    constexpr float kRiseRatio = 4.0f; // +12 dB over trailing background RMS

    std::vector<double> prefSq(totalFrames + 1, 0.0);
    for (size_t i = 0; i < totalFrames; ++i) {
        const float l = clampSample(out.alignedStereo[i * 2]);
        const float r = clampSample(out.alignedStereo[i * 2 + 1]);
        prefSq[i + 1] = prefSq[i] + 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
    }

    size_t lastOnsetFrame = 0;
    bool haveOnset = false;
    for (size_t pos = 0; pos + winShort <= totalFrames; pos += hop) {
        if (haveOnset && pos < lastOnsetFrame + refractory) continue;
        const double shortRms = std::sqrt((prefSq[pos + winShort] - prefSq[pos]) / static_cast<double>(winShort));
        if (shortRms < kMinPeak * 0.5) continue;

        const size_t bgStart = pos > winBg ? pos - winBg : 0;
        const size_t bgLen = pos - bgStart;
        const double bgRms = bgLen > 0
            ? std::sqrt((prefSq[pos] - prefSq[bgStart]) / static_cast<double>(bgLen))
            : 0.0;
        const double floorRms = std::max(bgRms, 0.0012);
        if (shortRms < floorRms * kRiseRatio) continue;

        const size_t peakEnd = std::min(totalFrames, pos + winShort * 3);
        float localPeak = 0.0f;
        for (size_t k = pos; k < peakEnd; ++k) {
            const float a = std::max(std::fabs(clampSample(out.alignedStereo[k * 2])),
                                     std::fabs(clampSample(out.alignedStereo[k * 2 + 1])));
            if (a > localPeak) localPeak = a;
        }
        if (localPeak < kMinPeak) continue;

        size_t exact = pos;
        const float thresh = std::max(kMinPeak * 0.6f, localPeak * 0.35f);
        for (size_t k = pos; k < peakEnd; ++k) {
            const float a = std::max(std::fabs(clampSample(out.alignedStereo[k * 2])),
                                     std::fabs(clampSample(out.alignedStereo[k * 2 + 1])));
            if (a >= thresh) {
                exact = k;
                break;
            }
        }

        const double tMs = static_cast<double>(exact) * 1000.0 / static_cast<double>(sr);
        const double earMs = out.startMs + tMs;
        const int fIdx = mapEarMsToFrame(earMs, frameVblankMs, refreshMs);

        RecordAudioOnset onset;
        onset.earMs = earMs;
        onset.tMs = tMs;
        onset.frameIndex = fIdx;
        onset.frameOffsetMs = fIdx >= 0 ? (earMs - frameVblankMs[static_cast<size_t>(fIdx)]) : 0.0;
        onset.peak = localPeak;
        onset.peakDb = 20.0f * std::log10(std::max(localPeak, 1e-6f));
        out.onsets.push_back(onset);
        if (fIdx >= 0 && static_cast<size_t>(fIdx) < out.perFrame.size()) {
            out.perFrame[static_cast<size_t>(fIdx)].onsetRelMs.push_back(tMs);
        }

        lastOnsetFrame = exact;
        haveOnset = true;
    }
}

void analyzeAudioQuality(RecordAudioAnalysis& out,
                         const broaudio::LimiterStats& limiterDelta,
                         const std::vector<double>& frameVblankMs,
                         double refreshMs) {
    auto& q = out.quality;
    q.limiterPeakReductionDb = limiterDelta.peakReductionDb;
    q.limiterActiveRatio = limiterDelta.activeRatio();

    const int sr = out.sampleRate > 0 ? out.sampleRate : 48000;
    const size_t totalFrames = out.alignedStereo.size() / 2;
    if (totalFrames == 0) return;

    double sumSq = 0.0;
    double sumDc = 0.0;
    for (size_t i = 0; i < totalFrames; ++i) {
        const float l = out.alignedStereo[i * 2];
        const float r = out.alignedStereo[i * 2 + 1];
        if (!std::isfinite(l) || !std::isfinite(r)) {
            ++q.nanOrInfFrames;
            continue;
        }
        const float a = std::max(std::fabs(l), std::fabs(r));
        if (a > q.peak) q.peak = a;
        if (a >= 0.999f) ++q.clippedFrames;
        sumSq += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
        sumDc += 0.5 * (static_cast<double>(l) + static_cast<double>(r));
        if (i > 0) {
            const float pl = out.alignedStereo[(i - 1) * 2];
            const float pr = out.alignedStereo[(i - 1) * 2 + 1];
            if (std::isfinite(pl) && std::isfinite(pr)) {
                const float st = std::max(std::fabs(l - pl), std::fabs(r - pr));
                if (st > q.maxSampleStep) q.maxSampleStep = st;
            }
        }
    }

    const float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(totalFrames)));
    q.peakDb = 20.0f * std::log10(std::max(q.peak, 1e-6f));
    q.rmsDb = 20.0f * std::log10(std::max(rms, 1e-6f));
    q.crestDb = q.peak > 1e-5f ? (q.peakDb - q.rmsDb) : 0.0f;
    q.dcOffset = static_cast<float>(sumDc / static_cast<double>(totalFrames));

    // Worst 50 ms sliding window DC offset (catches integrator/shaper DC blowups).
    const size_t dcWin = std::max<size_t>(16, static_cast<size_t>(std::lround(sr * 0.050)));
    if (totalFrames >= dcWin) {
        double acc = 0.0;
        for (size_t i = 0; i < dcWin; ++i) {
            acc += 0.5 * (clampSample(out.alignedStereo[i * 2]) + clampSample(out.alignedStereo[i * 2 + 1]));
        }
        q.maxWindowDc = std::max(q.maxWindowDc, static_cast<float>(std::fabs(acc / static_cast<double>(dcWin))));
        for (size_t i = dcWin; i < totalFrames; ++i) {
            acc += 0.5 * (clampSample(out.alignedStereo[i * 2]) + clampSample(out.alignedStereo[i * 2 + 1]));
            acc -= 0.5 * (clampSample(out.alignedStereo[(i - dcWin) * 2]) +
                          clampSample(out.alignedStereo[(i - dcWin) * 2 + 1]));
            const float wdc = static_cast<float>(std::fabs(acc / static_cast<double>(dcWin)));
            if (wdc > q.maxWindowDc) q.maxWindowDc = wdc;
        }
    } else {
        q.maxWindowDc = std::fabs(q.dcOffset);
    }

    // Detect non-onset tail slew/curvature glitches (block-boundary steps,
    // reflection tap jumps, buffer clicks) outside [onset - 5 ms, onset + 35 ms].
    const size_t glitchRefractory = std::max<size_t>(8, static_cast<size_t>(std::lround(sr * 0.003)));
    size_t lastGlitch = 0;
    bool haveGlitch = false;
    for (size_t i = 2; i < totalFrames; ++i) {
        if (haveGlitch && i < lastGlitch + glitchRefractory) continue;
        const float l0 = clampSample(out.alignedStereo[(i - 2) * 2]);
        const float l1 = clampSample(out.alignedStereo[(i - 1) * 2]);
        const float l2 = clampSample(out.alignedStereo[i * 2]);
        const float r0 = clampSample(out.alignedStereo[(i - 2) * 2 + 1]);
        const float r1 = clampSample(out.alignedStereo[(i - 1) * 2 + 1]);
        const float r2 = clampSample(out.alignedStereo[i * 2 + 1]);
        const float d2 = std::max(std::fabs(l2 - 2.0f * l1 + l0), std::fabs(r2 - 2.0f * r1 + r0));
        if (d2 <= 0.14f) continue;

        const double tMs = static_cast<double>(i) * 1000.0 / static_cast<double>(sr);
        bool nearOnset = false;
        for (const RecordAudioOnset& on : out.onsets) {
            if (tMs >= on.tMs - 5.0 && tMs <= on.tMs + 35.0) {
                nearOnset = true;
                break;
            }
        }
        if (nearOnset) continue;

        ++q.slewGlitches;
        if (q.glitchRelMs.size() < 64) q.glitchRelMs.push_back(tMs);
        const int fIdx = mapEarMsToFrame(out.startMs + tMs, frameVblankMs, refreshMs);
        if (fIdx >= 0 && static_cast<size_t>(fIdx) < out.perFrame.size()) {
            ++out.perFrame[static_cast<size_t>(fIdx)].glitches;
        }
        lastGlitch = i;
        haveGlitch = true;
    }

    // Build diagnostic distortion warnings.
    if (q.nanOrInfFrames > 0) q.warnings.push_back("NaN/Inf audio samples (" + std::to_string(q.nanOrInfFrames) + ")");
    if (q.clippedFrames > 0) q.warnings.push_back("full-scale clipping (" + std::to_string(q.clippedFrames) + " frames)");
    if (q.maxWindowDc >= 0.025f) {
        char b[64];
        std::snprintf(b, sizeof(b), "DC offset blowup (max 50ms |DC|=%.3f)", q.maxWindowDc);
        q.warnings.push_back(b);
    }
    if (q.limiterPeakReductionDb <= -3.0f) {
        char b[96];
        std::snprintf(b, sizeof(b), "heavy master limiter crush (peak %.1f dB, active %.1f%%)",
                      q.limiterPeakReductionDb, q.limiterActiveRatio * 100.0);
        q.warnings.push_back(b);
    }
    if (q.slewGlitches > 0) {
        q.warnings.push_back("tail waveform discontinuities/clicks (" + std::to_string(q.slewGlitches) + ")");
    }
    q.clean = q.warnings.empty();
}

} // namespace

RecordAudioAnalysis analyzeRecordedAudio(const broaudio::MonitorCapture& cap,
                                         bool steppedHeadless,
                                         double steppedEpochWallMs,
                                         double steppedEpochAudioSec,
                                         const std::string& backend,
                                         double totalPlayoutLatencyMs,
                                         double limiterLookaheadMs,
                                         const broaudio::LimiterStats& limiterDelta,
                                         const std::vector<double>& frameVblankMs,
                                         double refreshMs,
                                         const std::vector<AvSyncTraceEntry>& allTrace) {
    RecordAudioAnalysis out;
    out.sampleRate = cap.sampleRate > 0 ? cap.sampleRate : 48000;
    out.backend = backend;
    out.totalPlayoutLatencyMs = totalPlayoutLatencyMs;
    out.deviceLatencyMs = cap.deviceLatencySeconds * 1000.0;
    out.limiterLookaheadMs = limiterLookaheadMs;
    out.perFrame.resize(frameVblankMs.size());

    if (frameVblankMs.empty()) return out;
    out.startMs = frameVblankMs.front();
    const double effRefresh = refreshMs > 0.5 ? refreshMs : (1000.0 / 60.0);
    const double endMs = frameVblankMs.back() + effRefresh;

    for (const AvSyncTraceEntry& tr : allTrace) {
        const double refMs = tr.actualDisplayMs > 0.0 ? tr.actualDisplayMs : tr.predictedDisplayMs;
        if (refMs >= out.startMs - effRefresh * 2.0 && refMs <= endMs + effRefresh * 2.0) {
            out.syncTrace.push_back(tr);
        }
    }

    const size_t capFrames = cap.numFrames();
    if (capFrames == 0) return out;

    const double sr = static_cast<double>(out.sampleRate);
    const double totalDurMs = std::max(effRefresh, endMs - out.startMs);
    const size_t alignedFrames = static_cast<size_t>(std::ceil(totalDurMs * 1e-3 * sr));
    if (alignedFrames == 0 || alignedFrames > static_cast<size_t>(sr * 120.0)) return out;

    out.present = true;
    out.alignedStereo.assign(alignedFrames * 2, 0.0f);

    const int64_t capStart = static_cast<int64_t>(cap.startSample);
    const int64_t capEnd = capStart + static_cast<int64_t>(capFrames);

    // Copies captured samples [from, to) to where `from` is heard, `at` frames
    // into the aligned track.
    auto place = [&](int64_t from, int64_t to, int64_t at) {
        for (int64_t s = std::max(from, capStart); s < std::min(to, capEnd); ++s) {
            const int64_t i = at + (s - from);
            if (i < 0 || i >= static_cast<int64_t>(alignedFrames)) continue;
            const size_t src = static_cast<size_t>(s - capStart) * 2;
            const size_t dst = static_cast<size_t>(i) * 2;
            out.alignedStereo[dst] = cap.stereo[src];
            out.alignedStereo[dst + 1] = cap.stereo[src + 1];
        }
    };
    if (cap.clock.realtime && !steppedHeadless) {
        // A span per stretch the device played without losing time.
        for (size_t k = 0; k < cap.spans.size(); ++k) {
            const uint64_t from = cap.spans[k].startSample;
            const int64_t to = k + 1 < cap.spans.size()
                ? static_cast<int64_t>(cap.spans[k + 1].startSample) : capEnd;
            const double earMs = cap.sampleToEarMs(static_cast<double>(from));
            place(static_cast<int64_t>(from), to,
                  static_cast<int64_t>(std::llround((earMs - out.startMs) * 1e-3 * sr)));
        }
    } else {
        const double audioSecAtStart = steppedEpochAudioSec + (out.startMs - steppedEpochWallMs) * 1e-3;
        const int64_t base = static_cast<int64_t>(
            std::llround((audioSecAtStart - cap.deviceLatencySeconds) * sr));
        place(capStart, capEnd, capStart - base);
    }

    // Per-frame RMS, peak, DC bias, clipping & limiter-ceiling detection.
    for (size_t fi = 0; fi < frameVblankMs.size(); ++fi) {
        const double f0 = frameVblankMs[fi];
        const double f1 = (fi + 1 < frameVblankMs.size()) ? frameVblankMs[fi + 1] : (f0 + effRefresh);
        const size_t i0 = static_cast<size_t>(std::clamp(
            std::floor((f0 - out.startMs) * 1e-3 * sr), 0.0, static_cast<double>(alignedFrames)));
        const size_t i1 = static_cast<size_t>(std::clamp(
            std::ceil((f1 - out.startMs) * 1e-3 * sr), static_cast<double>(i0), static_cast<double>(alignedFrames)));
        double sumSq = 0.0, sumDc = 0.0;
        float peak = 0.0f;
        int ceilHits = 0;
        for (size_t k = i0; k < i1; ++k) {
            const float l = out.alignedStereo[k * 2];
            const float r = out.alignedStereo[k * 2 + 1];
            const float a = std::max(std::fabs(clampSample(l)), std::fabs(clampSample(r)));
            sumSq += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
            sumDc += 0.5 * (static_cast<double>(l) + static_cast<double>(r));
            if (a > peak) peak = a;
            if (a >= 0.495f) ++ceilHits;
        }
        const size_t cnt = i1 > i0 ? (i1 - i0) : 0;
        auto& fa = out.perFrame[fi];
        fa.rms = cnt > 0 ? static_cast<float>(std::sqrt(sumSq / static_cast<double>(cnt))) : 0.0f;
        fa.peak = peak;
        fa.dc = cnt > 0 ? static_cast<float>(sumDc / static_cast<double>(cnt)) : 0.0f;
        fa.clipped = peak >= 0.999f;
        fa.limiting = (ceilHits >= 3 && limiterDelta.peakReductionDb <= -3.0f);
    }

    detectAudioOnsets(out, frameVblankMs, effRefresh);
    analyzeAudioQuality(out, limiterDelta, frameVblankMs, effRefresh);
    return out;
}

bool writeStereoWav16(const std::string& path, const std::vector<float>& stereo, int sampleRate) {
    if (stereo.empty() || sampleRate <= 0) return false;
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;

    const uint32_t numFrames = static_cast<uint32_t>(stereo.size() / 2);
    const uint16_t channels = 2;
    const uint16_t bitsPerSample = 16;
    const uint16_t blockAlign = static_cast<uint16_t>(channels * (bitsPerSample / 8));
    const uint32_t byteRate = static_cast<uint32_t>(sampleRate) * blockAlign;
    const uint32_t dataBytes = numFrames * blockAlign;

    out.write("RIFF", 4);
    writeLe32(out, 36u + dataBytes);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    writeLe32(out, 16u);
    writeLe16(out, 1u);
    writeLe16(out, channels);
    writeLe32(out, static_cast<uint32_t>(sampleRate));
    writeLe32(out, byteRate);
    writeLe16(out, blockAlign);
    writeLe16(out, bitsPerSample);
    out.write("data", 4);
    writeLe32(out, dataBytes);

    std::vector<int16_t> pcm(numFrames * 2);
    for (size_t i = 0; i < numFrames * 2; ++i) {
        pcm[i] = static_cast<int16_t>(std::lround(clampSample(stereo[i]) * 32767.0f));
    }
    out.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(dataBytes));
    return static_cast<bool>(out);
}

void drawFrameWaveformStrip(gfx::Canvas& canvas,
                            float x,
                            float y,
                            float w,
                            float h,
                            const RecordAudioAnalysis& audio,
                            const RecordFrameAudio* frameAudio,
                            double segStartMs,
                            double segEndMs,
                            render::Lettering& font) {
    if (w < 4.0f || h < 8.0f) return;

    const bool frameDcBad = frameAudio && std::fabs(frameAudio->dc) >= 0.025f;
    const bool frameDistorted = frameAudio && (frameAudio->clipped || frameAudio->limiting ||
                                               frameAudio->glitches > 0 || frameDcBad);

    gfx::Paint bg;
    bg.color = frameDistorted ? gfx::Color::rgba8(36, 14, 18, 255) : gfx::Color::rgba8(14, 16, 22, 255);
    canvas.drawRect(gfx::Rect::xywh(x, y, w, h), bg);

    const float midY = y + h * 0.5f;
    const float halfH = (h - 6.0f) * 0.5f;

    gfx::Paint axis;
    axis.color = gfx::Color::rgba8(45, 52, 66, 255);
    axis.stroke = gfx::Stroke{.width = 1.0f};
    canvas.drawLine({x, midY}, {x + w, midY}, axis);

    // Subtle limiter-ceiling guide lines at ±0.50 (-6 dBFS).
    gfx::Paint ceilGuide;
    ceilGuide.color = gfx::Color::rgba8(255, 80, 70, 55);
    ceilGuide.stroke = gfx::Stroke{.width = 1.0f};
    canvas.drawLine({x, midY - 0.50f * halfH}, {x + w, midY - 0.50f * halfH}, ceilGuide);
    canvas.drawLine({x, midY + 0.50f * halfH}, {x + w, midY + 0.50f * halfH}, ceilGuide);

    const size_t totalFrames = audio.alignedStereo.size() / 2;
    const double sr = static_cast<double>(audio.sampleRate > 0 ? audio.sampleRate : 48000);
    const double durMs = std::max(0.5, segEndMs - segStartMs);
    bool hasOnset = false;

    if (audio.present && totalFrames > 0) {
        const double fStart = (segStartMs - audio.startMs) * 1e-3 * sr;
        const double fEnd = (segEndMs - audio.startMs) * 1e-3 * sr;
        const int cols = std::max(1, static_cast<int>(std::floor(w)));

        gfx::Paint envPaint;
        envPaint.color = gfx::Color::rgba8(80, 210, 255, 70);
        envPaint.stroke = gfx::Stroke{.width = 1.0f};

        gfx::Paint leftPaint;
        leftPaint.color = gfx::Color::rgba8(70, 230, 255, 255);
        leftPaint.stroke = gfx::Stroke{.width = 1.0f};

        gfx::Paint rightPaint;
        rightPaint.color = gfx::Color::rgba8(255, 175, 70, 180);
        rightPaint.stroke = gfx::Stroke{.width = 1.0f};

        gfx::Paint distPaint;
        distPaint.color = gfx::Color::rgba8(255, 65, 55, 255);
        distPaint.stroke = gfx::Stroke{.width = 1.0f};

        for (int col = 0; col < cols; ++col) {
            const double c0 = fStart + (fEnd - fStart) * (static_cast<double>(col) / cols);
            const double c1 = fStart + (fEnd - fStart) * (static_cast<double>(col + 1) / cols);
            const int64_t i0 = std::max<int64_t>(0, static_cast<int64_t>(std::floor(c0)));
            const int64_t i1 = std::min<int64_t>(static_cast<int64_t>(totalFrames),
                                                 std::max<int64_t>(i0 + 1, static_cast<int64_t>(std::ceil(c1))));
            if (i0 >= static_cast<int64_t>(totalFrames) || i1 <= i0) continue;

            float minL = 0.0f, maxL = 0.0f, minR = 0.0f, maxR = 0.0f;
            double sq = 0.0;
            for (int64_t k = i0; k < i1; ++k) {
                const float l = clampSample(audio.alignedStereo[static_cast<size_t>(k) * 2]);
                const float r = clampSample(audio.alignedStereo[static_cast<size_t>(k) * 2 + 1]);
                if (l < minL) minL = l;
                if (l > maxL) maxL = l;
                if (r < minR) minR = r;
                if (r > maxR) maxR = r;
                sq += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
            }
            const float colPeak = std::max(std::max(std::fabs(minL), std::fabs(maxL)),
                                           std::max(std::fabs(minR), std::fabs(maxR)));
            const bool colHot = colPeak >= 0.495f || frameDcBad;
            const float rms = static_cast<float>(std::sqrt(sq / static_cast<double>(i1 - i0)));
            const float px = x + static_cast<float>(col) + 0.5f;
            if (rms > 1e-4f) {
                const float eh = std::min(halfH, rms * halfH * 1.4f);
                canvas.drawLine({px, midY - eh}, {px, midY + eh}, envPaint);
            }
            const float yL0 = midY - maxL * halfH;
            const float yL1 = midY - minL * halfH;
            if (std::fabs(yL1 - yL0) > 0.3f) canvas.drawLine({px, yL0}, {px, yL1}, colHot ? distPaint : leftPaint);
            const float yR0 = midY - maxR * halfH;
            const float yR1 = midY - minR * halfH;
            if (std::fabs(yR1 - yR0) > 0.3f) canvas.drawLine({px, yR0}, {px, yR1}, colHot ? distPaint : rightPaint);
        }

        // Yellow glitch ticks for tail discontinuities inside this frame.
        for (double gtMs : audio.quality.glitchRelMs) {
            const double gEar = audio.startMs + gtMs;
            if (gEar < segStartMs || gEar >= segEndMs) continue;
            const float frac = static_cast<float>((gEar - segStartMs) / durMs);
            const float gx = x + std::clamp(frac, 0.0f, 1.0f) * w;
            gfx::Paint gp;
            gp.color = gfx::Color::rgba8(255, 220, 40, 255);
            gp.stroke = gfx::Stroke{.width = 2.0f};
            canvas.drawLine({gx, y + 1.0f}, {gx, y + h - 1.0f}, gp);
        }

        // Magenta vertical onset cursors + timestamp badge.
        for (const RecordAudioOnset& on : audio.onsets) {
            if (on.earMs < segStartMs || on.earMs >= segEndMs) continue;
            hasOnset = true;
            const float frac = static_cast<float>((on.earMs - segStartMs) / durMs);
            const float ox = x + std::clamp(frac, 0.0f, 1.0f) * w;
            gfx::Paint marker;
            marker.color = gfx::Color::rgba8(255, 70, 210, 255);
            marker.stroke = gfx::Stroke{.width = 2.0f};
            canvas.drawLine({ox, y + 1.0f}, {ox, y + h - 1.0f}, marker);

            char badge[48];
            std::snprintf(badge, sizeof(badge), "^+%.1fms", on.tMs);
            gfx::Paint txt;
            txt.color = gfx::Color::rgba8(255, 130, 235, 255);
            const float tx = (ox + 68.0f < x + w) ? (ox + 3.0f) : std::max(x + 2.0f, ox - 68.0f);
            font.draw(canvas, badge, tx, y + 12.0f, txt.color);
        }
    }

    if (frameDistorted) {
        const char* tag = frameAudio->clipped ? "CLIP" : (frameDcBad ? "DC!" :
                          (frameAudio->glitches > 0 ? "GLITCH" : "LIM!"));
        gfx::Paint dt;
        dt.color = gfx::Color::rgba8(255, 90, 75, 255);
        font.draw(canvas, tag, x + w - 46.0f, y + h - 4.0f, dt.color);
    }

    gfx::Paint border;
    border.stroke = gfx::Stroke{};
    border.stroke->width = (hasOnset || frameDistorted) ? 2.0f : 1.0f;
    border.color = frameDistorted ? gfx::Color::rgba8(255, 65, 55, 255)
                                   : (hasOnset ? gfx::Color::rgba8(255, 70, 210, 255) : gfx::Color::rgba8(42, 48, 60, 255));
    canvas.drawRect(gfx::Rect::xywh(x + 0.5f, y + 0.5f, w - 1.0f, h - 1.0f), border);
}

void appendAudioJson(util::JsonOut& j, const RecordAudioAnalysis& audio) {
    j.key("audio").beginObject();
    j.key("present").boolean(audio.present);
    j.key("sampleRate").integer(audio.sampleRate);
    j.key("backend").string(audio.backend);
    j.key("totalPlayoutLatencyMs").number(audio.totalPlayoutLatencyMs, 3);
    j.key("deviceLatencyMs").number(audio.deviceLatencyMs, 3);
    j.key("limiterLookaheadMs").number(audio.limiterLookaheadMs, 3);
    if (audio.present) j.key("wav").string("audio.wav");

    const auto& q = audio.quality;
    j.key("quality").beginObject();
    j.key("clean").boolean(q.clean);
    j.key("peak").number(q.peak, 5);
    j.key("peakDb").number(q.peakDb, 2);
    j.key("rmsDb").number(q.rmsDb, 2);
    j.key("crestDb").number(q.crestDb, 2);
    j.key("dcOffset").number(q.dcOffset, 5);
    j.key("maxWindowDc").number(q.maxWindowDc, 5);
    j.key("clippedFrames").integer(q.clippedFrames);
    j.key("nanOrInfFrames").integer(q.nanOrInfFrames);
    j.key("limiterPeakReductionDb").number(q.limiterPeakReductionDb, 2);
    j.key("limiterActiveRatio").number(q.limiterActiveRatio, 4);
    j.key("maxSampleStep").number(q.maxSampleStep, 5);
    j.key("slewGlitches").integer(q.slewGlitches);
    j.key("warnings").beginArray();
    for (const std::string& w : q.warnings) j.string(w);
    j.endArray();
    j.endObject();

    j.key("onsets").beginArray();
    for (const RecordAudioOnset& on : audio.onsets) {
        j.beginObject();
        j.key("earMs").number(on.earMs, 3);
        j.key("tMs").number(on.tMs, 2);
        j.key("frame").integer(on.frameIndex);
        j.key("frameOffsetMs").number(on.frameOffsetMs, 2);
        j.key("peak").number(on.peak, 4);
        j.key("peakDb").number(on.peakDb, 2);
        j.endObject();
    }
    j.endArray();
    j.endObject();

    j.key("avSyncTrace").beginArray();
    for (const AvSyncTraceEntry& tr : audio.syncTrace) {
        j.beginObject();
        j.key("eventId").integer(static_cast<int64_t>(tr.eventId));
        j.key("clockId").integer(static_cast<int64_t>(tr.clockId));
        j.key("targetFrame").integer(static_cast<int64_t>(tr.targetFrame));
        j.key("simTimeSec").number(tr.simTimeSec, 4);
        j.key("distanceMetres").number(tr.distanceM, 3);
        j.key("propagationDelayMs").number(tr.propagationDelayMs, 2);
        j.key("predictedDisplayMs").number(tr.predictedDisplayMs, 3);
        j.key("actualDisplayMs").number(tr.actualDisplayMs, 3);
        j.key("earOffsetMs").number(tr.earOffsetMs, 2);
        j.key("lateMs").number(tr.lateMs, 2);
        j.key("hardwareFloorMs").number(tr.hardwareFloorMs, 2);
        j.key("pipelineLateMs").number(tr.pipelineLateMs, 2);
        j.endObject();
    }
    j.endArray();
}

std::string formatAudioSummary(const RecordAudioAnalysis& audio) {
    char buf[512];
    std::string out = "\naudio & av-sync:\n";
    if (!audio.present) {
        out += "  (no audio captured)\n";
        return out;
    }
    std::snprintf(buf, sizeof(buf),
                  "  backend: %s, %d Hz stereo; playout latency: %.2f ms (device %.2f ms + limiter %.2f ms)\n"
                  "  detected ear-arrival onsets: %zu; timeline trace entries: %zu\n",
                  audio.backend.empty() ? "unknown" : audio.backend.c_str(), audio.sampleRate,
                  audio.totalPlayoutLatencyMs, audio.deviceLatencyMs, audio.limiterLookaheadMs,
                  audio.onsets.size(), audio.syncTrace.size());
    out += buf;
    const size_t show = std::min<size_t>(audio.onsets.size(), 12);
    for (size_t i = 0; i < show; ++i) {
        const RecordAudioOnset& on = audio.onsets[i];
        std::snprintf(buf, sizeof(buf),
                      "  onset #%zu: +%.2f ms (frame #%d +%.2f ms, peak %.1f dBFS)\n",
                      i, on.tMs, on.frameIndex, on.frameOffsetMs, on.peakDb);
        out += buf;
    }
    const auto& q = audio.quality;
    std::snprintf(buf, sizeof(buf),
                  "signal quality & distortion:\n"
                  "  clean: %s | peak: %.1f dBFS | rms: %.1f dBFS | max50msDC: %.4f\n"
                  "  limiter: peak %.2f dB (active %.1f%%) | clipped: %d | tailGlitches: %d | maxStep: %.4f\n",
                  q.clean ? "YES" : "NO", q.peakDb, q.rmsDb, q.maxWindowDc,
                  q.limiterPeakReductionDb, q.limiterActiveRatio * 100.0,
                  q.clippedFrames, q.slewGlitches, q.maxSampleStep);
    out += buf;
    for (const std::string& w : q.warnings) {
        out += "  WARNING: " + w + "\n";
    }
    return out;
}

} // namespace bro::engine
