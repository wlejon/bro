#pragma once

// Which JavaScript class an engine event is an instance of, so that
// event.constructor.name, `instanceof` and String(event) say what the web says
// (a click is a PointerEvent, a scroll an Event).

#include "bronze_host/host_class.h"

#include "embed/embed.h"

#include <string>

namespace bro::dom {
class Event;
}

namespace bro::bronze_host {

// Binds the classes js/events.js defined, in the current realm.
void bindEventClasses();

// An Event of `e`'s class, type and flags, without the members its class adds
// (host_dom_events_object.cpp puts them on it).
bronze::Value makeEventInstance(const dom::Event& e);

// The mouse events that are PointerEvents: pointer*, gotpointercapture,
// lostpointercapture, click, auxclick and contextmenu.
bool isPointerEventType(const std::string& type);

// Whether a script's event is a CommandEvent or a ToggleEvent, whose `source`
// the dispatch retargets.
bool hasEventSource(bronze::Value event);

// `new <className>(type, init)` for an event the host makes itself. A realm
// without the class (a worker has no FocusEvent) gets `init`, or a new object,
// with the type on it. `init` may be undefined.
bronze::Value makeHostEvent(const char* className, const std::string& type, bronze::Value init);

}  // namespace bro::bronze_host
