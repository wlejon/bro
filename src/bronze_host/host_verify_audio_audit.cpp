#include "bronze_host/host_verify.h"

#include <broaudio/ear/ear.h>
#include <broaudio/ear/hearing.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

thread_local std::vector<std::vector<CapturedRuntimeFault>*> t_faultScopes;

}  // namespace

VerifierErrorCaptureScope::VerifierErrorCaptureScope() {
    t_faultScopes.push_back(new std::vector<CapturedRuntimeFault>());
}

VerifierErrorCaptureScope::~VerifierErrorCaptureScope() {
    if (!t_faultScopes.empty()) {
        delete t_faultScopes.back();
        t_faultScopes.pop_back();
    }
}

std::vector<CapturedRuntimeFault> VerifierErrorCaptureScope::drain() {
    std::vector<CapturedRuntimeFault> out;
    if (!t_faultScopes.empty() && t_faultScopes.back()) {
        out.swap(*t_faultScopes.back());
    }
    return out;
}

bool verifierInterceptsRuntimeFaults() {
    return !t_faultScopes.empty();
}

void recordVerifierRuntimeFault(std::string kind,
                                std::string origin,
                                std::string compartment,
                                std::string message) {
    if (t_faultScopes.empty() || !t_faultScopes.back()) return;
    t_faultScopes.back()->push_back(CapturedRuntimeFault{
        std::move(kind), std::move(origin), std::move(compartment), std::move(message)});
}

void auditVerifyAudioSignal(const float* samples,
                            size_t totalFrames,
                            int channels,
                            int sampleRate,
                            const broaudio::LimiterStats* limiterDelta,
                            const VerifyConfig& cfg,
                            int stepIndex,
                            VerifyStateSummary& summary,
                            std::vector<VerifyIssue>& issues,
                            broaudio::ear::Clip& outMonoClip,
                            bool& outHasClip) {
    if (!samples || totalFrames == 0 || channels <= 0 || sampleRate <= 0) {
        if (cfg.expectAudio) {
            VerifyIssue iss;
            iss.category = "ear";
            iss.kind = "audio-silent";
            iss.severity = "error";
            iss.id = "ear:audio-silent:master";
            iss.selector = "audio:master";
            iss.stepIndex = stepIndex;
            iss.message = "Expected audible signal but captured audio buffer was empty/silent";
            iss.hasAudio = true;
            issues.push_back(std::move(iss));
        }
        return;
    }

    summary.audioPresent = true;
    int nanOrInf = 0;
    int clippedFrames = 0;
    float peak = 0.0f;
    double sumSq = 0.0;
    double sumDc = 0.0;
    const size_t totalSamples = totalFrames * static_cast<size_t>(channels);
    const size_t winFrames = std::max<size_t>(1, static_cast<size_t>(sampleRate / 20));  // 50 ms
    double maxWindowDc = 0.0;
    double curWinSum = 0.0;
    size_t curWinFrames = 0;
    int slewGlitches = 0;

    float prev0 = 0.0f;
    float prev1 = 0.0f;
    float env = 0.0f;
    for (size_t f = 0; f < totalFrames; ++f) {
        float frameMono = 0.0f;
        bool frameClip = false;
        for (int c = 0; c < channels; ++c) {
            const float s = samples[f * static_cast<size_t>(channels) + static_cast<size_t>(c)];
            if (!std::isfinite(s)) {
                ++nanOrInf;
                continue;
            }
            const float a = std::fabs(s);
            if (a > peak) peak = a;
            if (a >= 0.998f) frameClip = true;
            sumSq += static_cast<double>(s) * static_cast<double>(s);
            frameMono += s;
        }
        frameMono /= static_cast<float>(channels);
        if (frameClip) ++clippedFrames;
        sumDc += frameMono;
        curWinSum += frameMono;
        ++curWinFrames;
        if (curWinFrames >= winFrames) {
            maxWindowDc = std::max(maxWindowDc, std::fabs(curWinSum / static_cast<double>(curWinFrames)));
            curWinSum = 0.0;
            curWinFrames = 0;
        }
        if (f >= 2) {
            const float d2 = std::fabs(frameMono - 2.0f * prev1 + prev0);
            if (env > 0.01f && d2 > 0.75f && std::fabs(frameMono - prev1) > 0.45f) {
                ++slewGlitches;
            }
        }
        env = env * 0.995f + std::fabs(frameMono) * 0.005f;
        prev0 = prev1;
        prev1 = frameMono;
    }
    if (curWinFrames >= std::max<size_t>(16, winFrames / 4)) {
        maxWindowDc = std::max(maxWindowDc, std::fabs(curWinSum / static_cast<double>(curWinFrames)));
    }

    const double rms = std::sqrt(sumSq / std::max<size_t>(1, totalSamples));
    const double peakDb = peak > 1e-6f ? 20.0 * std::log10(static_cast<double>(peak)) : -120.0;
    const double rmsDb = rms > 1e-6 ? 20.0 * std::log10(rms) : -120.0;
    const double dcOffset = sumDc / static_cast<double>(totalFrames);
    const double limRedDb = limiterDelta ? static_cast<double>(limiterDelta->peakReductionDb) : 0.0;

    summary.audioPeakDb = peakDb;

    auto makeAudioIssue = [&](const std::string& kind, const std::string& sev, const std::string& msg) {
        VerifyIssue iss;
        iss.category = "ear";
        iss.kind = kind;
        iss.severity = sev;
        iss.id = "ear:" + kind + ":master";
        iss.selector = "audio:master";
        iss.stepIndex = stepIndex;
        iss.message = msg;
        iss.hasAudio = true;
        iss.audioPeakDb = peakDb;
        iss.audioDcOffset = dcOffset;
        iss.audioLimiterReductionDb = limRedDb;
        iss.audioClippedFrames = clippedFrames;
        return iss;
    };

    if (nanOrInf > 0) {
        issues.push_back(makeAudioIssue("audio-nan", "error",
            "Audio output contains " + std::to_string(nanOrInf) + " NaN/Inf samples"));
    }

    const bool hardClip = (clippedFrames > 0) || (peakDb > cfg.maxPeakDb && peak >= 0.995f);
    const bool limiterOverload = (limiterDelta != nullptr) && (limRedDb < cfg.maxLimiterReductionDb);
    if (hardClip || limiterOverload) {
        char buf[220];
        std::snprintf(buf, sizeof(buf),
                      "Audio clipping/overload detected (peak %.2f dBFS, %d clipped frames, limiter %.2f dB)",
                      peakDb, clippedFrames, limRedDb);
        issues.push_back(makeAudioIssue("audio-clip", "error", buf));
    }

    if (std::fabs(dcOffset) > cfg.maxDcOffset || maxWindowDc > std::max(0.05, cfg.maxDcOffset * 2.0)) {
        const bool severe = (std::fabs(dcOffset) > cfg.maxDcOffset * 2.0) || (maxWindowDc > 0.12);
        char buf[200];
        std::snprintf(buf, sizeof(buf),
                      "Audio DC offset detected (mean %.4f, worst 50ms window %.4f, limit %.4f)",
                      dcOffset, maxWindowDc, cfg.maxDcOffset);
        issues.push_back(makeAudioIssue("audio-dc-offset", severe ? "error" : "warning", buf));
    }

    if (slewGlitches > 3 && clippedFrames == 0) {
        issues.push_back(makeAudioIssue("audio-glitch", "warning",
            "Detected " + std::to_string(slewGlitches) + " audio waveform discontinuity glitches"));
    }

    if (peak <= 1e-4f) {
        if (cfg.expectAudio) {
            issues.push_back(makeAudioIssue("audio-silent", "error",
                "Expected audible signal but RMS was " + std::to_string(rmsDb) + " dBFS"));
        }
        return;
    }

    outMonoClip = broaudio::ear::monoClip(samples, totalFrames, channels, sampleRate);
    outHasClip = !outMonoClip.samples.empty();
    if (!outHasClip) return;

    const broaudio::ear::Measurement meas = broaudio::ear::measure(outMonoClip);
    const double lufsVal = std::isfinite(meas.loudness) ? meas.loudness
                           : (std::isfinite(meas.lufsShort) ? meas.lufsShort : meas.rmsDb);
    summary.audioLufs = lufsVal;

    broaudio::ear::LoudnessOptions lopts;
    lopts.events = false;
    const broaudio::ear::LoudnessReport loud = broaudio::ear::loudness(outMonoClip, lopts);
    const double sones = std::isfinite(loud.nMax) ? loud.nMax : (std::isfinite(loud.n) ? loud.n : 0.0);
    const double sharp = std::isfinite(loud.sharpness) ? loud.sharpness : 0.0;
    summary.audioSones = sones;

    for (auto& iss : issues) {
        if (iss.category == "ear") {
            iss.audioLufs = lufsVal;
            iss.audioSones = sones;
            iss.audioSharpnessAcum = sharp;
        }
    }

    if (lufsVal > cfg.maxLufs || sones > cfg.maxSones) {
        char buf[220];
        std::snprintf(buf, sizeof(buf),
                      "Excessive audio loudness: %.2f LUFS / %.2f sone (limits %.1f LUFS / %.1f sone)",
                      lufsVal, sones, cfg.maxLufs, cfg.maxSones);
        auto iss = makeAudioIssue("audio-loudness", "error", buf);
        iss.audioLufs = lufsVal;
        iss.audioSones = sones;
        iss.audioSharpnessAcum = sharp;
        issues.push_back(std::move(iss));
    }

    if (cfg.maxSharpnessAcum > 0.0 && sharp > cfg.maxSharpnessAcum) {
        char buf[180];
        std::snprintf(buf, sizeof(buf),
                      "Harsh audio sharpness: %.2f acum (limit %.2f acum)", sharp, cfg.maxSharpnessAcum);
        auto iss = makeAudioIssue("audio-sharpness", "warning", buf);
        iss.audioLufs = lufsVal;
        iss.audioSones = sones;
        iss.audioSharpnessAcum = sharp;
        issues.push_back(std::move(iss));
    }

    if (cfg.maxRingScore > 0.0 && meas.ringing.ringScore > cfg.maxRingScore) {
        char buf[180];
        std::snprintf(buf, sizeof(buf),
                      "Synthetic ringing signature: ringScore %.2f (limit %.2f)",
                      meas.ringing.ringScore, cfg.maxRingScore);
        auto iss = makeAudioIssue("audio-synthetic-ring", "warning", buf);
        iss.audioLufs = lufsVal;
        iss.audioSones = sones;
        issues.push_back(std::move(iss));
    }
}

}  // namespace bro::bronze_host
