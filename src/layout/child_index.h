#pragma once

// Where the children of a long list are, so that painting one inside a clip
// (a scroller) goes to the children in it and not through all of them.
//
// Children the walk would cull by their own border box (DrawTraversal::
// paintElement: in flow, static, untransformed) are found by binary search,
// in whatever order their boxes stand. The rest (positioned, transformed,
// floated, bare text) are kept in a list and always drawn. What the index
// holds is taken again for the children stamped since it was
// (dom::Element::paintStamp), and not at all while the list has no stamp.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace bro::dom { class Element; class Node; }

namespace bro::layout {

class ChildIndex {
public:
    static constexpr size_t kMinChildren = 64;

    // Whether `elem` has enough children of its own (no shadow tree) for one.
    static bool wanted(const dom::Element* elem);

    // Bring it up to date. False: these children cannot be indexed (a <slot>).
    bool refresh(const dom::Element* elem);

    // Call fn(child index) for each child that is not floated and can show
    // between y0 and y1 of the content box, in order.
    template <typename Fn>
    void forEachBetween(float y0, float y1, Fn&& fn) const {
        const size_t lo = static_cast<size_t>(
            std::lower_bound(maxBottom_.begin(), maxBottom_.end(), y0) - maxBottom_.begin());
        const size_t hi = std::max(lo, static_cast<size_t>(
            std::upper_bound(minTop_.begin(), minTop_.end(), y1) - minTop_.begin()));
        size_t a = 0;
        for (; a < always_.size() && always_[a] < lo; ++a) fn(always_[a]);
        for (size_t i = lo; i < hi; ++i)
            if (rows_[i].kind == Kind::Plain || rows_[i].kind == Kind::Always) fn(i);
        for (; a < always_.size(); ++a)
            if (always_[a] >= hi) fn(always_[a]);
    }
    const std::vector<uint32_t>& floats() const { return floats_; }

    uint32_t ownerId = 0;     // the element it was made for
    uint64_t lastDraw = 0;    // DrawTraversal's count when last used

private:
    enum class Kind : uint8_t {
        Never,    // paints nothing: a comment, white space, display: none
        Plain,    // shows only where its border box is
        Always,
        Float,    // drawn after the others
    };
    struct Row {
        uint32_t id = 0;      // dom::Node::nodeId
        Kind kind = Kind::Never;
        float top = 0, bottom = 0;
    };
    void take(Row& row, const dom::Node* child, bool fresh);

    std::vector<Row> rows_, last_;
    std::vector<float> maxBottom_;    // of the plain rows up to here
    std::vector<float> minTop_;       // of those from here on
    std::vector<uint32_t> always_, floats_;
    uint64_t epoch_ = 0;              // paint epoch it was taken in
    size_t slots_ = 0;
};

}  // namespace bro::layout
