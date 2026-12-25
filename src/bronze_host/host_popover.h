#pragma once

#include "bronze_host/host_builder.h"

#include <string>

namespace bro::dom { class Document; class Element; }

namespace bro::bronze_host {

/// popover, showPopover(), hidePopover(), togglePopover().
void decorateElementPopover(ObjectBuilder& b);

/// A pressed button's popovertarget or commandfor. False when it has neither.
bool runButtonCommand(dom::Element* button);

/// Its `command`: a known one in lower case, a custom one ("--...") as it is
/// written, "" for any other.
std::string buttonCommand(const dom::Element* button);

/// A press on `pressed` (null: on nothing) closes the auto popovers it is
/// outside of, and the newest dialog as its closedby says (dismissDialog).
void dismissPopovers(dom::Document* doc, dom::Element* pressed);

/// The element an invoker's interestfor names, or null. Interest in it shown and
/// lost: an event there, then the popover it is shown or hidden. False when a
/// listener prevented that.
dom::Element* interestTarget(dom::Element* invoker);
bool showInterest(dom::Element* invoker);
bool loseInterest(dom::Element* invoker);

/// Closes the auto popovers a dialog that opens is not inside of.
void hidePopoversOutside(dom::Element* dialog);

/// Escape, for an entry of the top layer. False when it is no popover that closes so.
bool popoverCloseRequest(dom::Element* el);

}  // namespace bro::bronze_host
