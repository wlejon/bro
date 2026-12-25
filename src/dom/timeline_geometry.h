#pragma once

// What a scroll or view timeline measures: which box scrolls an element on an
// axis, and at which scroll offsets the edges of a view timeline's subject
// meet those of its scrollport, sticky boxes included.

namespace bro::dom { class Element; class Document; enum class TimelineAxis : unsigned char; }

namespace bro::dom {

/// Whether `axis` is the vertical one of `scroller` (null: the viewport).
bool isVerticalAxis(TimelineAxis axis, const Element* scroller, const Document* doc);

/// Whether `el` is a scroll container that way.
bool scrollsOnAxis(const Element* el, bool vertical);

/// Whether what `el` scrolls is the viewport: `overflow` on the root is the
/// viewport's, and on a body that does not scroll itself.
bool scrollsViewport(const Element* el);

/// The nearest box `el` scrolls with that scrolls along `axis`, the axis being
/// each box's own; null for the viewport. It goes from containing block to
/// containing block: an absolutely positioned box does not scroll with what is
/// between it and its own.
Element* nearestScrollerOf(const Element* el, TimelineAxis axis);

/// Where a box is in what `scroller` (null: the viewport) scrolls, on one axis.
class SubjectTrack {
public:
    SubjectTrack(const Element* subject, const Element* scroller, bool vertical);

    /// The start of its border box as layout put it, and its size.
    float start() const { return start_; }
    float size() const { return size_; }

    /// The scroll offsets at which a point `along` the subject from its start is
    /// `place` from the start of the scrollport. There is more than one while a
    /// sticky box keeps the subject where it is.
    struct Meeting { double earliest = 0, latest = 0; };
    Meeting meets(double along, double place) const;

private:
    double startAt(double scroll) const;

    const Element* subject_;
    const Element* scroller_;
    bool vertical_;
    bool sticky_ = false;   // it, or something it is in, is
    float start_ = 0, size_ = 0;
    double reach_ = 0;      // further than any sticky box can move it
};

} // namespace bro::dom
