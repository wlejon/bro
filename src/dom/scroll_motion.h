#pragma once

// Scrolls that take time, and how every scroll ends.
//
// A smooth scroll (`behavior: 'smooth'`, or CSS scroll-behavior) moves its
// scroller a little each frame. Any scroll, once its scroller has come to
// rest, may be drawn on to a snap position (CSS scroll-snap-type), and then
// fires `scrollend`; `scrollsnapchanging` and `scrollsnapchange` say when it
// heads for, and rests on, another element than before. A ScrollMotion is one
// document's, moved on by the engine once a frame.

#include "dom/element_geometry.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bro::dom {

class Document;
class Element;

/// How far each side of an element's scroll-margin-* or scroll-padding-*
/// (`prefix`) reaches, in px: auto is 0, a percentage is of (w, h).
struct ScrollInsets { float t = 0, r = 0, b = 0, l = 0; };
ScrollInsets scrollInsets(const Element* el, const char* prefix, float w, float h);

/// What a frame knows that the document does not.
struct ScrollFrame {
    float dtMs = 0.0f;
    float viewportMaxY = 0.0f;
    float viewportH = 0.0f;
    std::function<void(float y)> scrollViewport;
    bool viewportHeld = false;       ///< its thumb is dragged, or a wheel's turn is still being played out
    const Element* held = nullptr;   ///< the scroller whose thumb is dragged
};

class ScrollMotion {
public:
    explicit ScrollMotion(Document& doc) : doc_(doc) {}

    /// Move `el` (null: the viewport) to (left, top) over the next frames.
    /// One under way goes on from where it is, at the speed it has.
    void start(Element* el, float left, float top);

    /// `el` (null: the viewport) has moved from (x, y), whoever moved it.
    void noteMoved(Element* el, float x, float y);
    /// ...and it was a person's wheel, thumb or finger: it has ended when it
    /// has not moved for a moment.
    void noteUserScroll(Element* el);

    void forget(const Element* el);
    void tick(const ScrollFrame& frame);

    bool active() const { return !scrolls_.empty(); }

    /// Whether the scroller `el` is in rests on it, by axis.
    void snappedOn(const Element* el, bool& x, bool& y) const;
    /// Which way `el` last scrolled, by axis: -1, 0 or 1.
    void lastWay(const Element* el, int& x, int& y) const;

private:
    /// The elements a scroller snaps to: nodes that may be gone since, looked
    /// at only by address and id (Document::resolveNode).
    struct Target {
        Element* el = nullptr;
        uint32_t id = 0;
        bool operator==(const Target&) const = default;
    };
    struct Targets {
        Target x, y;
        bool operator==(const Targets&) const = default;
    };
    /// What is known of a scroller from one scroll to the next.
    struct Rest {
        Target scroller;            // none: the viewport
        Targets at, heading;        // what it rests on; what it would, let go now
        int wayX = 0, wayY = 0;
    };
    struct Scroll {
        Element* el = nullptr;           // read only after ownsNode
        float startX = 0, startY = 0;    // where it was before it moved
        float x = 0, y = 0;              // where this last saw or put it
        bool moving = false;             // a smooth scroll, or a snap
        bool user = false;
        bool snapped = false;
        float fromX = 0, fromY = 0, toX = 0, toY = 0;
        float speedX = 0, speedY = 0;    // at the start, px per ms
        float t = 0, duration = 0;       // ms
        float quietMs = 0;
    };

    Scroll* find(const Element* el);
    Scroll& entry(Element* el, float x, float y);
    void aim(Scroll& s, float left, float top);
    void step(size_t at, const ScrollFrame& frame);
    void place(Element* el, float x, float y, const ScrollFrame& frame);
    /// Where `s`, come to rest at (x, y), is drawn to, and onto what.
    AbsolutePoint snapped(const Scroll& s, float x, float y, const ScrollFrame& frame, Targets* targets = nullptr) const;
    bool snaps(const Element* el) const;
    Rest& restOf(const Scroll& s, const ScrollFrame& frame);
    /// Tells of the targets `s` is heading for (scrollsnapchanging) or has come
    /// to (scrollsnapchange), if they are others than before. Runs script.
    void tell(const Scroll& s, float x, float y, const ScrollFrame& frame, bool arrived);

    Document& doc_;
    std::vector<Scroll> scrolls_;
    std::vector<Rest> rests_;
    float viewportH_ = 0.0f, viewportMaxY_ = 0.0f;
};

}  // namespace bro::dom
