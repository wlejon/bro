#pragma once

// The JavaScript object of an event being dispatched, shared by
// host_dom_events.cpp (listeners and dispatch) and host_dom_events_object.cpp
// (what is on the object).

#include "dom/event.h"
#include "embed/embed.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace bro::bronze_host {

using Value = bronze::Value;

namespace dom_events_detail {

// The dispatching dom::Event while a listener runs and nullptr otherwise, for
// the methods put on a plain `{type, detail}` descriptor: one a program kept
// is inert rather than dangerous.
struct LiveEvent {
    dom::Event* ev = nullptr;
};
using LiveEventPtr = std::shared_ptr<LiveEvent>;

// One object serves the whole dispatch, as on the web: what a listener writes
// on `event` the next one reads. An engine event's is made when the first
// listener asks; dispatchEvent(event)'s is the caller's own. Listeners in
// another compartment (a page's on its iframe's element) get an object of
// their own realm.
class JsEvent final : public dom::EventHostObject {
public:
    // An engine event's.
    JsEvent() = default;
    // The caller's, for dispatchEvent, with the node its relatedTarget names.
    JsEvent(Value provided, const dom::Node* related);

    // The object as the listener about to run sees it (target, currentTarget,
    // relatedTarget, phase, flags). ALLOCATES.
    Value enter(dom::Event& e);
    // What that listener did to it, onto the dom::Event.
    void leave(dom::Event& e);
    // The target it is left with, no current target, no phase.
    void dispatchEnded(dom::Event& e) override;

private:
    struct View {
        uint64_t compartment = 0;
        bronze::embed::Persistent obj;
        const dom::Node* related = nullptr;  // what `relatedTarget` names
    };
    std::vector<View> views_;
    size_t current_ = 0;
    bool provided_ = false;
    LiveEventPtr plain_;  // for a plain descriptor, else null
};

// The array composedPath() answers for an event being dispatched.
Value composedPathValue(const dom::Event& e);

}  // namespace dom_events_detail

}  // namespace bro::bronze_host
