#pragma once

// AudioTimeline: links simulation draw clocks, display presentation timing
// (FrameTrace vblanks), and broaudio's hardware playout clock so every
// physical sound reaches the listener's ear when its simulation moment is
// displayed on screen, plus the physical distance / c propagation delay.
//
// Start rule (NO double-counting of distance / c):
//   The voice's PropagationDelayBuffer delays the source signal by
//   d = min(distance / c, maxDelay) and provides continuous Doppler.
//   Therefore the source excitation is scheduled at emission time:
//     t_emit_ideal = audioNow + (displayTimeMs(simTime) - wallNowMs) * 1e-3
//                    - totalPlayoutLatencySec
//   When t_emit_ideal < audioNow, it plays immediately (never dropped) and
//   lateness is split into:
//     hardwareFloorMs = max(0, totalPlayoutLatencyMs - displayLeadMs)
//     lateMs          = max(0, (audioNow - t_emit_ideal) * 1000)
//     pipelineLateMs  = max(0, lateMs - hardwareFloorMs)

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace broaudio {
class Engine;
}

namespace bro::engine {

class FrameTrace;

struct DrawClockInfo {
    uint32_t id = 0;
    std::string name;
    double simTimeSec = 0.0;        // sim time currently drawn on screen
    double simLeadSec = 0.0;        // configured visual lead behind newest GPU step
    double lastUpdatedWallMs = 0.0; // steady_clock ms of last setDrawClockTime
    uint64_t lastFrame = 0;
};

struct AvSyncTraceEntry {
    uint64_t eventId = 0;
    uint32_t clockId = 0;
    uint64_t targetFrame = 0;
    double simTimeSec = 0.0;
    double predictedDisplayMs = 0.0;
    double actualDisplayMs = 0.0;  // 0 until FrameTrace reports presentation
    double distanceM = 0.0;
    double propagationDelayMs = 0.0;
    uint64_t idealEmitSample = 0;
    uint64_t actualEmitSample = 0;
    double earOffsetMs = 0.0;      // predicted (actual_ear - ideal_ear), ms
    double hardwareFloorMs = 0.0;
    double lateMs = 0.0;
    double pipelineLateMs = 0.0;
};

struct ScheduledExcitationTime {
    uint64_t emitSample = 0;
    uint64_t idealEmitSample = 0;
    uint64_t traceEventId = 0;
    double predictedDisplayMs = 0.0;
    double lateMs = 0.0;
    double hardwareFloorMs = 0.0;
    double pipelineLateMs = 0.0;
};

struct LatencyHistogram {
    // Buckets: [0ms (on time), (0..2], (2..5], (5..10], (10..20], (20..50], >50ms]
    static constexpr size_t kBuckets = 7;
    std::array<uint64_t, kBuckets> counts{};
    uint64_t total = 0;
    double maxMs = 0.0;
    double sumMs = 0.0;

    void record(double ms);
    void reset();
    double meanMs() const { return total > 0 ? sumMs / static_cast<double>(total) : 0.0; }
};

struct TimelineStats {
    uint64_t totalScheduled = 0;
    uint64_t lateEvents = 0;
    uint64_t pipelineLateEvents = 0;
    double lastDisplayLeadMs = 0.0;
    double lastTotalAudioLatencyMs = 0.0;
    double injectedGpuLatencyMs = 0.0;
    LatencyHistogram lateHist;
    LatencyHistogram pipelineLateHist;
};

class AudioTimeline {
public:
    static constexpr uint32_t kEngineClockId = 0;
    static constexpr size_t kTraceCapacity = 1024;

    AudioTimeline();

    // Register a named simulation draw clock (returns clockId >= 1).
    uint32_t registerDrawClock(const std::string& name, double simLeadSec = 0.0);
    void unregisterDrawClock(uint32_t clockId);
    void setDrawClockTime(uint32_t clockId, double simTimeSec, double wallNowMs, uint64_t frameNumber);
    void setDrawClockLead(uint32_t clockId, double simLeadSec);
    const DrawClockInfo* findClock(uint32_t clockId) const;
    std::vector<DrawClockInfo> clocks() const;

    // Called once per engine frame with the predicted scanout time (ms, steady_clock)
    // and whether we are in stepped offline headless mode.
    void beginFrame(uint64_t frameNumber, double wallNowMs, double predictedDisplayMs,
                    double engineSimTimeSec, bool steppedHeadless, double refreshMs);

    // Reconcile pending trace entries when FrameTrace receives a presentation timestamp.
    void notePresentation(uint64_t frameNumber, double actualDisplayMs);

    // Compute sample-accurate emission time for an excitation at `simTimeSec` on `clockId`.
    ScheduledExcitationTime scheduleForSimTime(broaudio::Engine* audio,
                                               uint32_t clockId,
                                               double simTimeSec,
                                               double distanceMetres,
                                               double speedOfSound = 343.0);

    // Test hook: simulated GPU readback stall injected in headless runs (ms).
    void setInjectedGpuLatencyMs(double ms) { injectedGpuLatencyMs_ = ms > 0.0 ? ms : 0.0; }
    double injectedGpuLatencyMs() const { return injectedGpuLatencyMs_; }

    std::vector<AvSyncTraceEntry> recentTrace(size_t maxEntries = 256) const;
    void clearTrace();
    TimelineStats stats() const;

private:
    double predictDisplayMs(const DrawClockInfo& clk, double simTimeSec) const;

    std::unordered_map<uint32_t, DrawClockInfo> clocks_;
    uint32_t nextClockId_ = 1;

    uint64_t currentFrame_ = 0;
    double frameWallMs_ = 0.0;
    double frameDisplayMs_ = 0.0;
    double refreshMs_ = 1000.0 / 60.0;
    bool steppedHeadless_ = false;
    double injectedGpuLatencyMs_ = 0.0;

    std::vector<AvSyncTraceEntry> trace_;
    size_t traceHead_ = 0;
    uint64_t nextEventId_ = 1;
    TimelineStats stats_{};
};

} // namespace bro::engine
