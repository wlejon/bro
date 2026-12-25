#pragma once

// Interest invokers (HTML's `interestfor`): a button or a link the pointer
// rests on, or that has the focus from the keyboard, shows interest in the
// element its `interestfor` names, and loses it once neither it nor that
// element has either. How long each takes is the invoker's
// `interest-delay-start` and `interest-delay-end`, half a second for `normal`.
// What comes of it is the host's (HostRuntimeBridge::showInterest).

#include "dom/node_handle.h"

namespace bro::dom {
class Document;
class Element;
}  // namespace bro::dom

namespace bro::engine {

class InterestInvokers {
public:
    /// Each frame: `hovered` is what the pointer is over, null for nothing.
    void update(dom::Document* doc, dom::Element* hovered, double nowMs);
    /// Until something is due; very long when nothing is.
    double msUntilDue(double nowMs) const;

private:
    dom::ElementHandle shown_;     // has interest
    dom::ElementHandle waiting_;   // is about to
    dom::ElementHandle refused_;   // the page prevented it, until the pointer leaves
    double showAt_ = 0.0;
    double loseAt_ = -1.0;         // of shown_; negative while it is kept
};

}  // namespace bro::engine
