#pragma once

// Scroll-driven Animations 1: the timelines that run on a scroll position
// rather than on the clock. A ProgressTimeline measures how far a scroller has
// gone (scroll()), or how far a box has come through its scrollport (view()),
// in percent of the timeline; an animation on one keeps its times in that
// percent (web_animations.h).
//
// A timeline names elements by a checked reference and finds its scroller, or
// the element a `--name` stands for, each time it is sampled: styles and the
// tree may have changed since. Main thread only, as animations are.

#include <css/cascade.h>

#include <cstdint>
#include <memory>
#include <string>

namespace bro::dom { class Element; class Document; }

namespace bro::dom {

enum class TimelineAxis : uint8_t { Block, Inline, X, Y };
const char* axisName(TimelineAxis axis);
bool parseAxis(const std::string& word, TimelineAxis& out);

// One end of an animation-range: `normal`, a length or percentage of the
// timeline, or a named part of a view timeline ("entry") and how far along it.
struct TimelineRangeEdge {
    bool normal = true;
    std::string name;    // cover, contain, entry, exit, entry-crossing, exit-crossing, scroll; or empty
    std::string offset;  // a length-percentage; empty: that end's own default

    bool operator==(const TimelineRangeEdge&) const = default;
    std::string toString(bool start) const;
};
bool parseRangeEdge(const std::string& text, TimelineRangeEdge& out);

// An element that may be gone by the time it is asked for.
struct ElementRef {
    Element* el = nullptr;
    uint32_t nodeId = 0;
    Document* doc = nullptr;

    ElementRef() = default;
    explicit ElementRef(Element* e);
    Element* get() const;
};

class ProgressTimeline {
public:
    enum class Kind : uint8_t {
        None,    // `animation-timeline: none`: never active
        Scroll,  // scroll(), ScrollTimeline
        View,    // view(), ViewTimeline
        Named,   // --name, looked up from `node`
    };
    // Whose scrolling a Scroll timeline follows, seen from `node`.
    enum class Scroller : uint8_t { Nearest, Root, Self };

    Kind kind = Kind::None;
    Scroller scroller = Scroller::Nearest;
    TimelineAxis axis = TimelineAxis::Block;
    ElementRef node;    // the animated element; a View's subject; a Self's scroller
    std::string name;   // Named
    std::string inset;  // View: view-timeline-inset

    // What the last sample found. Offsets are scroll offsets in px.
    struct Sample {
        bool active = false;
        bool view = false;
        double percent = 0;            // of the way from `start` to `end`
        float scroll = 0, max = 0;     // the scroller's offset, and its largest
        float start = 0, end = 0;      // the offsets of 0% and 100%
        // View: the offsets at which the subject's end meets the scrollport's
        // end, and its start the scrollport's start: from the first to the last
        // of them, which differ while a sticky box holds it there.
        double inEndFirst = 0, inEndLast = 0, outStartFirst = 0, outStartLast = 0;
        float port = 0;                // the scrollport's size
        float fontSize = 16;
    };
    const Sample& sample();
    const Sample& last() const { return last_; }

    // The timeline percent of `edge`, as the start or the end of a range.
    double edgePercent(const TimelineRangeEdge& edge, bool start) const;
    // Of a position `fraction` along the named range (a keyframe's "entry 25%").
    double rangePercent(const std::string& range, double fraction) const;
    // How far the last sample is along the named range, in percent of it; false
    // for a name that is none of this timeline's.
    bool percentWithin(const std::string& range, double& out) const;

    // The scrolling element (the document element for the viewport), or the
    // View's subject; null when there is none now.
    Element* sourceElement() const;
    Element* subjectElement() const;

private:
    struct Found {
        Kind kind = Kind::None;
        TimelineAxis axis = TimelineAxis::Block;
        std::string inset;
        Element* subject = nullptr;
        Element* scroller = nullptr;  // null: the viewport
        Document* doc = nullptr;
    };
    Found find() const;
    void rangeOffsets(const std::string& name, double& from, double& to) const;
    double percentOfOffset(double offset) const;

    Sample last_;
};

// One item of animation-timeline for `el`: null for `auto`, the document's.
std::shared_ptr<ProgressTimeline> timelineFromCss(const std::string& text, Element* el);

} // namespace bro::dom
