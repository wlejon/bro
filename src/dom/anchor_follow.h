#pragma once

#include "dom/element_geometry.h"
#include "layout/anchor.h"

namespace bro::dom {

class Document;

// Boxes held by a CSS anchor, between layouts. htmlayout places them and works
// out how far a scroll has since moved each from there
// (htmlayout::layout::followAnchor); this keeps the document's list of them and
// runs that when something scrolls, so an anchor scrolling in another scroller
// takes its tooltip along with a repaint and no layout. Only a box whose other
// position option has come to fit is laid out again.

// Where an anchored box paints now, from where layout put it. Zero for others.
inline AbsolutePoint anchorOffset(const htmlayout::layout::LayoutBox& box) {
    return box.anchor ? AbsolutePoint{box.anchor->dx, box.anchor->dy} : AbsolutePoint{};
}
// Is it hidden by position-visibility, with all in it?
inline bool anchorHides(const htmlayout::layout::LayoutBox& box) { return box.anchor && box.anchor->hidden; }

// After a layout and its sync: keep the boxes it held by an anchor, and bring
// them up to the boxes just synced, which the scroll clamps read. True when one
// of them has to be laid out again.
bool takeAnchoredBoxes(Document& doc);

// After an element, or the viewport, has scrolled.
void noteAnchorScroll(Document& doc);

// Does the document hold any such box? A scroll layer moved by the compositor
// alone would leave them behind.
bool hasAnchoredBoxes(Document& doc);

} // namespace bro::dom
