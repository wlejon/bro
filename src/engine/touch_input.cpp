// Touch contacts, their pointer and touch events, and two-finger gestures
// (touch_input.h).

#include "engine/touch_input.h"
#include "engine/app_permissions.h"
#include "engine/engine.h"
#include "engine/replaced_elements.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "platform/keys.h"
#include "util/time.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace bro::engine {

namespace {

// A contact that travels farther than this from its down point is a drag,
// not a tap, and gets no compat mouse sequence (matches typical browser /
// OS touch slop).
constexpr float kTapSlopPx = 10.0f;

// One count for every window: captures are kept by pointerId.
int g_nextPointerId = 2;

template <typename E>
void setModifiers(E& evt, int mod) {
    evt.setCtrlKey((mod & platform::kmod::Ctrl) != 0);
    evt.setShiftKey((mod & platform::kmod::Shift) != 0);
    evt.setAltKey((mod & platform::kmod::Alt) != 0);
    evt.setMetaKey((mod & platform::kmod::Gui) != 0);
}

}  // namespace

TouchInput::TouchInput(Engine& engine, WindowHost* host) : engine_(engine), host_(host) {}

dom::Document* TouchInput::document() const { return host_ ? host_->document.get() : engine_.document(); }

float TouchInput::top() const { return host_ ? 0.0f : static_cast<float>(engine_.contentTop()); }

float TouchInput::scroll() const { return host_ ? 0.0f : engine_.viewportScrollY(); }

TouchInput::Contact* TouchInput::byFinger(uint64_t fingerId) {
    for (auto& c : contacts_) {
        if (c.fingerId == fingerId) return &c;
    }
    return nullptr;
}

void TouchInput::erase(uint64_t fingerId) {
    tracks_.erase(fingerId);
    for (auto it = contacts_.begin(); it != contacts_.end(); ++it) {
        if (it->fingerId == fingerId) { contacts_.erase(it); return; }
    }
}

bool TouchInput::hasPointer(int pointerId) const {
    for (const auto& c : contacts_) {
        if (c.pointerId == pointerId) return true;
    }
    return false;
}

void TouchInput::reset() {
    contacts_.clear();
    tracks_.clear();
    gesture_ = Gesture{};
}

dom::Element* TouchInput::hitAt(float x, float y) {
    return host_ ? engine_.hostHitTest(*host_, x, y) : engine_.hitTest(x, y - top() + scroll());
}

// ---------------------------------------------------------------------------
// Pointer events for touch contacts
// ---------------------------------------------------------------------------

bool TouchInput::dispatchPointerEvent(const char* type, const Contact& c, bool cancelable) {
    if (!document()) return false;

    const bool isDown   = std::strcmp(type, "pointerdown") == 0;
    const bool isMove   = std::strcmp(type, "pointermove") == 0;
    const bool isCancel = std::strcmp(type, "pointercancel") == 0;
    const bool ends     = std::strcmp(type, "pointerup") == 0 || isCancel;

    // Capture routes everything but pointerdown (capture is taken during it,
    // not before). Without capture: hit-test the contact point, except
    // pointercancel: the gesture was aborted, there is nothing meaningful
    // under the point, so it goes to the contact's start target.
    dom::Element* target = isDown ? nullptr : engine_.pointerCaptureFor(c.pointerId);
    if (!target) target = isCancel ? c.startTarget.get() : hitAt(c.x, c.y);

    bool prevented = false;
    if (target) {
        const float clientY = c.y - top();
        dom::MouseEvent pe(type, /*bubbles=*/true, cancelable);
        pe.setIsTrusted(true);
        pe.setClientX(static_cast<double>(c.x));
        pe.setClientY(static_cast<double>(clientY));
        pe.setScreenX(static_cast<double>(c.x));
        pe.setScreenY(static_cast<double>(c.y));
        pe.setPageX(static_cast<double>(c.x));
        pe.setPageY(static_cast<double>(clientY + scroll()));
        // Touch contact = the primary "button": button 0 on the down/up
        // transitions, -1 (no button change) on moves; buttons bit 1 while
        // the contact is on the surface.
        pe.setButton(isMove ? -1 : 0);
        pe.setButtons(ends ? 0 : 1);
        setModifiers(pe, engine_.currentModState());
        pe.setPointerId(c.pointerId);
        pe.setPointerType("touch");
        pe.setIsPrimaryPointer(c.primary);
        pe.setPressure(ends ? 0.0 : static_cast<double>(c.pressure));
        applyMouseOffset(pe, target);
        if (isMove) pe.setPredictedPoints(c.ahead);
        if (isMove && c.reports.size() > 1) {
            std::vector<dom::PointerPoint> points;
            for (const platform::PointerSample& s : c.reports) {
                dom::PointerPoint p;
                p.clientX = static_cast<double>(s.x);
                p.clientY = static_cast<double>(s.y - top());
                p.pressure = static_cast<double>(s.pressure);
                points.push_back(p);
            }
            pe.setCoalescedPoints(std::move(points));
        }
        dom::dispatchDomEvent(target, pe);
        prevented = pe.defaultPrevented();
    }

    // Implicit release (spec): the pointerup/pointercancel that ends the
    // contact also ends its capture, even when there was no live target to
    // dispatch to (the holder may have been freed by earlier JS; a freed
    // holder always releases).
    if (ends) engine_.releasePointerCapture(engine_.pointerCaptureFor(c.pointerId), c.pointerId);
    return prevented;
}

// ---------------------------------------------------------------------------
// W3C Touch Events (touchstart / touchmove / touchend / touchcancel)
// ---------------------------------------------------------------------------

bool TouchInput::dispatchTouchEvent(const char* type, const Contact& changed, bool cancelable) {
    if (!document()) return false;
    // Touch events fire at the contact's touchstart target for its whole
    // lifetime (W3C targeting rule): a finger sliding off the element keeps
    // reporting to it.
    dom::Element* target = changed.startTarget.get();
    if (!target) return false;

    dom::TouchEvent evt(type, /*bubbles=*/true, cancelable);
    evt.setIsTrusted(true);

    const float ct = top();
    const float scrolled = scroll();

    auto makePoint = [&](const Contact& c, dom::Element* touchTarget) -> dom::TouchPoint {
        dom::TouchPoint tp;
        tp.identifier = c.pointerId;
        tp.target = touchTarget;
        tp.clientX = static_cast<double>(c.x);
        tp.clientY = static_cast<double>(c.y - ct);
        tp.pageX = static_cast<double>(c.x);
        tp.pageY = static_cast<double>(c.y - ct + scrolled);
        tp.screenX = static_cast<double>(c.x);
        tp.screenY = static_cast<double>(c.y);
        tp.force = static_cast<double>(c.pressure);
        return tp;
    };

    for (const auto& c : contacts_) {
        dom::Element* cTarget = c.startTarget.get();
        evt.addTouch(makePoint(c, cTarget));
        if (cTarget == target) evt.addTargetTouch(makePoint(c, cTarget));
    }
    evt.addChangedTouch(makePoint(changed, target));
    setModifiers(evt, engine_.currentModState());

    dom::dispatchDomEvent(target, evt);
    return evt.defaultPrevented();
}

// ---------------------------------------------------------------------------
// Two-finger gestures (pinch / pan / rotate)
// ---------------------------------------------------------------------------

void TouchInput::dispatchGestureEvent(const char* type) {
    if (!document()) return;
    dom::Element* target = gesture_.target.get();
    if (!target) return;

    dom::GestureEvent evt(type, /*bubbles=*/true, /*cancelable=*/true);
    evt.setIsTrusted(true);
    evt.setScale(static_cast<double>(gesture_.scale));
    evt.setRotation(static_cast<double>(gesture_.rotation));
    evt.setClientX(static_cast<double>(gesture_.cx));
    evt.setClientY(static_cast<double>(gesture_.cy - top()));
    dom::dispatchDomEvent(target, evt);
}

void TouchInput::gestureMaybeStart() {
    if (gesture_.active || contacts_.size() < 2) return;
    dom::Document* doc = document();
    if (!doc) return;

    // Founding pair = the two oldest contacts (the table is in landing order).
    const Contact& a = contacts_[0];
    const Contact& b = contacts_[1];
    const float dx = b.x - a.x, dy = b.y - a.y;
    float dist = std::sqrt(dx * dx + dy * dy);
    if (dist < 1.0f) dist = 1.0f;   // degenerate: coincident fingers

    gesture_.active = true;
    gesture_.fingerA = a.fingerId;
    gesture_.fingerB = b.fingerId;
    gesture_.startDist = dist;
    gesture_.startAngle = std::atan2(dy, dx);
    gesture_.scale = 1.0f;
    gesture_.rotation = 0.0f;
    gesture_.cx = (a.x + b.x) * 0.5f;
    gesture_.cy = (a.y + b.y) * 0.5f;

    dom::Element* target = hitAt(gesture_.cx, gesture_.cy);
    if (!target) target = doc->body();
    gesture_.target.assign(doc, target);

    dispatchGestureEvent("gesturestart");
}

void TouchInput::gestureUpdate(uint64_t movedFinger) {
    if (!gesture_.active) return;
    if (movedFinger != gesture_.fingerA && movedFinger != gesture_.fingerB) return;
    Contact* a = byFinger(gesture_.fingerA);
    Contact* b = byFinger(gesture_.fingerB);
    if (!a || !b) return;

    const float dx = b->x - a->x, dy = b->y - a->y;
    float dist = std::sqrt(dx * dx + dy * dy);
    if (dist < 1.0f) dist = 1.0f;
    gesture_.scale = dist / gesture_.startDist;

    // Screen y grows downward, so a growing atan2 angle is a visually
    // CLOCKWISE rotation, matching WebKit's clockwise-positive convention.
    // Unwrap relative to the last report so continuous rotation past ±180°
    // keeps accumulating instead of snapping.
    float deg = (std::atan2(dy, dx) - gesture_.startAngle) * (180.0f / 3.14159265358979f);
    while (deg - gesture_.rotation > 180.0f) deg -= 360.0f;
    while (deg - gesture_.rotation < -180.0f) deg += 360.0f;
    gesture_.rotation = deg;

    gesture_.cx = (a->x + b->x) * 0.5f;
    gesture_.cy = (a->y + b->y) * 0.5f;

    dispatchGestureEvent("gesturechange");
}

void TouchInput::gestureEndIfFounder(uint64_t endedFinger) {
    if (!gesture_.active) return;
    if (endedFinger != gesture_.fingerA && endedFinger != gesture_.fingerB) return;
    dispatchGestureEvent("gestureend");   // final scale/rotation/centroid
    gesture_.active = false;
    gesture_.target.reset();
    // 2+ fingers still down (the other founder + extras): a fresh gesture
    // starts immediately, re-based to scale 1 / rotation 0.
    gestureMaybeStart();
}

// ---------------------------------------------------------------------------
// Contact lifecycle
// ---------------------------------------------------------------------------

void TouchInput::down(uint64_t fingerId, float x, float y, float pressure) {
    engine_.noteUserActivity();
    notePersonActed();
    dom::Document::noteInputModality(false);   // a tap does not show :focus-visible
    dom::Document* doc = document();
    if (!doc) return;
    if (byFinger(fingerId)) return;   // duplicate down for a live contact
    engine_.requestPresent();

    Contact c;
    c.fingerId = fingerId;
    c.pointerId = g_nextPointerId++;
    c.primary = contacts_.empty();
    c.x = c.downX = x;
    c.y = c.downY = y;
    c.pressure = std::clamp(pressure, 0.0f, 1.0f);
    c.startTarget.assign(doc, hitAt(x, y));
    contacts_.push_back(c);

    // Spec order: pointerdown, then touchstart.
    bool prevented = dispatchPointerEvent("pointerdown", c, /*cancelable=*/true);
    prevented = dispatchTouchEvent("touchstart", c, /*cancelable=*/true) || prevented;
    if (prevented) {
        if (Contact* live = byFinger(fingerId)) live->compatSuppressed = true;
    }
    // A second finger landing starts a two-finger gesture (after the normal
    // pointer/touch dispatch, which is never affected by gestures).
    gestureMaybeStart();
}

void TouchInput::move(uint64_t fingerId, float x, float y, float pressure) {
    engine_.noteUserActivity();
    if (!document()) return;
    Contact* live = byFinger(fingerId);
    if (!live) return;   // move for an unknown/ended contact
    engine_.requestPresent();

    live->x = x;
    live->y = y;
    live->pressure = std::clamp(pressure, 0.0f, 1.0f);
    if (!live->moved) {
        const float dx = x - live->downX, dy = y - live->downY;
        if (dx * dx + dy * dy > kTapSlopPx * kTapSlopPx) live->moved = true;
    }

    Contact snapshot = *live;
    live->reports.clear();
    // A finger the window system tells one move of at a time is timed here.
    PointerTrack& track = tracks_[fingerId];
    if (snapshot.reports.empty()) track.add(util::currentTimeMs(), x, y);
    for (const platform::PointerSample& s : snapshot.reports) track.add(s.time, s.x, s.y);
    dom::PointerPoint here;
    here.clientX = static_cast<double>(x);
    here.clientY = static_cast<double>(y - top());
    here.pressure = static_cast<double>(snapshot.pressure);
    snapshot.ahead = track.predict(here);
    dispatchPointerEvent("pointermove", snapshot, /*cancelable=*/true);
    dispatchTouchEvent("touchmove", snapshot, /*cancelable=*/true);
    gestureUpdate(fingerId);   // gesturechange when a founding finger moved
}

void TouchInput::samples(uint64_t fingerId, const std::vector<platform::PointerSample>& reports) {
    if (Contact* live = byFinger(fingerId)) live->reports = reports;
}

void TouchInput::up(uint64_t fingerId, float x, float y) {
    engine_.noteUserActivity();
    if (!document()) return;
    Contact* live = byFinger(fingerId);
    if (!live) return;
    engine_.requestPresent();

    live->x = x;
    live->y = y;
    if (!live->moved) {
        const float dx = x - live->downX, dy = y - live->downY;
        if (dx * dx + dy * dy > kTapSlopPx * kTapSlopPx) live->moved = true;
    }
    const Contact ended = *live;

    // pointerup first (implicit capture release inside), then the contact
    // leaves the table and touchend fires.
    dispatchPointerEvent("pointerup", ended, /*cancelable=*/true);
    erase(fingerId);
    const bool endPrevented = dispatchTouchEvent("touchend", ended, /*cancelable=*/true);

    // A founding finger lifting ends the gesture (and re-starts one over the
    // remaining contacts when 2+ are still down).
    gestureEndIfFounder(fingerId);

    // Compat mouse for a clean primary tap. preventDefault on pointerdown /
    // touchstart (recorded in compatSuppressed) or on this touchend all
    // suppress it, matching the web's "cancel the compat mouse events" rule.
    if (ended.primary && !ended.moved && !ended.compatSuppressed && !endPrevented) {
        if (host_) engine_.hostTapAsMouse(*host_, ended.x, ended.y);
        else engine_.dispatchTapAsMouse(ended.x, ended.y);
    }
}

void TouchInput::cancel(uint64_t fingerId, float x, float y) {
    if (!document()) return;
    Contact* live = byFinger(fingerId);
    if (!live) return;
    engine_.requestPresent();

    live->x = x;
    live->y = y;
    const Contact ended = *live;

    // pointercancel / touchcancel are not cancelable, and a cancelled contact
    // never synthesizes compat mouse events.
    dispatchPointerEvent("pointercancel", ended, /*cancelable=*/false);
    erase(fingerId);
    dispatchTouchEvent("touchcancel", ended, /*cancelable=*/false);
    gestureEndIfFounder(fingerId);
}

} // namespace bro::engine
