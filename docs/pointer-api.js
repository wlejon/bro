/**
 * Pointer Events + Touch Events: unified W3C input over mouse and touch
 *
 * bro dispatches W3C Pointer Events for every input device and W3C Touch
 * Events alongside them for touch, on top of the classic mouse events.
 * Handlers written for any of the three models work.
 *
 * ── The pointer table ──────────────────────────────────────────────────────
 *
 * Every pointer event carries { pointerId, pointerType, isPrimary, pressure }
 * in addition to the full MouseEvent surface (clientX/Y, buttons, offsets…):
 *
 *   mouse   pointerId 1 (always), pointerType "mouse", always primary.
 *           Synthesized just before each mouse event: pointerdown before
 *           mousedown, pointermove before mousemove, pointerup before
 *           mouseup, and the hover transition: pointerout / pointerleave /
 *           pointerover / pointerenter before their mouse twins. Leave and
 *           enter go to every element the pointer left or entered, not just
 *           the hit target: leave innermost first, enter outermost first,
 *           neither bubbling (the elements both old and new targets sit in
 *           hear nothing). pressure reads 0.5 while any button is held, else 0.
 *
 *   pen     drives the mouse, so it is pointerId 1 with the same events in the
 *           same order, and the mouse events that follow them; pointerType is
 *           "pen", and pressure (0 while it hovers), tiltX, tiltY, twist and
 *           tangentialPressure are what the pen measures. Its eraser's contact
 *           is button 5 (buttons 32), and its barrel button button 2 (buttons
 *           2). Windows and macOS; on Linux a pen is a plain mouse.
 *
 *   The mouse or pen goes down with its first button and up with its last. A
 *   button pressed or let go while another is held (the pen's barrel button on
 *   the way of a stroke) is a pointermove whose `button` names it, with the
 *   mousedown or mouseup of its own after it.
 *
 *   touch   one pointer per finger. pointerIds are unique per contact,
 *           minted monotonically starting at 2: they NEVER collide with the
 *           mouse's 1, and a lifted finger's id is not reused. The first
 *           finger of a contact set (a touch landing on an empty surface) is
 *           the primary pointer for its whole lifetime; fingers added while
 *           others are down are non-primary. pressure is the device pressure
 *           (1.0 where the platform doesn't report it), 0 on pointerup /
 *           pointercancel. buttons is 1 while the finger is down; button is
 *           0 on the down/up transitions and -1 on moves.
 *
 * Pointer events hit-test their contact point per event (per finger, for
 * touch). Touch does not have implicit capture in bro, capture it
 * explicitly from pointerdown (below) if you want the drag idiom.
 *
 * A device reports faster than the page draws, and the OS merges what came in
 * between into one event. pointermove's getCoalescedEvents() answers every
 * report behind it, oldest first, each a PointerEvent with its own position,
 * pressure and tilt; the last is the event's own. Where there was one report
 * (always so on macOS and Linux, which merge none or do not say) the array
 * holds the event alone. On any event but pointermove it is empty.
 *
 * getPredictedEvents() answers where the pointer is about to be, up to 16 ms on
 * and soonest first, so that a stroke can be drawn ahead of the hand: each a
 * PointerEvent, along the line the reports of the last 48 ms fit best. Draw
 * them for the frame only, and take them back with the next move. Empty for a
 * pointer that rests, has just begun to move, or is locked. A page's own
 * `new PointerEvent(type, { coalescedEvents, predictedEvents })` answers what
 * it was given.
 *
 * A window of bro.window.open() has all of this too, over its own page. What an
 * <iframe> shows has mouse events alone.
 *
 * ── Per-pointer capture ────────────────────────────────────────────────────
 *
 * Element.setPointerCapture(pointerId) routes subsequent pointermove /
 * pointerup / pointercancel for THAT pointer to the element regardless of
 * the hit target (offsetX/Y recomputed against it). Each pointerId is
 * captured independently: one finger can be captured by a slider while a
 * second finger scrolls elsewhere. The capture auto-releases after
 * pointerup / pointercancel; gotpointercapture / lostpointercapture fire on
 * the holder. Capturing an inactive pointerId is a silent no-op (the web
 * throws NotFoundError). Classic mouse events are never retargeted by
 * capture: only the pointer aliases are.
 *
 * pointercancel is a TOUCH-ONLY event in bro: the mouse path aliases
 * pointerdown / pointermove / pointerup and the hover events, and never
 * emits one. So a mouse
 * capture whose pointerup went missing (swallowed by a native dialog, a
 * window switch) is not ended by a cancel: it self-heals instead on the
 * next pointermove that arrives with no buttons held, which releases the
 * capture and fires lostpointercapture. Don't wait for pointercancel to
 * clean up mouse drag state; clean up on pointerup and on
 * lostpointercapture.
 *
 * setPointerCapture is for the document of a window: the app's, or one of
 * bro.window.open()'s. It is refused (returns without capturing) for an
 * element anywhere else, and a capture is ignored for any event whose hit
 * target belongs to another document. So elements inside an <iframe>
 * sub-document or a 3D HtmlNode panel cannot capture a pointer.
 *
 * ── Touch Events ───────────────────────────────────────────────────────────
 *
 * Each contact transition dispatches the pointer event first, then the touch
 * event (spec order):
 *
 *   finger down   pointerdown  → touchstart
 *   finger move   pointermove  → touchmove
 *   finger up     pointerup    → touchend
 *   aborted       pointercancel → touchcancel   (not cancelable)
 *
 * TouchEvent carries three TouchList lists of Touch objects:
 *   touches         every finger currently on the surface (a finger lifted
 *                   by this very event is already excluded)
 *   targetTouches   the subset that started on this event's target
 *   changedTouches  the contact(s) this event reports
 *
 * Touch.force and PointerEvent.pressure DISAGREE at the end of a contact:
 * pointerup / pointercancel report pressure 0 (per spec), while the Touch
 * objects on the paired touchend / touchcancel carry the contact's
 * last-known pressure instead of 0. Read pressure from the pointer stream if
 * you need the spec value.
 *
 * Touch.identifier equals the contact's pointerId, so the pointer and touch
 * streams correlate 1:1. Touch events always fire at the contact's
 * touchstart target for its whole lifetime (W3C targeting rule), even while
 * the pointer stream is captured elsewhere or the finger slides off the
 * element.
 *
 * ── Compat mouse events ────────────────────────────────────────────────────
 *
 * A TAP of the primary finger: down and up without travelling past the
 * ~10 px slop radius: synthesizes the classic mouse sequence after
 * touchend:
 *
 *   mousedown → mouseup → click
 *
 * with full focus semantics (a tap focuses an <input> exactly like a click)
 * and the rolling double-click streak (a quick double-tap yields dblclick).
 * Suppression follows the web rule: preventDefault() on pointerdown,
 * touchstart, or touchend cancels the compat sequence; so does dragging past
 * the slop, a pointercancel, or the finger being non-primary.
 *
 * Deviations from full browser compat behavior (deliberate, documented):
 *   * no mousemove/mouseover/mouseout synthesis from touch movement: only
 *     the tap sequence above is synthesized;
 *   * hover is mouse-only: touch never updates :hover styling and never
 *     fires mouseover/mouseenter/mouseleave/mouseout;
 *   * touch targets a window's document only: system panels, native menus and
 *     engine overlays remain mouse-driven;
 *   * touch contacts never begin text-selection drags.
 */

// ── Pointer events (mouse + touch) ─────────────────────────────────────────

/**
 * @typedef {MouseEvent} PointerEvent
 * @property {number}  pointerId   - 1 for the mouse; unique >= 2 per touch contact
 * @property {"mouse"|"pen"|"touch"} pointerType
 * @property {boolean} isPrimary   - mouse: always true; touch: first finger of the set
 * @property {number}  pressure    - 0..1 (0 on pointerup/pointercancel)
 * @property {number}  tiltX       - pen: degrees from upright, -90..90, + to the right
 * @property {number}  tiltY       - pen: the same, + towards the user
 * @property {number}  twist       - pen: degrees clockwise about its axis, 0..359
 * @property {number}  tangentialPressure - pen: an airbrush's wheel, -1..1
 * @property {number}  width       - contact width (currently 1)
 * @property {number}  height      - contact height (currently 1)
 */

el.addEventListener('pointerdown', (e) => {
    // Works identically for mouse presses and finger contacts.
    console.log(e.pointerType, e.pointerId, e.isPrimary, e.clientX, e.clientY);

    // The drag idiom: capture this pointer so the stroke keeps arriving
    // here after it leaves the element. Per-pointer: capture each finger
    // you care about.
    el.setPointerCapture(e.pointerId);
});
el.addEventListener('pointermove', (e) => {
    // A brush stroke through every report, not one point a frame.
    for (const p of e.getCoalescedEvents()) brush.to(p.offsetX, p.offsetY, p.pressure);
    // ...and its next few ms, in a layer cleared at the next move.
    for (const p of e.getPredictedEvents()) ghost.to(p.offsetX, p.offsetY, p.pressure);
});
el.addEventListener('pointerup', (e) => { /* capture auto-releases after this */ });
el.addEventListener('pointercancel', (e) => { /* touch only. Never fires for the mouse */ });
el.addEventListener('lostpointercapture', (e) => { /* the reliable mouse-drag cleanup hook */ });

el.setPointerCapture(pointerId);      // route this pointer's events here
el.releasePointerCapture(pointerId);  // explicit release (holder only)
el.hasPointerCapture(pointerId);      // -> boolean

// ── Pointer lock ────────────────────────────────────────────────────────────
//
// A locked pointer is hidden and stays where it is; the mouse events go to the
// element that holds it, with how far the mouse moved in movementX / movementY.
// Only the app's main window can lock it: in an <iframe>, an <appview> or
// another window the promise rejects with a NotSupportedError. An element that
// is not in the page is a WrongDocumentError. Either is also told with
// `pointerlockerror` at the document. The motion is the device's own, with no
// acceleration, whatever unadjustedMovement says; on macOS it is the system's
// accelerated one, and { unadjustedMovement: true } a NotSupportedError.

await el.requestPointerLock();         // or ({ unadjustedMovement: true })
document.pointerLockElement;           // el, from the call on; null when free
document.exitPointerLock();
document.addEventListener('pointerlockchange', () => { /* locked or let go */ });
document.addEventListener('pointerlockerror', () => { /* refused */ });

// ── Touch events ────────────────────────────────────────────────────────────

el.addEventListener('touchstart', (e) => {
    // e instanceof TouchEvent; lists are TouchList (length / item(i) / [i]).
    for (let i = 0; i < e.changedTouches.length; i++) {
        const t = e.changedTouches.item(i);
        console.log(t.identifier, t.clientX, t.clientY, t.force, t.target);
    }
    // Prevent the compat mousedown/mouseup/click for this contact:
    e.preventDefault();
});
el.addEventListener('touchmove', (e) => { /* fires at the touchstart target */ });
el.addEventListener('touchend', (e) => { /* e.touches excludes lifted fingers */ });
el.addEventListener('touchcancel', (e) => { /* not cancelable */ });

// ── Multi-touch example: two independent drags ──────────────────────────────

const strokes = new Map();   // pointerId -> stroke state
canvas.addEventListener('pointerdown', (e) => {
    if (e.pointerType !== 'touch' && e.pointerType !== 'mouse') return;
    canvas.setPointerCapture(e.pointerId);       // per-finger capture
    strokes.set(e.pointerId, [{ x: e.offsetX, y: e.offsetY }]);
});
canvas.addEventListener('pointermove', (e) => {
    const s = strokes.get(e.pointerId);
    if (s) s.push({ x: e.offsetX, y: e.offsetY });
});
canvas.addEventListener('pointerup', (e) => strokes.delete(e.pointerId));
canvas.addEventListener('pointercancel', (e) => strokes.delete(e.pointerId));

// ── Two-finger gestures (pinch / pan / rotate) ─────────────────────────────
//
// bro recognizes gestures itself, the same on every OS, from the active touch
// contacts, and dispatches WebKit-style gesture events. While 2+ fingers are down, the two OLDEST contacts (the
// "founding pair") drive:
//
//   gesturestart    second finger lands (scale 1, rotation 0)
//   gesturechange   either founding finger moves
//   gestureend      either founding finger lifts / is cancelled
//
// Event properties (on the event object, WebKit GestureEvent style):
//   scale      current finger distance / distance at gesturestart
//   rotation   degrees rotated since gesturestart, CLOCKWISE positive,
//              unwrapped, continuous rotation past ±180° keeps accumulating
//   clientX/Y  the two fingers' centroid (viewport coordinates)
//
// Events fire (bubbling, cancelable) on the hit target of the START
// centroid for the gesture's whole lifetime, pan by tracking clientX/Y
// deltas across gesturechange. Fingers beyond the founding pair are
// ignored; when a founding finger lifts with 2+ fingers still down, the
// gesture ends and a fresh one starts immediately over the remaining
// contacts (scale/rotation re-based to 1/0).
//
// Regular pointer/touch events keep firing untouched, apps that do their
// own two-finger math see no change (gestures are a parallel, additive
// stream).

el.addEventListener('gesturestart', (e) => {
    baseZoom = view.zoom;                 // e.scale === 1, e.rotation === 0
});
el.addEventListener('gesturechange', (e) => {
    view.zoom = baseZoom * e.scale;       // pinch
    view.angle = e.rotation;              // rotate (degrees, clockwise +)
    view.panTo(e.clientX, e.clientY);     // pan follows the centroid
});
el.addEventListener('gestureend', (e) => { /* final scale/rotation */ });

// ── Headless injection ──────────────────────────────────────────────────────
//
// The headless globals drive the same engine entry points as the OS's touch
// events (the gamepad-seam pattern: injected below the JS API),
// so pointer events, touch events, capture, gesture recognition, and the
// compat mouse sequence all exercise the real pipeline. `id` is a
// caller-chosen contact id (what the OS numbers a finger with): reuse one id for the
// move/up/cancel of one contact; distinct concurrent ids are distinct
// fingers. Coordinates are viewport-relative, like the mouse helpers. See
// docs/headless.md.
//
// Each takes a windowId last (touchDown and touchMove after the pressure) for a
// window of bro.window.open(). Every window has its own contacts, so a finger in
// one neither joins a gesture in another nor stops its first from being primary.

touchDown(1, 100, 100);        // finger 1 lands (optional 4th arg: pressure 0..1)
touchMove(1, 140, 100);        // finger 1 slides (also takes the optional
                               //   4th pressure arg; defaults to 1.0)
touchDown(2, 300, 200);        // finger 2 lands while 1 is down (non-primary)
                               //   -> also gesturestart (two fingers down)
touchMove(2, 340, 200);        // -> gesturechange (scale/rotation/centroid)
touchUp(2, 340, 200);          // finger 2 lifts -> gestureend
touchUp(1, 140, 100);          // finger 1 lifts (dragged, no compat click)
touchCancel(1, 0, 0);          // or: abort a contact (pointercancel/touchcancel)
