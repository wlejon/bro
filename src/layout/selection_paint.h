#pragma once

// What a selection, a caret and an input method's text under way put over the
// text they are at. Each piece belongs to the block its text is in, which
// paints it after its own content (DrawTraversal::paintContent): so what is
// stacked over the text is over them too, and what clips, moves or fades the
// text does the same to them.

#include "render/renderer.h"

#include <unordered_map>
#include <vector>

namespace bro::dom { class Element; }

namespace bro::layout {

struct SelectionPaint {
    // Where the block puts its children: its content box, scrolled.
    struct Piece {
        float x = 0, y = 0, w = 0, h = 0;
        bromath::Color color;
        bool operator==(const Piece& o) const {
            return x == o.x && y == o.y && w == o.w && h == o.h && color.r == o.color.r && color.g == o.color.g &&
                   color.b == o.color.b && color.a == o.color.a;
        }
    };
    std::unordered_map<const dom::Element*, std::vector<Piece>> blocks;
    bool empty() const { return blocks.empty(); }
};

} // namespace bro::layout
