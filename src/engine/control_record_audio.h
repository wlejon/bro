#pragma once

// Audio capture alignment, WAV export, onset detection, distortion/integrity
// telemetry, and per-frame oscilloscope strip rendering for agent-control AV
// recordings (`bro-ctl record` and headless `runFrames(..., { recordDir })`).

#include "broaudio/engine_types.h"
#include "engine/audio_timeline.h"

#include <string>
#include <vector>

namespace bro::gfx { class Canvas; }
namespace bro::render { class Lettering; }

namespace bro::util { class JsonOut; }

namespace bro::engine {

struct RecordAudioOnset {
    double earMs = 0.0;         // monotonic steady_clock ms when onset reaches listener's ear
    double tMs = 0.0;           // earMs - startMs (offset from frames[0].vblankMs)
    int frameIndex = -1;        // presented frame index whose on-screen window contains earMs
    double frameOffsetMs = 0.0; // earMs - frames[frameIndex].vblankMs
    float peak = 0.0f;          // local linear peak amplitude [0..1+]
    float peakDb = -120.0f;     // 20 * log10(peak)
};

struct RecordAudioQuality {
    float peak = 0.0f;
    float peakDb = -120.0f;
    float rmsDb = -120.0f;
    float crestDb = 0.0f;
    float dcOffset = 0.0f;
    float maxWindowDc = 0.0f;            // worst 50 ms window |mean| (flags DC blowups)
    int clippedFrames = 0;               // |sample| >= 0.999
    int nanOrInfFrames = 0;
    float limiterPeakReductionDb = 0.0f; // deepest master-limiter reduction in window (<= 0 dB)
    double limiterActiveRatio = 0.0;     // fraction of frames with master limiter active
    float maxSampleStep = 0.0f;          // max |y[n] - y[n-1]|
    int slewGlitches = 0;                // non-onset tail curvature discontinuities
    std::vector<double> glitchRelMs;     // tMs of detected slew glitches
    bool clean = true;
    std::vector<std::string> warnings;
};

struct RecordFrameAudio {
    float rms = 0.0f;
    float peak = 0.0f;
    float dc = 0.0f;
    int glitches = 0;
    bool clipped = false;
    bool limiting = false;
    std::vector<double> onsetRelMs; // tMs of each detected onset falling in this frame's window
};

struct RecordAudioAnalysis {
    bool present = false;
    int sampleRate = 48000;
    std::string backend;
    double totalPlayoutLatencyMs = 0.0;
    double deviceLatencyMs = 0.0;
    double limiterLookaheadMs = 0.0;
    double startMs = 0.0;             // frames[0].vblankMs
    std::vector<float> alignedStereo; // interleaved L,R where frame 0 reaches ear at startMs
    std::vector<RecordFrameAudio> perFrame;
    std::vector<RecordAudioOnset> onsets;
    RecordAudioQuality quality;
    std::vector<AvSyncTraceEntry> syncTrace;
};

// Aligns a post-limiter MonitorCapture to the recorded frames' vblank timeline,
// computes per-frame RMS/peak/DC/glitches, detects ear-arrival transient onsets
// and signal distortion, and filters AudioTimeline trace entries for the window.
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
                                         const std::vector<AvSyncTraceEntry>& allTrace);

// Writes interleaved stereo float PCM [-1, 1] as standard 16-bit PCM WAV.
bool writeStereoWav16(const std::string& path, const std::vector<float>& stereo, int sampleRate);

// Draws a synchronized ear-arrival stereo oscilloscope strip (L cyan, R amber,
// RMS envelope, magenta onset markers, and red/yellow distortion indicators)
// for [segStartMs, segEndMs).
void drawFrameWaveformStrip(gfx::Canvas& canvas,
                            float x,
                            float y,
                            float w,
                            float h,
                            const RecordAudioAnalysis& audio,
                            const RecordFrameAudio* frameAudio,
                            double segStartMs,
                            double segEndMs,
                            render::Lettering& font);

// Emits top-level `"audio"` (including `"quality"`) and `"avSyncTrace"` fields.
void appendAudioJson(util::JsonOut& j, const RecordAudioAnalysis& audio);

// Formats a concise human/agent-readable AV-sync & signal-quality digest.
std::string formatAudioSummary(const RecordAudioAnalysis& audio);

} // namespace bro::engine
