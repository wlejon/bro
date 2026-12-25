#pragma once

// The boxes of a view transition's pseudo-element tree (::view-transition and
// what is in it) as DrawTraversal::paintTransitionTree lays out and paints
// them. Each is out of flow in its parent's padding box, the outermost in the
// viewport; an old or new one is a replaced element showing a picture.

#include "css/cascade.h"
#include "dom/pseudo_id.h"
#include "render/command_buffer.h"

#include <memory>
#include <vector>

namespace bro::layout {

struct TransitionBox {
    dom::PseudoId pseudo = dom::PseudoId::None;
    htmlayout::css::ComputedStyle style;
    // ::view-transition-old() / -new(): what it shows, and where in that
    // recording the captured element's border box is. Null: a plain box.
    std::shared_ptr<const render::CommandBuffer> picture;
    float picX = 0, picY = 0, picW = 0, picH = 0;
    // Clipped to that box (the page's own picture ends at the viewport).
    bool picClipped = false;
    std::vector<TransitionBox> children;
};

} // namespace bro::layout
