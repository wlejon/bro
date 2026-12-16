#pragma once

// Shared live-event handle and event-object marshaling helpers between
// host_dom_events.cpp (listener registration & dispatch) and
// host_dom_events_object.cpp (JS event object construction & decoration).

#include "embed/embed.h"

#include <memory>

namespace bro::dom {
class Event;
}  // namespace bro::dom

namespace bro::bronze_host {

using Value = bronze::Value;

namespace dom_events_detail {

// One box per listener invocation, shared with the three propagation methods
// on the event object handed over. `ev` is the dispatching dom::Event while
// the listener runs and nullptr the moment it returns — so an event object the
// program squirrelled away is inert rather than dangerous.
struct LiveEvent {
    dom::Event* ev = nullptr;
};
using LiveEventPtr = std::shared_ptr<LiveEvent>;

Value buildEventValue(dom::Event& e, const LiveEventPtr& live);
Value decorateProvidedEventValue(Value provided, dom::Event& e, const LiveEventPtr& live);
void finishProvidedEventValue(Value providedIn, const dom::Event& e);

}  // namespace dom_events_detail

}  // namespace bro::bronze_host
