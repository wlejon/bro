#pragma once
// Touch input for one window's document: W3C Pointer Events + Touch Events from
// A window's touches, DRM's libinput touch, or the headless touchDown /
// touchMove / touchUp / touchCancel seam, plus two-finger gestures.
//
// Model (see also docs/pointer-api.js):
//   * One Contact per finger on the surface. pointerIds are minted
//     monotonically starting at 2: unique per contact, never colliding with
//     the mouse pointer's fixed id 1. The first contact of a contact set
//     (a touch landing on an empty table) is the primary pointer.
//   * Per contact transition the pointer event fires first, then the touch
//     event (spec order): pointerdown → touchstart, pointermove → touchmove,
//     pointerup → touchend, pointercancel → touchcancel.
//   * Pointer events hit-test the contact point per event, unless that
//     pointerId is captured (Element.setPointerCapture(pointerId)), in which
//     case they route to the captured element with offsets recomputed.
//     Touch events instead always fire at the contact's touchstart target
//     (the W3C Touch Events targeting rule).
//   * Compat mouse: a primary-contact TAP (down and up without travelling
//     past the slop radius) is handed to Engine::dispatchTapAsMouse after
//     touchend, so mouse-only apps work under touch (including control
//     focus). preventDefault() on pointerdown, touchstart, or touchend
//     suppresses it. Touch movement does NOT synthesize mousemove.
//   * Touch never drives hover: :hover and mouseover/out/enter/leave stay
//     mouse-only.
//   * The app document has one of these (Engine::touch), and each window of
//     bro.window.open() its own (Engine::hostTouch). System panels, overlays,
//     and engine chrome are mouse-driven.
//   * Gestures: no window system reports them alike, so while 2+ fingers are down
//     the two OLDEST contacts (the founding pair) drive WebKit-style
//     gesturestart / gesturechange / gestureend with `scale`, `rotation`
//     (degrees, clockwise positive, unwrapped past ±180) and the centroid,
//     fired at the hit target of the start centroid for the gesture's whole
//     lifetime. Pointer and touch events are unaffected.

#include "dom/node_handle.h"
#include "engine/pointer_track.h"
#include "platform/pointer_sample.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace bro::engine {

class Engine;
struct WindowHost;  // engine/window_host.h

class TouchInput {
public:
    struct Contact {
        uint64_t fingerId = 0;      // the OS's contact id / injector-chosen id
        int pointerId = 0;          // W3C PointerEvent.pointerId (>= 2)
        bool primary = false;       // first contact of the current set
        float x = 0.0f, y = 0.0f;   // latest position (window space)
        float downX = 0.0f, downY = 0.0f;  // position at touch-down
        float pressure = 1.0f;
        bool moved = false;         // travelled past the tap slop
        bool compatSuppressed = false;  // preventDefault on pointerdown/touchstart
        dom::ElementHandle startTarget;
        std::vector<platform::PointerSample> reports;  // since the last move
        std::vector<dom::PointerPoint> ahead;          // the move's predicted points
    };

    // Of the app document, or of the document in `host`'s window, which owns this.
    explicit TouchInput(Engine& engine, WindowHost* host = nullptr);

    void down(uint64_t fingerId, float x, float y, float pressure = 1.0f);
    void move(uint64_t fingerId, float x, float y, float pressure = 1.0f);
    // The finger's reports behind the move that follows, which its
    // pointermove answers from getCoalescedEvents().
    void samples(uint64_t fingerId, const std::vector<platform::PointerSample>& reports);
    void up(uint64_t fingerId, float x, float y);
    void cancel(uint64_t fingerId, float x, float y);

    // A contact with this pointerId is on the surface (setPointerCapture).
    bool hasPointer(int pointerId) const;
    // The page is gone: contacts and any gesture end without events.
    void reset();

private:
    struct Gesture {
        bool active = false;
        uint64_t fingerA = 0, fingerB = 0;  // founding contacts
        float startDist = 1.0f;             // finger distance at start (px, >= 1)
        float startAngle = 0.0f;            // atan2 angle at start (radians)
        float scale = 1.0f;                 // last reported scale
        float rotation = 0.0f;              // last reported rotation (degrees)
        float cx = 0.0f, cy = 0.0f;         // last centroid (window space)
        dom::ElementHandle target;          // hit target of the start centroid
    };

    Contact* byFinger(uint64_t fingerId);
    void erase(uint64_t fingerId);
    // The document touched, where it begins in the window and how far it is
    // scrolled, and the element under a window-space point of it.
    dom::Document* document() const;
    float top() const;
    float scroll() const;
    dom::Element* hitAt(float x, float y);
    bool dispatchPointerEvent(const char* type, const Contact& c, bool cancelable);
    bool dispatchTouchEvent(const char* type, const Contact& changed, bool cancelable);
    void dispatchGestureEvent(const char* type);
    void gestureMaybeStart();
    void gestureUpdate(uint64_t movedFinger);
    void gestureEndIfFounder(uint64_t endedFinger);

    Engine& engine_;
    WindowHost* host_ = nullptr;
    std::vector<Contact> contacts_;   // in landing order
    std::unordered_map<uint64_t, PointerTrack> tracks_;  // by finger, for contacts_
    Gesture gesture_;
};

} // namespace bro::engine
