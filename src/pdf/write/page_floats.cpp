#include "pdf/write/page_floats.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace bro::pdf::write {

namespace {

constexpr float kEps = 0.05f;
constexpr float kMost = 0.8f;    // of a page, for figures away from their places
constexpr float kApart = 12;     // px between a figure at an edge and what is beside it

float heightOf(const PageFloat& f) { return f.box.bottom - f.box.top; }

// `flow` as if `gone`, in order and apart from each other, were not in it.
Flow without(const Flow& flow, const std::vector<Flow::Span>& gone) {
    Flow out;
    out.gaps = gone;
    out.leftFirst = flow.leftFirst;
    const auto at = [&](float y) { return out.withoutGaps(y); };
    const auto isGone = [&](const Flow::Span& s) {
        return std::any_of(gone.begin(), gone.end(), [&](const Flow::Span& g) { return s.top >= g.top - kEps && s.bottom <= g.bottom + kEps; });
    };
    const auto spans = [&](const std::vector<Flow::Span>& of, std::vector<Flow::Span>& to) {
        for (const Flow::Span& s : of)
            if (!isGone(s)) to.push_back({at(s.top), at(s.bottom)});
    };
    spans(flow.lines, out.lines);
    spans(flow.pictures, out.pictures);
    spans(flow.boxes, out.boxes);
    for (const Flow::Span& s : flow.kept) {
        if (isGone(s)) continue;
        Flow::Span kept{at(s.top), at(s.bottom)};
        // What goes with a figure's first line, as a heading does, goes with the line that is there now.
        if (std::any_of(gone.begin(), gone.end(), [&](const Flow::Span& g) { return s.bottom > g.top + kEps && s.bottom <= g.bottom + kEps; })) {
            const auto next = std::lower_bound(out.lines.begin(), out.lines.end(), kept.bottom - kEps,
                                               [](const Flow::Span& l, float y) { return l.top < y; });
            if (next != out.lines.end()) kept.bottom = std::max(kept.bottom, next->bottom);
        }
        out.kept.push_back(kept);
    }
    const auto reach = [](const std::vector<Flow::Span>& of, std::vector<float>& to) {
        float most = -1e30f;
        for (const Flow::Span& s : of) to.push_back(most = std::max(most, s.bottom));
    };
    reach(out.lines, out.lineReach);
    reach(out.boxes, out.boxReach);
    for (const Flow::Table& t : flow.tables)
        if (!isGone({t.top, t.bottom}))
            out.tables.push_back({at(t.top), at(t.bottom), {at(t.head.top), at(t.head.bottom)}, {at(t.foot.top), at(t.foot.bottom)}});
    for (const Flow::Break& b : flow.breaks) out.breaks.push_back({at(b.cut), at(b.start), b.side});
    for (const Flow::Note& n : flow.notes) {
        Flow::Note moved = n;
        moved.top = at(n.top);
        moved.bottom = at(n.bottom);
        if (n.paragraph >= 0) moved.paragraph = at(n.paragraph);
        out.notes.push_back(moved);
    }
    out.bottom = at(flow.bottom);
    return out;
}

// A page as it could be: which figures the text leaves out, and where they go.
struct Trial {
    std::vector<size_t> out;       // left out of the text, in order
    std::vector<size_t> top;       // at the top of this page
    std::vector<size_t> bottom;
    std::vector<size_t> held;      // for the pages after this one
};

class Pages {
public:
    Pages(const Flow& flow, float to, const PageCutter& cutter, std::vector<Sheet>& sheets)
        : flow_(flow), floats_(flow.floats), to_(to), cutter_(cutter), sheets_(sheets) {}

    void run(float from, Side side) {
        std::optional<float> at = from;
        while (at) {
            const PageEnd end = page(*at, side);
            at = end.next;
            side = end.side;
            if (at && *at >= to_ - kEps) at.reset();
            // Before a break, and at the end, those still held have pages of their own.
            if (!at || end.forced)
                while (!held_.empty()) alone(at.value_or(to_));
        }
    }

private:
    // Whether it can be taken out: a note goes with the text that calls it.
    bool canGo(size_t i) const {
        const Flow::Span& box = floats_[i].box;
        return std::none_of(flow_.notes.begin(), flow_.notes.end(),
                            [&](const Flow::Note& n) { return n.top >= box.top - kEps && n.top < box.bottom; });
    }

    float together(const std::vector<size_t>& list) const {
        float sum = 0;
        for (const size_t i : list) sum += heightOf(floats_[i]) + kApart;
        return sum;
    }

    // Takes from those held what there is room for on a page `height` high, and one at least.
    std::vector<size_t> take(float height) {
        std::vector<size_t> out;
        float sum = 0;
        while (!held_.empty()) {
            const float next = heightOf(floats_[held_.front()]) + kApart;
            if (!out.empty() && sum + next > height * kMost) break;
            sum += next;
            out.push_back(held_.front());
            held_.erase(held_.begin());
        }
        return out;
    }

    void put(Sheet& sheet, const std::vector<size_t>& list, float y, float room) const {
        const float all = together(list), scale = all > room + kApart ? std::max(0.05f, (room + kApart) / all) : 1.0f;
        for (const size_t i : list) {
            const PageFloat& f = floats_[i];
            sheet.pieces.push_back({f.box.top, f.box.bottom, y, scale, false, f.element});
            y += (heightOf(f) + kApart) * scale;
        }
    }

    static float roomOf(const Sheet& sheet) { return std::max(8.0f, sheet.style.contentHeight() / sheet.scale); }

    // A page of nothing but figures, the text going on at `at` after it.
    void alone(float at) {
        Sheet sheet = cutter_.begin(sheets_);
        const float room = roomOf(sheet);
        put(sheet, take(room), 0, room);
        sheet.from = sheet.to = at;
        sheets_.push_back(std::move(sheet));
    }

    // Makes the page `t` says; the text it ends with is where the column has it.
    PageEnd make(const Trial& t, float at, Side side) {
        std::vector<Flow::Span> gone;
        for (const size_t i : t.out) {
            Flow::Span g = floats_[i].gone;
            if (!gone.empty()) g.top = std::max(g.top, gone.back().bottom);   // the space between two is of both
            gone.push_back(g);
        }
        std::optional<Flow> joined;
        if (!gone.empty()) joined = without(flow_, gone);
        const Flow& flow = joined ? *joined : flow_;
        const float above = together(t.top), below = together(t.bottom);
        PageEnd end = cutter_.cut(flow, flow.withoutGaps(at), flow.withoutGaps(to_), side, above, below, sheets_);
        Sheet& sheet = sheets_.back();
        if (joined) {
            parted(sheet, *joined);
            sheet.from = at;
            // Where a figure is left out just there, the text goes on after it.
            if (end.next) end.next = std::max(at, joined->onScreen(*end.next));
            sheet.to = end.next ? *end.next : to_;
        }
        const float room = roomOf(sheet);
        sheet.above = std::min(above, room);
        put(sheet, t.top, 0, room);
        if (!t.bottom.empty()) put(sheet, t.bottom, (sheet.notes.empty() ? room : sheet.notesAt) - below + kApart, room);
        return end;
    }

    // The pieces of a page in the column as it is, each parted where a figure was left out.
    static void parted(Sheet& sheet, const Flow& joined) {
        std::vector<Piece> out;
        for (const Piece& piece : sheet.pieces) {
            float from = joined.onScreen(piece.from), at = piece.at;
            float left = piece.to - piece.from;
            for (const Flow::Span& g : joined.gaps) {
                if (g.top <= from + kEps) {
                    from = std::max(from, g.bottom);   // one right after another
                    continue;
                }
                if (g.top - from >= left - kEps) break;
                out.push_back({from, g.top, at, piece.scale, piece.repeated});
                at += (g.top - from) * piece.scale;
                left -= g.top - from;
                from = g.bottom;
            }
            out.push_back({from, from + left, at, piece.scale, piece.repeated});
        }
        sheet.pieces = std::move(out);
    }

    // Takes a page back that was only tried.
    void back(size_t count) { sheets_.erase(sheets_.begin() + std::ptrdiff_t(count), sheets_.end()); }

    PageEnd page(float at, Side side) {
        const size_t count = sheets_.size();
        Trial now;
        if (!held_.empty()) now.top = take(roomOf(cutter_.begin(sheets_)));
        now.held = std::exchange(held_, {});
        PageEnd end = make(now, at, side);
        bool stood = false;    // one before stays in the text of this page
        size_t next = size_t(std::lower_bound(floats_.begin(), floats_.end(), at - kEps,
                                              [](const PageFloat& f, float y) { return f.box.top < y; }) - floats_.begin());
        for (; next < floats_.size(); ++next) {
            const PageFloat& f = floats_[next];
            const float until = end.next ? *end.next : to_;
            if (f.box.top > until + kEps || f.box.top >= to_ - kEps) break;
            const bool here = until > f.box.top + kEps && flow_.hasContent(f.box.top, until);   // it stands on this page
            if (!here && end.forced) break;
            const bool passes = !now.held.empty() || !now.bottom.empty();    // staying, it would be before one that comes before it
            if (!canGo(next)) {
                // It stays, and those after it pass nothing.
                if (passes) return stopBefore(count, now, at, side, f, end);
                if (!here) break;
                stood = true;
                continue;
            }
            if (here && f.edge == PageFloat::Edge::Place && !passes) {
                stood = true;
                continue;
            }

            // At an edge of this page, if it still stands here then.
            const bool top = f.edge == PageFloat::Edge::Top;
            if (here && f.edge != PageFloat::Edge::Place && now.held.empty() &&
                (!top || (f.mention < at - kEps && !stood && now.bottom.empty()))) {
                Trial edge = now;
                edge.out.push_back(next);
                (top ? edge.top : edge.bottom).push_back(next);
                if (together(edge.top) + together(edge.bottom) <= roomOf(sheets_.back()) * kMost) {
                    back(count);
                    const PageEnd made = make(edge, at, side);
                    if (!made.next || *made.next > f.gone.top + kEps) {
                        now = std::move(edge);
                        end = made;
                        continue;
                    }
                    back(count);
                    end = make(now, at, side);
                }
            }

            // On the next, if some text comes before it and some in its place.
            if (flow_.hasContent(at, f.box.top)) {
                Trial later = now;
                PageEnd made;
                bool filled = false;
                size_t upto = next;
                for (;; ++upto) {    // and those right after it, where they are in the way of the text
                    later.out.push_back(upto);
                    later.held.push_back(upto);
                    back(count);
                    made = make(later, at, side);
                    const float reached = made.next ? *made.next : to_;
                    filled = passes || flow_.hasContent(floats_[upto].gone.bottom, reached);
                    if (filled || made.forced || upto + 1 >= floats_.size() || !canGo(upto + 1)) break;
                    if (floats_[upto + 1].box.top > reached + kEps || floats_[upto + 1].box.top >= to_ - kEps) break;
                }
                if (filled) {
                    now = std::move(later);
                    end = made;
                    next = upto;
                    continue;
                }
                back(count);
                end = make(now, at, side);
            }
            if (!here) break;
            stood = true;
        }
        held_ = std::move(now.held);
        return end;
    }

    // The page ends before `f`, which stays in the text, so that those held come before it.
    PageEnd stopBefore(size_t count, Trial& now, float at, Side side, const PageFloat& f, const PageEnd& end) {
        if (f.box.top <= at + kEps || !flow_.hasContent(at, f.box.top)) {
            held_ = std::move(now.held);
            return end;
        }
        back(count);
        const float to = std::exchange(to_, f.box.top);
        PageEnd made = make(now, at, side);
        to_ = to;
        if (!made.next) made.next = f.box.top;
        held_ = std::move(now.held);
        return made;
    }

    const Flow& flow_;
    const std::vector<PageFloat>& floats_;
    float to_;
    const PageCutter& cutter_;
    std::vector<Sheet>& sheets_;
    std::vector<size_t> held_;
};

}  // namespace

void paginateFloats(const Flow& flow, float from, float to, Side side, const PageCutter& cutter, std::vector<Sheet>& sheets) {
    Pages(flow, to, cutter, sheets).run(from, side);
}

}  // namespace bro::pdf::write
