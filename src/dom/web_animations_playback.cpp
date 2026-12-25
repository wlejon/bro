// Playing, pausing, seeking and re-timing an animation (Web Animations §4.4).
// A play or a pause is pending until the next tick and then takes hold as of
// the time it was asked for, so the wait costs the animation nothing.
//
// On a progress timeline there is no clock to wait for: those animations take
// the short branches here, and web_animations_timeline.cpp moves them.

#include "dom/web_animations.h"
#include "dom/element.h"

#include <algorithm>
#include <cmath>

namespace bro::dom {

void WebAnimationManager::applyPendingRate(WebAnimation& a) {
    if (!a.hasPendingRate) return;
    a.hasPendingRate = false;
    a.playbackRate = a.pendingRate;
}

void WebAnimationManager::updateFinishedState(WebAnimation& a, double now, bool didSeek) {
    if (a.timeline) return;  // (scrolling back undoes its end: it stays Running)

    // The current time, a hold left out unless the seek has just made it.
    std::optional<double> current;
    if (didSeek) {
        current = a.currentTimeMs(now);
    } else if (a.hasStartTime && !a.noTimeline) {
        current = (now - a.startTime) * a.playbackRate;
    }
    if (current && a.hasStartTime && a.pending == WebAnimPending::None) {
        const double end = a.endTimeMs();
        if (a.playbackRate > 0 && *current >= end) {
            a.holdTime = didSeek ? *current : a.hasPreviousTime ? std::max(a.previousTime, end) : end;
            a.hasHoldTime = true;
        } else if (a.playbackRate < 0 && *current <= 0) {
            a.holdTime = didSeek ? *current : a.hasPreviousTime ? std::min(a.previousTime, 0.0) : 0.0;
            a.hasHoldTime = true;
        } else if (a.playbackRate != 0 && !a.noTimeline) {
            if (didSeek && a.hasHoldTime) a.startTime = now - a.holdTime / a.playbackRate;
            a.hasHoldTime = false;
        }
    }

    const std::optional<double> time = a.currentTimeMs(now);
    a.hasPreviousTime = time.has_value();
    a.previousTime = time.value_or(0.0);

    WebAnimState state;
    const double rate = a.effectiveRate();
    if (!time && a.pending == WebAnimPending::None) {
        state = WebAnimState::Idle;
    } else if (a.pending == WebAnimPending::Pause || (!a.hasStartTime && a.pending != WebAnimPending::Play)) {
        state = WebAnimState::Paused;
    } else if (time && ((rate > 0 && *time >= a.endTimeMs()) || (rate < 0 && *time <= 0))) {
        state = WebAnimState::Finished;
    } else {
        state = WebAnimState::Running;
    }
    if (state == a.state) return;
    if (state == WebAnimState::Finished) a.settling = !a.fillsForwards();
    else a.finishNotified = false;
    a.state = state;
}

void WebAnimationManager::resolvePending(WebAnimation& a) {
    const WebAnimPending what = a.pending;
    const double ready = a.pendingSince;
    a.pending = WebAnimPending::None;
    if (what == WebAnimPending::Play) {
        const double at = a.hasHoldTime ? a.holdTime : (ready - a.startTime) * a.playbackRate;
        applyPendingRate(a);
        a.hasStartTime = true;
        a.hasHoldTime = a.playbackRate == 0;
        a.holdTime = at;
        a.startTime = a.hasHoldTime ? ready : ready - at / a.playbackRate;
    } else if (what == WebAnimPending::Pause) {
        if (a.hasStartTime && !a.hasHoldTime) {
            a.holdTime = (ready - a.startTime) * a.playbackRate;
            a.hasHoldTime = true;
        }
        applyPendingRate(a);
        a.hasStartTime = false;
    }
    updateFinishedState(a, ready, false);
}

bool WebAnimationManager::play(WebAnimation& a, double now, bool autoRewind) {
    if (a.timeline) {
        // On a progress timeline, playing is following it, from its range's
        // start.
        applyPendingRate(a);
        a.state = WebAnimState::Running;
        a.autoAlignStart = true;
        a.finishNotified = false;
        syncToTimeline(a);
        return true;
    }
    const std::optional<double> current = a.currentTimeMs(now);
    const double end = a.endTimeMs();
    std::optional<double> seek;
    if (a.effectiveRate() >= 0) {
        if (!current || (autoRewind && (*current < 0 || *current >= end))) seek = 0.0;
    } else if (!current || (autoRewind && (*current <= 0 || *current > end))) {
        if (!std::isfinite(end)) return false;
        seek = end;
    }
    const bool abortedPause = a.pending == WebAnimPending::Pause;
    if (seek) {
        a.holdTime = *seek;
        a.hasHoldTime = true;
    }
    if (a.hasHoldTime) a.hasStartTime = false;
    if (!a.hasHoldTime && !abortedPause && !a.hasPendingRate) return true;  // it is playing
    a.pending = WebAnimPending::Play;
    a.pendingSince = now;
    a.finishNotified = false;
    updateFinishedState(a, now, false);
    return true;
}

bool WebAnimationManager::pause(WebAnimation& a, double now) {
    if (a.timeline) {
        applyPendingRate(a);
        if (a.state == WebAnimState::Paused) return true;
        const std::optional<double> at = a.currentTimeMs(now);
        a.holdTime = at ? *at : a.playbackRate < 0 ? a.endTimeMs() : 0;
        a.hasHoldTime = true;
        a.hasStartTime = false;
        a.state = WebAnimState::Paused;
        return true;
    }
    if (a.state == WebAnimState::Paused) return true;
    if (!a.currentTimeMs(now)) {
        double seek = 0;
        if (a.effectiveRate() < 0) {
            seek = a.endTimeMs();
            if (!std::isfinite(seek)) return false;
        }
        a.holdTime = seek;
        a.hasHoldTime = true;
    }
    a.pending = WebAnimPending::Pause;
    a.pendingSince = now;
    updateFinishedState(a, now, false);
    return true;
}

void WebAnimationManager::cancelOp(WebAnimation& a) {
    applyPendingRate(a);
    if (a.state != WebAnimState::Idle) a.settling = true;
    a.pending = WebAnimPending::None;
    a.hasStartTime = false;
    a.hasHoldTime = false;
    a.hasPreviousTime = false;
    a.state = WebAnimState::Idle;
    a.finishNotified = false;
}

void WebAnimationManager::finishOp(WebAnimation& a, double now) {
    applyPendingRate(a);
    const double end = a.endTimeMs();  // caller ensured finite for forward rates
    const double limit = a.playbackRate < 0 ? 0 : end;
    if (a.timeline) {
        // The start time that puts it at its end here; it still follows the
        // timeline from there.
        a.state = WebAnimState::Running;
        a.autoAlignStart = false;
        a.startTime = a.timeline->last().percent - limit / a.playbackRate;
        a.hasStartTime = true;
        a.hasHoldTime = false;
        a.finishNotified = true;
        return;
    }
    setCurrentTimeSilently(a, limit, now);
    if (!a.hasStartTime && !a.noTimeline) {
        a.startTime = now - limit / a.playbackRate;
        a.hasStartTime = true;
    }
    if (a.hasStartTime) {
        if (a.pending == WebAnimPending::Pause) a.hasHoldTime = false;
        a.pending = WebAnimPending::None;
    }
    updateFinishedState(a, now, true);
    a.finishNotified = true;  // delivered synchronously by the binding
}

bool WebAnimationManager::reverse(WebAnimation& a, double now) {
    double rate = -a.effectiveRate();
    if (rate == 0) rate = 0;  // (not -0)
    if (a.timeline) {
        a.hasPendingRate = false;
        a.playbackRate = rate;
        return play(a, now);
    }
    const bool hadRate = a.hasPendingRate;
    const double oldRate = a.pendingRate;
    a.hasPendingRate = true;
    a.pendingRate = rate;
    if (play(a, now)) return true;
    a.hasPendingRate = hadRate;
    a.pendingRate = oldRate;
    return false;
}

void WebAnimationManager::updateRate(WebAnimation& a, double rate, double now) {
    if (a.timeline) {
        setRate(a, rate, now);
        return;
    }
    const WebAnimState was = a.state;
    a.hasPendingRate = true;
    a.pendingRate = rate;
    if (a.pending != WebAnimPending::None) return;  // it goes with what is pending
    // (`state` is as of the last tick; the end may have come since.)
    const std::optional<double> at = a.currentTimeMs(now);
    const bool ended = at && a.hasStartTime &&
                       ((a.playbackRate > 0 && *at >= a.endTimeMs()) || (a.playbackRate < 0 && *at <= 0));
    if (was == WebAnimState::Idle || was == WebAnimState::Paused) {
        applyPendingRate(a);
        updateFinishedState(a, now, false);
    } else if (ended || was == WebAnimState::Finished) {
        // From where it would have got to, had it not ended.
        const double gone = a.hasStartTime ? (now - a.startTime) * a.playbackRate : at.value_or(0.0);
        a.startTime = rate == 0 ? now : now - gone / rate;
        a.hasStartTime = true;
        applyPendingRate(a);
        updateFinishedState(a, now, false);
    } else {
        play(a, now, /*autoRewind=*/false);
    }
}

void WebAnimationManager::setCurrentTimeSilently(WebAnimation& a, double t, double now) {
    if (a.hasHoldTime || !a.hasStartTime || a.noTimeline || a.playbackRate == 0) {
        a.holdTime = t;
        a.hasHoldTime = true;
    } else {
        a.startTime = now - t / a.playbackRate;
    }
    if (a.noTimeline) a.hasStartTime = false;
    a.hasPreviousTime = false;
}

void WebAnimationManager::setStartTime(WebAnimation& a, std::optional<double> st, double now) {
    if (a.timeline) {
        applyPendingRate(a);
        if (!st) return;
        a.autoAlignStart = false;
        a.startTime = *st;
        a.hasStartTime = true;
        a.hasHoldTime = false;
        if (a.state == WebAnimState::Paused) a.state = WebAnimState::Running;
        return;
    }
    if (a.noTimeline && st) a.hasHoldTime = false;
    const std::optional<double> before = a.currentTimeMs(now);
    applyPendingRate(a);
    a.hasStartTime = st.has_value();
    a.startTime = st.value_or(0.0);
    if (st) {
        if (a.playbackRate != 0) a.hasHoldTime = false;
    } else {
        a.hasHoldTime = before.has_value();
        a.holdTime = before.value_or(0.0);
    }
    a.pending = WebAnimPending::None;
    updateFinishedState(a, now, true);
}

void WebAnimationManager::setCurrentTime(WebAnimation& a, double ct, double now) {
    if (a.timeline) {
        applyPendingRate(a);
        a.autoAlignStart = false;
        const bool follows = a.state == WebAnimState::Running || a.state == WebAnimState::Finished;
        if (follows && a.playbackRate != 0) {
            a.startTime = a.timeline->last().percent - ct / a.playbackRate;
            a.hasStartTime = true;
            a.hasHoldTime = false;
            return;
        }
        a.holdTime = ct;
        a.hasHoldTime = true;
        a.hasStartTime = false;
        if (!follows) a.state = WebAnimState::Paused;
        a.finishNotified = false;
        return;
    }
    setCurrentTimeSilently(a, ct, now);
    if (a.pending == WebAnimPending::Pause) {
        a.holdTime = ct;
        a.hasHoldTime = true;
        applyPendingRate(a);
        a.hasStartTime = false;
        a.pending = WebAnimPending::None;
    }
    updateFinishedState(a, now, true);
}

void WebAnimationManager::setRate(WebAnimation& a, double rate, double now) {
    a.hasPendingRate = false;
    if (a.timeline) {
        // Scrolling is not a clock that must not jump: the start time stays,
        // and turning round swaps the ends.
        if (!a.autoAlignStart && (rate < 0) != (a.playbackRate < 0)) a.startTime = a.endTimeMs() - a.startTime;
        a.playbackRate = rate;
        if (a.state == WebAnimState::Running && a.hasHoldTime && rate != 0) {
            // It was held by a rate of 0.
            a.startTime = a.timeline->last().percent - a.holdTime / rate;
            a.hasStartTime = true;
            a.hasHoldTime = false;
        }
        syncToTimeline(a);
        return;
    }
    const std::optional<double> at = a.currentTimeMs(now);
    a.playbackRate = rate;
    if (at) setCurrentTime(a, *at, now);
}

void WebAnimationManager::setNoTimeline(WebAnimation& a, bool none, double now) {
    if (a.noTimeline == none || a.timeline) return;
    a.noTimeline = none;
    if (a.hasStartTime) a.hasHoldTime = false;
    // (One that was waiting for a timeline starts now.)
    if (!none && a.pending != WebAnimPending::None) a.pendingSince = now;
    updateFinishedState(a, now, false);
}

void WebAnimationManager::setTarget(WebAnimation& a, dom::Element* elem, PseudoId pseudo) {
    const auto range = byElem_.equal_range(a.elem);
    for (auto it = range.first; it != range.second; ++it) {
        if (it->second != a.id) continue;
        byElem_.erase(it);
        break;
    }
    a.elem = elem;
    a.nodeId = elem ? elem->nodeId() : 0;
    a.doc = elem ? elem->document() : nullptr;
    a.pseudo = pseudo;
    if (elem && pseudo != PseudoId::None) elem->notePseudoAnimated();
    byElem_.emplace(elem, a.id);
}

const char* WebAnimationManager::playState(const WebAnimation& a, double now) const {
    if (a.state == WebAnimState::Idle) return "idle";
    if (a.state == WebAnimState::Paused) return "paused";
    const std::optional<double> at = a.currentTimeMs(now);
    if (!at) return a.timeline || a.pending != WebAnimPending::None ? "running" : "idle";
    const double end = a.endTimeMs();
    if (a.timeline)
        return (a.playbackRate > 0 && *at >= end - 1e-6) || (a.playbackRate < 0 && *at <= 1e-6) ? "finished" : "running";
    // (Fresh: a boundary crossed since the last tick counts.)
    const double rate = a.effectiveRate();
    return (rate > 0 && *at >= end) || (rate < 0 && *at <= 0) ? "finished" : "running";
}

} // namespace bro::dom
