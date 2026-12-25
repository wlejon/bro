#pragma once

// Element::forEachComposedChild. Included by dom/element.h.

#include "dom/element.h"

#include <atomic>

namespace bro::dom {

// How many scrollers, in all documents, have boxes beside them
// (dom/scroll_controls.h), which are among the composed children.
inline std::atomic<int> g_scrollControls{0};
inline bool scrollControlsInUse() { return g_scrollControls.load(std::memory_order_relaxed) > 0; }

template<typename Fn>
void Element::forEachComposedChild(Fn&& fn) const {
    // No shadow tree and no <slot> child: the composed children are the
    // children, read in place rather than copied (a per-frame walk of the whole
    // document called this for every element). By index, so a callback that
    // changes the list cannot step past its end.
    if (!hasShadow() && !scrollControlsInUse()) {
        const auto& kids = childNodes();
        bool slot = false;
        for (auto* n : kids)
            if (n->nodeType() == NodeType::Element && static_cast<const Element*>(n)->tagName() == "SLOT") {
                slot = true;
                break;
            }
        if (!slot) {
            for (size_t i = 0; i < kids.size(); ++i)
                if (kids[i]->nodeType() == NodeType::Element) fn(static_cast<Element*>(kids[i]));
            return;
        }
    }
    for (auto* node : composedChildNodes()) {
        if (node->nodeType() == NodeType::Element)
            fn(static_cast<Element*>(node));
    }
}

} // namespace bro::dom
