#pragma once

#include "bronze_host/host_builder.h"

namespace bro::dom { class Document; class Element; }

namespace bro::bronze_host {

/// popover, showPopover(), hidePopover(), togglePopover().
void decorateElementPopover(ObjectBuilder& b);

/// A pressed button's popovertarget or commandfor. False when it has neither.
bool runButtonCommand(dom::Element* button);

/// A press on `pressed` (null: on nothing) closes the auto popovers it is outside of.
void dismissPopovers(dom::Document* doc, dom::Element* pressed);

/// Escape, for an entry of the top layer. False when it is no popover that closes so.
bool popoverCloseRequest(dom::Element* el);

}  // namespace bro::bronze_host
