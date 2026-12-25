#pragma once

// The boxes CSS Overflow 5 makes beside a scroller: ::scroll-button(), and the
// ::scroll-marker-group with a ::scroll-marker for each element inside that
// has one. They are elements in a closed tree of the scroller's that is laid
// out next to it rather than in it (ShadowRoot::Options::beside):
//
//     ::scroll-marker-group       with `scroll-marker-group: before`
//     the scroller
//     ::scroll-button()           block-start, inline-start, inline-end, block-end
//     ::scroll-marker-group       with `after`
//
// Their tag names are the pseudo-elements'. A button scrolls by a page and is
// disabled where there is no further; a marker scrolls to its element, and the
// one scrolled to is :target-current. The links in an element with
// `scroll-target-group: auto` are such markers of what they lead to.

#include "dom/element.h"   // and, in dom/element_composed.h, scrollControlsInUse()

#include <string_view>
#include <vector>

namespace bro::dom {

class Document;

/// Whether `el` is one of the boxes.
inline bool isScrollControl(const Element* el) { return el && el->tagName().starts_with("::SCROLL-"); }

/// Puts among `nodes`, children to lay out or paint, the boxes beside each.
void insertScrollControls(std::vector<Node*>& nodes);

/// The box of `pseudo` ("scroll-marker", "scroll-marker-group",
/// "scroll-button(down)") that belongs to `el`, or null.
Element* scrollControlOf(const Element* el, std::string_view pseudo);

/// The element whose pseudo-element holds `node`, a node in one of the boxes:
/// the marked element of a ::scroll-marker, else the scroller.
Element* scrollControlOwner(const Node* node);

/// After a restyle of `restyled`: makes, drops and styles the boxes.
void updateScrollControls(Document& doc, const std::vector<Element*>& restyled);

/// After a layout: sets which buttons are disabled and which marker is
/// current. True when that changed something, which it has marked for restyle.
bool settleScrollControls(Document& doc);

/// The same after a scroll of `scroller` (null: the viewport).
void noteScrollControls(Document& doc, const Element* scroller);

/// `scroller` is freed or leaves the document: its boxes go.
void forgetScrollControls(Document& doc, const Element* scroller);

/// The click of a button or marker.
void activateScrollControl(Element* box);

/// The marker after (`on`) or before `box` in its group, round its ends; null
/// when `box` is no marker or the only one.
Element* neighbourScrollMarker(const Element* box, bool on);

/// :target-current, :target-before and :target-after, of a marker or a link.
bool inScrollTargetState(const Element* el, std::string_view state);

}  // namespace bro::dom
