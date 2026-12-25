#pragma once

#include "dom/node_handle.h"

#include <functional>
#include <string>
#include <utility>

namespace bro::dom { class Element; }

namespace bro::engine {

/// Whether text dropped on `el` goes into it: a text control that can be
/// edited, or an editing host.
bool takesDroppedText(dom::Element* el);

/// HTML5 drag and drop between elements — the `draggable` attribute and the
/// dragstart/drag/dragenter/dragover/dragleave/drop/dragend sequence.
class DragDrop {
public:
    /// A press landed on `target`. Records the nearest draggable ancestor.
    void arm(dom::Element* target, float x, float y);

    /// A press landed on the selected text in `target`: moving drags it.
    /// `offer` fills the data store as the drag starts, before dragstart.
    void armSelection(dom::Element* target, float x, float y, std::function<void()> offer);
    bool selectionArmed() const { return armed_ && offer_; }
    /// The drag that is on is of the selection.
    bool ofSelection() const { return active_ && selection_; }

    /// A move while the button is held. Starts the drag once past the threshold.
    bool update(dom::Element* under, float x, float y, int buttons);

    /// What a drop the page left alone does with the text in the data store.
    using TakeText = std::function<void(dom::Element* target)>;

    /// The button came up. Fires `drop` when the target accepted, or takes
    /// text and the drag has some; then `takeText`, unless the drop was
    /// cancelled; then `dragend`.
    bool finish(dom::Element* under, float x, float y, const TakeText& takeText = {});

    /// Drop everything (app reload, window loss, escape).
    void cancel();

    /// The drag went out of the window (the window system carries it): the
    /// element it was over gets dragleave; it stays the page's drag, which
    /// a later update() brings back in and finish() ends (without a drop in
    /// the page when it is still outside).
    void leaveWindow(float x, float y);

    bool dragging() const { return active_; }
    /// A press has gone down on something draggable: moving drags it.
    bool armed() const { return armed_; }
    /// True once after update() started a drag (dragstart went through).
    bool takeStarted() { return std::exchange(started_, false); }

    // A drag held by a tool that drives the page (Engine::interceptDrags): it
    // starts, and then goes where carry() says and not where the pointer does.
    /// Whether a drag that starts now is held.
    void setHolding(bool on) { holding_ = on; }
    bool held() const { return active_ && held_; }
    /// True once after a drag that is held started.
    bool takeHeld() { return std::exchange(heldNow_, false) && held(); }
    /// One that comes from outside the page is on now, and held. The data store
    /// is the caller's to fill.
    void holdOutside();
    /// The drag is over `under`: drag, dragleave, dragenter and dragover.
    void carry(dom::Element* under, float x, float y);
    dom::Element* over() { return target_.get(); }

private:
    void end();

    dom::ElementHandle candidate_;   // draggable element under the press
    dom::ElementHandle source_;      // the element actually being dragged
    dom::ElementHandle target_;      // element the pointer is over now
    std::function<void()> offer_;    // the selection's, while a press on it is held
    float startX_ = 0.0f, startY_ = 0.0f;
    bool selection_ = false;
    bool armed_ = false;
    bool active_ = false;
    bool started_ = false;
    bool dropAllowed_ = false;
    bool holding_ = false, held_ = false, heldNow_ = false;
};

} // namespace bro::engine
