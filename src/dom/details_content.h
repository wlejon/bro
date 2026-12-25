#pragma once

// ::details-content: the box round what a <details> shows besides its summary.
// It is an element in a closed shadow tree of the <details>,
//
//     <slot></slot>                 the first <summary>
//     <div><slot></slot></div>      ::details-content, and all the rest
//
// made for a <details> once a style sheet names the pseudo-element. Without
// one, a closed <details>' children are collapsed one by one by the user agent
// style sheet.

#include "css/computed_style.h"

namespace htmlayout::css {
class Cascade;
}

namespace bro::dom {

class Element;

/// The ::details-content box of `details`, or null.
Element* detailsContentOf(const Element* details);

/// The <details> `el` is the ::details-content box of, or null.
Element* detailsOfContent(const Element* el);

/// Gives `details` its box when it is a <details> without one, and marks what
/// moves into it for restyle and layout.
void makeDetailsContent(Element* details);

/// The box's style: what the rules for ::details-content give it, over the
/// user agent's (a block, with `content-visibility: hidden` while closed).
htmlayout::css::ComputedStyle detailsContentStyle(const htmlayout::css::Cascade& cascade, Element* content,
                                                  const htmlayout::css::ComputedStyle& detailsStyle);

/// The last step of computing `el`'s style, after its animations: such a box
/// whose content is hidden is collapsed whole, and what is in one is not
/// collapsed on its own account.
void collapseDetailsContent(const Element* el, htmlayout::css::ComputedStyle& style);

}  // namespace bro::dom
