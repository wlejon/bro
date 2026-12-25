// Web Animations on a progress timeline (Scroll-driven Animations 1): fitting
// an effect's times to the animation's range of the timeline, and moving the
// records as their timelines do.

#include "dom/web_animations.h"

#include <algorithm>
#include <cmath>

namespace bro::dom {

namespace {
// Percent of a timeline two sums may differ by and still be the same place.
constexpr double kSamePlace = 1e-6;
}  // namespace

WebAnimTimes WebAnimation::times() const {
    if (!timeline) return {duration, delay, endDelay};
    const double span = std::max(0.0, rangeEndPercent - rangeStartPercent);
    if (iterations <= 0) return {};
    // `auto`: the iterations share the range between them.
    const double total = delay + duration * iterations + endDelay;
    if (duration <= 0 || !(total > 0) || !std::isfinite(total))
        return {std::isfinite(iterations) ? span / iterations : 0.0, 0.0, 0.0};
    const double scale = span / total;
    return {duration * scale, delay * scale, endDelay * scale};
}

bool WebAnimation::atTimelineLimit() const {
    if (!timeline || !timeline->last().active) return false;
    const double p = timeline->last().percent;
    return std::fabs(p) <= kSamePlace || std::fabs(p - 100.0) <= kSamePlace;
}

bool WebAnimationManager::syncToTimeline(WebAnimation& a) {
    const ProgressTimeline& tl = *a.timeline;
    const ProgressTimeline::Sample& s = tl.last();
    if (s.active) {
        a.rangeStartPercent = tl.edgePercent(a.rangeStart, true);
        a.rangeEndPercent = tl.edgePercent(a.rangeEnd, false);
    }
    const double span = a.rangeEndPercent - a.rangeStartPercent;
    bool named = false;
    for (WebAnimKeyframe& kf : a.keyframes) {
        if (kf.rangeName.empty()) continue;
        named = true;
        kf.placed = s.active && s.view && span > 0;
        if (kf.placed)
            kf.offset = static_cast<float>((tl.rangePercent(kf.rangeName, kf.rangeOffset) - a.rangeStartPercent) / span);
    }
    if (named)
        std::stable_sort(a.keyframes.begin(), a.keyframes.end(),
                         [](const WebAnimKeyframe& x, const WebAnimKeyframe& y) { return x.offset < y.offset; });
    if (a.state == WebAnimState::Idle) return false;
    const bool running = a.state == WebAnimState::Running;
    if (running && a.autoAlignStart) {
        a.startTime = a.playbackRate >= 0 ? a.rangeStartPercent : a.rangeEndPercent;
        a.hasStartTime = true;
        a.hasHoldTime = false;
    }
    const WebAnimation::TimelineSeen seen{running ? s.active : true, running ? s.percent : a.holdTime,
                                          a.rangeStartPercent, a.rangeEndPercent};
    if (seen == a.timelineSeen) return false;
    a.timelineSeen = seen;
    return true;
}

void WebAnimationManager::setTimeline(WebAnimation& a, std::shared_ptr<ProgressTimeline> timeline, double now) {
    if (a.timeline == timeline) return;
    applyPendingRate(a);
    if (a.pending == WebAnimPending::Play && !a.timeline) a.state = WebAnimState::Running;
    a.pending = WebAnimPending::None;
    a.noTimeline = false;
    const std::optional<double> ct = a.currentTimeMs(now);
    const double end = a.endTimeMs();
    const double progress = ct && std::isfinite(end) && end > 0 ? *ct / end : 0.0;
    a.timeline = std::move(timeline);
    a.finishNotified = false;
    a.timelineSeen = {};
    if (a.timeline) {
        onTimeline_.insert(a.id);
        a.timeline->sample();
        a.autoAlignStart = true;
        if (a.state == WebAnimState::Finished) a.state = WebAnimState::Running;
        if (a.state == WebAnimState::Paused) {
            a.hasHoldTime = true;
            a.hasStartTime = false;
        }
        syncToTimeline(a);
        if (a.state == WebAnimState::Paused) a.holdTime = progress * a.endTimeMs();
        return;
    }
    onTimeline_.erase(a.id);
    a.autoAlignStart = true;
    for (WebAnimKeyframe& kf : a.keyframes)
        if (!kf.rangeName.empty()) kf.placed = false;
    const double newEnd = a.endTimeMs();
    const double at = std::isfinite(newEnd) ? progress * newEnd : 0.0;
    if (a.state == WebAnimState::Paused) {
        a.holdTime = at;
    } else if (a.state == WebAnimState::Running) {
        a.hasHoldTime = a.playbackRate == 0;
        a.hasStartTime = !a.hasHoldTime;
        if (a.hasHoldTime) a.holdTime = at;
        else a.startTime = now - at / a.playbackRate;
    }
    a.hasPreviousTime = false;
    updateFinishedState(a, now, false);
}

void WebAnimationManager::setRange(WebAnimation& a, const TimelineRangeEdge& start, const TimelineRangeEdge& end) {
    a.rangeStart = start;
    a.rangeEnd = end;
    if (a.timeline) syncToTimeline(a);
}

bool WebAnimationManager::updateTimelines() {
    if (onTimeline_.empty()) return false;
    bool moved = false;
    std::vector<const ProgressTimeline*> sampled;
    for (const uint64_t id : onTimeline_) {
        WebAnimation* a = find(id);
        if (!a || !a->timeline) continue;
        if (a->elem && !dom::Document::isLiveDocument(a->doc)) continue;
        if (std::find(sampled.begin(), sampled.end(), a->timeline.get()) == sampled.end()) {
            a->timeline->sample();
            sampled.push_back(a->timeline.get());
        }
        const bool changed = syncToTimeline(*a);
        if (a->state == WebAnimState::Running) {
            const std::optional<double> ct = a->currentTimeMs(0);
            const bool finished = ct && ((a->playbackRate > 0 && *ct >= a->endTimeMs() - kSamePlace) ||
                                         (a->playbackRate < 0 && *ct <= kSamePlace));
            if (finished && !a->finishNotified) pendingFinished_.push_back(id);
            a->finishNotified = finished;
        }
        if (!changed) continue;
        moved = true;
        if (dom::Element* elem = resolveElement(*a)) elem->markDirty();
    }
    return moved;
}

bool settleTimelines(dom::Document& doc, WebAnimationManager& web, float width, float height,
                     htmlayout::layout::TextMetrics& metrics) {
    if (!web.updateTimelines()) return false;
    doc.resolveStyles();
    if (doc.isLayoutDirty() || doc.isStructureDirty()) doc.performLayout(width, height, metrics);
    return true;
}

} // namespace bro::dom
