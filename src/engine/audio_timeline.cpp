#include "engine/audio_timeline.h"

#include "util/time.h"
#include <broaudio/engine.h>

#include <algorithm>
#include <cmath>

namespace bro::engine {

void LatencyHistogram::record(double ms) {
    const double v = ms > 0.0 ? ms : 0.0;
    ++total;
    sumMs += v;
    if (v > maxMs) maxMs = v;
    size_t b = 0;
    if (v <= 0.0005) b = 0;
    else if (v <= 2.0) b = 1;
    else if (v <= 5.0) b = 2;
    else if (v <= 10.0) b = 3;
    else if (v <= 20.0) b = 4;
    else if (v <= 50.0) b = 5;
    else b = 6;
    ++counts[b];
}

void LatencyHistogram::reset() {
    counts.fill(0);
    total = 0;
    maxMs = 0.0;
    sumMs = 0.0;
}

AudioTimeline::AudioTimeline() {
    DrawClockInfo eng;
    eng.id = kEngineClockId;
    eng.name = "engine";
    clocks_[kEngineClockId] = std::move(eng);
}

uint32_t AudioTimeline::registerDrawClock(const std::string& name, double simLeadSec) {
    const uint32_t id = nextClockId_++;
    DrawClockInfo info;
    info.id = id;
    info.name = name.empty() ? ("clock-" + std::to_string(id)) : name;
    info.simLeadSec = std::max(0.0, simLeadSec);
    info.lastUpdatedWallMs = frameWallMs_;
    info.lastFrame = currentFrame_;
    clocks_[id] = std::move(info);
    return id;
}

void AudioTimeline::unregisterDrawClock(uint32_t clockId) {
    if (clockId == kEngineClockId) return;
    clocks_.erase(clockId);
}

void AudioTimeline::setDrawClockTime(uint32_t clockId, double simTimeSec, double wallNowMs, uint64_t frameNumber) {
    auto it = clocks_.find(clockId);
    if (it == clocks_.end()) return;
    it->second.simTimeSec = simTimeSec;
    it->second.lastUpdatedWallMs = wallNowMs;
    it->second.lastFrame = frameNumber;
}

void AudioTimeline::setDrawClockLead(uint32_t clockId, double simLeadSec) {
    auto it = clocks_.find(clockId);
    if (it == clocks_.end()) return;
    it->second.simLeadSec = std::max(0.0, simLeadSec);
}

const DrawClockInfo* AudioTimeline::findClock(uint32_t clockId) const {
    auto it = clocks_.find(clockId);
    return it != clocks_.end() ? &it->second : nullptr;
}

std::vector<DrawClockInfo> AudioTimeline::clocks() const {
    std::vector<DrawClockInfo> out;
    out.reserve(clocks_.size());
    for (const auto& [id, c] : clocks_) out.push_back(c);
    std::sort(out.begin(), out.end(), [](const DrawClockInfo& a, const DrawClockInfo& b) { return a.id < b.id; });
    return out;
}

void AudioTimeline::beginFrame(uint64_t frameNumber, double wallNowMs, double predictedDisplayMs,
                               double engineSimTimeSec, bool steppedHeadless, double refreshMs) {
    currentFrame_ = frameNumber;
    frameWallMs_ = wallNowMs;
    frameDisplayMs_ = predictedDisplayMs >= wallNowMs ? predictedDisplayMs : wallNowMs;
    steppedHeadless_ = steppedHeadless;
    if (refreshMs > 0.5 && refreshMs < 200.0) refreshMs_ = refreshMs;

    auto& eng = clocks_[kEngineClockId];
    eng.simTimeSec = engineSimTimeSec;
    eng.lastUpdatedWallMs = wallNowMs;
    eng.lastFrame = frameNumber;
}

void AudioTimeline::notePresentation(uint64_t frameNumber, double actualDisplayMs) {
    if (trace_.empty() || actualDisplayMs <= 0.0) return;
    const size_t n = std::min(trace_.size(), kTraceCapacity);
    for (size_t i = 0; i < n; ++i) {
        AvSyncTraceEntry& e = trace_[i];
        if (e.targetFrame == frameNumber && e.actualDisplayMs == 0.0) {
            e.actualDisplayMs = actualDisplayMs;
            // Recompute ear offset relative to actual display timestamp.
            e.earOffsetMs += (e.predictedDisplayMs - actualDisplayMs);
        }
    }
}

double AudioTimeline::predictDisplayMs(const DrawClockInfo& clk, double simTimeSec) const {
    // Delta between event's sim timestamp and the sim time drawn on the current frame.
    const double simDeltaMs = (simTimeSec - clk.simTimeSec) * 1000.0;
    return frameDisplayMs_ + simDeltaMs;
}

ScheduledExcitationTime AudioTimeline::scheduleForSimTime(broaudio::Engine* audio,
                                                          uint32_t clockId,
                                                          double simTimeSec,
                                                          double distanceMetres,
                                                          double speedOfSound) {
    ScheduledExcitationTime out{};
    const double c = speedOfSound > 1.0 ? speedOfSound : 343.0;
    const double dist = distanceMetres > 0.0 ? distanceMetres : 0.0;
    const double propDelayMs = (dist / c) * 1000.0;

    const DrawClockInfo* clk = findClock(clockId);
    if (!clk) clk = findClock(kEngineClockId);

    const double nowWallMs = steppedHeadless_ ? frameWallMs_ : util::currentTimeMs();
    // Apply injected GPU latency test hook as if the event arrived late by that duration.
    const double effectiveSimTime = simTimeSec - injectedGpuLatencyMs_ * 1e-3;
    const double predictedDispMs = clk ? predictDisplayMs(*clk, effectiveSimTime) : frameDisplayMs_;

    int sampleRate = 44100;
    double audioNowSec = 0.0;
    double minEmitSec = 0.0;
    double totalAudioLatSec = 0.0;
    if (audio) {
        const broaudio::PlayoutClockSnapshot snap = audio->playoutClockSnapshot();
        sampleRate = snap.sampleRate > 0 ? snap.sampleRate : audio->sampleRate();
        if (snap.realtime && !steppedHeadless_) {
            // Interpolate the audio timeline on the exact same monotonic clock that
            // stamped snap.steadyTimeMs. Crucially, the earliest sample the audio
            // thread has not yet rendered is snap.samplePos (minEmitSec), NOT
            // audioNowSec (snap.samplePos + elapsedSec): clamping to audioNowSec
            // inserted up to a full callback period of dead-air silence on immediate events.
            const double elapsedSec = std::max(0.0, (broaudio::steadyClockMs() - snap.steadyTimeMs) * 1e-3);
            minEmitSec = static_cast<double>(snap.samplePos) / static_cast<double>(sampleRate);
            audioNowSec = minEmitSec + elapsedSec;
            totalAudioLatSec = snap.totalLatencySeconds;
        } else {
            audioNowSec = audio->currentTime();
            minEmitSec = audioNowSec;
            // In stepped offline headless mode, there is no OS device buffer; only internal limiter lookahead + offset.
            totalAudioLatSec = audio->totalPlayoutLatencySeconds();
        }
    }

    const double displayLeadMs = predictedDispMs - nowWallMs;
    const double totalAudioLatMs = totalAudioLatSec * 1000.0;

    // Emission time rule (propagation delay line adds distance / c downstream):
    //   ideal_emit = audio_now + (display_time - wall_now) - total_playout_latency
    const double idealEmitSec = audioNowSec + (displayLeadMs - totalAudioLatMs) * 1e-3;
    const double actualEmitSec = std::max(minEmitSec, idealEmitSec);

    const uint64_t idealSample = idealEmitSec > 0.0
        ? static_cast<uint64_t>(std::llround(idealEmitSec * static_cast<double>(sampleRate)))
        : 0;
    const uint64_t actualSample = actualEmitSec > 0.0
        ? static_cast<uint64_t>(std::llround(actualEmitSec * static_cast<double>(sampleRate)))
        : 0;

    const double lateMs = std::max(0.0, (actualEmitSec - idealEmitSec) * 1000.0);
    // Hardware floor: irreducible excess when OS audio buffer + limiter exceeds the current frame's display lead.
    const double hwFloorLeadMs = std::max(0.0, frameDisplayMs_ - nowWallMs);
    const double hardwareFloorMs = std::max(0.0, totalAudioLatMs - hwFloorLeadMs);
    const double pipelineLateMs = std::max(0.0, lateMs - hardwareFloorMs);

    out.emitSample = actualSample;
    out.idealEmitSample = idealSample;
    out.predictedDisplayMs = predictedDispMs;
    out.lateMs = lateMs;
    out.hardwareFloorMs = hardwareFloorMs;
    out.pipelineLateMs = pipelineLateMs;
    out.traceEventId = nextEventId_++;

    AvSyncTraceEntry rec;
    rec.eventId = out.traceEventId;
    rec.clockId = clk ? clk->id : kEngineClockId;
    const double frameOffset = refreshMs_ > 0.5 ? std::round((predictedDispMs - frameDisplayMs_) / refreshMs_) : 0.0;
    rec.targetFrame = static_cast<uint64_t>(std::max<double>(0.0, static_cast<double>(currentFrame_) + frameOffset));
    rec.simTimeSec = simTimeSec;
    rec.predictedDisplayMs = predictedDispMs;
    rec.distanceM = dist;
    rec.propagationDelayMs = propDelayMs;
    rec.idealEmitSample = idealSample;
    rec.actualEmitSample = actualSample;
    rec.earOffsetMs = (actualEmitSec - idealEmitSec) * 1000.0;
    rec.hardwareFloorMs = hardwareFloorMs;
    rec.lateMs = lateMs;
    rec.pipelineLateMs = pipelineLateMs;

    if (trace_.size() < kTraceCapacity) trace_.push_back(rec);
    else trace_[traceHead_ % kTraceCapacity] = rec;
    ++traceHead_;

    ++stats_.totalScheduled;
    if (lateMs > 0.5) ++stats_.lateEvents;
    if (pipelineLateMs > 0.5) ++stats_.pipelineLateEvents;
    stats_.lastDisplayLeadMs = displayLeadMs;
    stats_.lastTotalAudioLatencyMs = totalAudioLatMs;
    stats_.injectedGpuLatencyMs = injectedGpuLatencyMs_;
    stats_.lateHist.record(lateMs);
    stats_.pipelineLateHist.record(pipelineLateMs);

    return out;
}

std::vector<AvSyncTraceEntry> AudioTimeline::recentTrace(size_t maxEntries) const {
    const size_t total = trace_.size();
    if (total == 0 || maxEntries == 0) return {};
    const size_t count = std::min(total, maxEntries);
    std::vector<AvSyncTraceEntry> out;
    out.reserve(count);
    const size_t start = traceHead_ >= count ? (traceHead_ - count) : 0;
    for (size_t i = 0; i < count; ++i) {
        out.push_back(trace_[(start + i) % kTraceCapacity]);
    }
    return out;
}

void AudioTimeline::clearTrace() {
    trace_.clear();
    traceHead_ = 0;
    stats_.totalScheduled = 0;
    stats_.lateEvents = 0;
    stats_.pipelineLateEvents = 0;
    stats_.lateHist.reset();
    stats_.pipelineLateHist.reset();
}

TimelineStats AudioTimeline::stats() const {
    TimelineStats s = stats_;
    s.injectedGpuLatencyMs = injectedGpuLatencyMs_;
    return s;
}

} // namespace bro::engine
