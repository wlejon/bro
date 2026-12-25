// The decoration of a box in several pieces: an inline element's, one per line,
// and a block's divided over columns (CSS Fragmentation 3 §5.4,
// box-decoration-break).

#include "layout/draw_traversal_internal.h"

namespace bro::layout {

void DrawTraversal::paintFragmentedDecorations(const PaintBox& pb, const std::vector<htmlayout::layout::Rect>& pieces,
                                               bool acrossLines) {
    const auto is = [&](const char* name, const char* value) {
        const auto it = pb.style.find(name);
        return it != pb.style.end() && it->second == value;
    };
    // clone: a whole box each.
    if (is("box-decoration-break", "clone")) {
        for (const auto& r : pieces) paintBoxDecorations(pb, r.x, r.y, r.width, r.height);
        return;
    }
    // slice: the pieces of one box as long as all of them, cut where they part.
    // Shadows and outlines reach out of the other sides.
    constexpr float kOut = 4096.0f;
    float whole = 0;
    for (const auto& r : pieces) whole += acrossLines ? r.width : r.height;
    const bool rtl = acrossLines && is("direction", "rtl");
    float before = 0;
    for (size_t i = 0; i < pieces.size(); ++i) {
        const auto& r = pieces[i];
        const bool first = i == 0, last = i + 1 == pieces.size();
        renderer_->save();
        if (acrossLines) {
            const bool openLeft = rtl ? !last : !first, openRight = rtl ? !first : !last;
            const float from = r.x - (openLeft ? 0.0f : kOut), to = r.x + r.width + (openRight ? 0.0f : kOut);
            renderer_->setClip(from, r.y - kOut, to - from, r.height + 2 * kOut);
            const float left = rtl ? whole - before - r.width : before;
            paintBoxDecorations(pb, r.x - left, r.y, whole, r.height);
            before += r.width;
        } else {
            const float from = r.y - (first ? kOut : 0.0f), to = r.y + r.height + (last ? kOut : 0.0f);
            renderer_->setClip(r.x - kOut, from, r.width + 2 * kOut, to - from);
            paintBoxDecorations(pb, r.x, r.y - before, r.width, whole);
            before += r.height;
        }
        renderer_->restore();
    }
}

}  // namespace bro::layout
