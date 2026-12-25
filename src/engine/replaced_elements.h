#pragma once

#include "dom/base_select.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/node_handle.h"
#include "engine/engine_fwd.h"
#include "engine/mouse_dispatch_state.h"
#include "engine/overlay.h"
#include "render/renderer.h"
#include "layout/el_select.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"

#include <functional>

namespace bro::dom { class Document; }
namespace bro::platform { class Window; }
namespace broaudio { class Engine; }

namespace bro::engine {

// ---------------------------------------------------------------------------
// Shared replaced-element initialization
// ---------------------------------------------------------------------------

/// Walk a DOM subtree and attach ElSelect / ElInput / ElTextarea / ElSvg
/// controllers to any replaced elements that don't already have one.
/// Used by the Engine for both the app document and system panels.
void ensureReplacedElements(dom::Element* elem, render::Renderer* renderer,
                            const AudioEngineSource& audioEngine = {});

// ---------------------------------------------------------------------------
// Shared replaced-element interaction context
// ---------------------------------------------------------------------------

/// Lightweight context for replaced-element mouse interaction.
/// Abstracts away the differences between Engine (single document, scrollY,
/// window) and system panels (per-panel document, no scroll).
struct ControlContext {
    dom::Document* document;
    render::Renderer* renderer;
    platform::Window* window;   // may be nullptr (headless / overlay)
    bool* dirtyFlag;            // points to uiDirty_ or renderDirty_
    OverlayManager* overlays = nullptr;   // engine-wide overlay manager
    OverlayContext overlayContext = OverlayContext::App; // which pass draws overlays
    // Extent of the document's draw space, for overlay anchoring (keep popups
    // on-screen). This is the space lastDrawPos_ is recorded in: the app
    // content area (viewport minus engine insets) for the app document,
    // the full window for system panels.
    int viewportW = 0;
    int viewportH = 0;
};

/// Result of handling a click on a previously-active control.
enum class ClickDisposition {
    PassThrough,    // click was not consumed — continue processing
    Consumed,       // click was consumed (e.g. dropdown option selected)
};

/// Populate event.offsetX/Y as clientX/Y relative to the element's padding
/// edge (DOM spec). Walks up the layout tree adjusting for scroll.
void applyMouseOffset(dom::MouseEvent& evt, dom::Element* target);

/// How a press should seed a text control's selection.
struct PressIntent {
    /// Ordinal of the press about to be dispatched: 1 = single, 2 = the second
    /// press of a double-click, 3 = triple. state.clickCount only advances on
    /// *release*, so a press has to work out for itself whether it continues
    /// the previous click's streak — reading clickCount directly at press time
    /// is always one behind.
    int ordinal = 1;
    /// Shift held: extend the existing selection from its anchor instead of
    /// collapsing the caret at the click.
    bool extend = false;
    /// The press brings the focus here.
    bool arriving = false;
    /// The primary button. Only it toggles a checkbox or radio; set by
    /// dispatchDocMousePress from the event.
    bool primary = true;
};

/// The ordinal of the press about to be dispatched, from the rolling
/// double-click state (same streak test dispatchDocMouseRelease applies).
int pressOrdinal(const MouseDispatchState& state, dom::Element* target,
                 float clientX, float clientY, double nowMs,
                 double dblThresholdMs, float dblDistPx);

/// Dispatch mousedown to `target` with full focus-transition semantics
/// (unfocusPreviousControl → setActiveElement + focus events → focusNewControl
/// → mousedown). Updates state.mouseDownTarget. Returns true if the press was
/// consumed by unfocusPreviousControl and callers should stop further work.
/// Caller populates `evt`'s coordinates/button fields before calling.
/// `focusX`/`focusY` must be in the document's control-draw space — the same
/// space as lastDrawPos_ (app content space for the app doc, window space for
/// system panels) — since focusNewControl compares them against it.
bool dispatchDocMousePress(
    const ControlContext& ctx,
    MouseDispatchState& state,
    dom::Element* target,
    dom::MouseEvent& evt,
    float focusX, float focusY,
    PressIntent intent = {});

/// Dispatch mouseup to `target` and, if it matches state.mouseDownTarget,
/// follow up with click / dblclick per DOM semantics; a right release is then
/// followed by contextmenu. Clears state.mouseDownTarget. Uses provided
/// thresholds for double-click detection. Caller populates `upEvt`
/// coords/button; coords are reused for follow-ups. `hitAgain` answers the
/// element under the pointer now (layout current), for a contextmenu whose
/// release target the mouseup/click handlers removed; without it that
/// contextmenu is dropped.
void dispatchDocMouseRelease(
    const ControlContext& ctx,
    MouseDispatchState& state,
    dom::Element* target,
    dom::MouseEvent& upEvt,
    float clientX, float clientY,
    int button, int buttons, int mod,
    float movementX, float movementY,
    float pageX, float pageY,
    double nowMs,
    double dblThresholdMs,
    float dblDistPx,
    const std::function<dom::Element*()>& hitAgain = nullptr);

/// Unfocus the previously-active replaced element control (unfocus inputs
/// and textareas). Dropdowns and color pickers now live in the overlay
/// manager, which handles click-outside dismissal itself.
ClickDisposition unfocusPreviousControl(
    const ControlContext& ctx,
    dom::Element* prevActive);

/// Activate a newly-clicked replaced element (toggle select dropdown,
/// focus input/textarea, handle checkbox/radio/range/color/number). For text
/// controls `intent` decides what the press does to the selection: place the
/// caret, extend from the anchor (shift), take a word (double), or take all
/// (triple).
///
/// `state` carries the checkbox/radio activation-undo record away from here:
/// the new checkedness is applied on this press, and dispatchDocMouseRelease is
/// where a cancelled click puts it back. Every press rewrites the record, so a
/// press on anything else clears it.
void focusNewControl(
    const ControlContext& ctx,
    MouseDispatchState& state,
    dom::Element* target,
    float x, float y,
    PressIntent intent = {});

/// Open the calendar or clock of a date, month, week, time or datetime-local
/// field (control_picker.cpp). False for any other control, and for one that is
/// disabled or readonly.
bool openDatePicker(const ControlContext& ctx, dom::Element* el);

// ---------------------------------------------------------------------------
// Inline helpers
// ---------------------------------------------------------------------------

inline layout::ElInput* getElInput(dom::Element* el) {
    return el ? el->inputControl() : nullptr;
}
inline layout::ElTextarea* getElTextarea(dom::Element* el) {
    return el ? el->textareaControl() : nullptr;
}
/// (A base select has none in use: engine/base_select_input.h.)
inline layout::ElSelect* getElSelect(dom::Element* el) {
    return el && !dom::isBaseSelect(el) ? el->selectControl() : nullptr;
}

/// A control's own colors for the list it opens: a dark field, a dark list.
ListPalette listPaletteOf(const dom::Element* control);

/// Dispatch an "input" DOM event on an element.
void dispatchInputEvent(const ControlContext& ctx, dom::Element* el,
                        const std::string& data = "",
                        const std::string& inputType = "");

/// Dispatch a generic DOM event on an element.
void dispatchControlEvent(const ControlContext& ctx, dom::Element* el,
                          dom::Event& event);

/// Dispatch focus/blur/focusin/focusout events for an active-element change.
void dispatchFocusEvents(const ControlContext& ctx,
                         dom::Element* oldTarget, dom::Element* newTarget);

// ---------------------------------------------------------------------------
// The `change` event of a text control
// ---------------------------------------------------------------------------
//
// Focus arrives and departs through five doors — a press elsewhere, Tab,
// Escape, a script's focus()/blur(), and a window host's own press — and the
// event belongs to the departure rather than to any of them. These two put the
// decision (layout/value_change.h) behind one call so every door asks the same
// question; only the dispatch differs, as it already does for blur itself.

/// Whichever text control this element is, remember its value as reported.
/// Safe on anything: an element that is not a text control is ignored.
void armValueChange(dom::Element* el);

/// Does this element owe a `change` event? True at most once per edit, so the
/// caller must dispatch when it answers yes.
bool takeValueChange(dom::Element* el);

} // namespace bro::engine
