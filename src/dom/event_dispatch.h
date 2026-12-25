#pragma once

#include <functional>
#include <vector>

namespace bro::dom {

class Document;
class Element;
class Event;
class Node;

/// Dispatches a DOM event through standard DOM event propagation:
/// window -> document -> ancestors -> target (capture listeners), then the
/// target's others -> ancestors -> document -> window when it bubbles.
/// Invokes native listeners registered via Element::addEventListener,
/// Document::documentListeners and Document::windowListeners.
void dispatchDomEvent(Element* target, Event& event);

/// The same dispatch at any node: an element, a shadow root (then its host's
/// path when the event is composed), a text node, comment or fragment (whose
/// listeners are nodeListeners, event_target.h).
void dispatchDomEventAtNode(Node* target, Event& event);

/// Dispatches an event at the document: its listeners, and the window's in the
/// capture phase and, when it bubbles, after.
void dispatchDocumentEvent(Document* doc, Event& event);

/// `scroll` or `scrollend` where `scroller` scrolled: at the element, or, for
/// the document element (the viewport), at the document, bubbling to the
/// window (CSSOM View).
void dispatchScroll(Element* scroller, const char* type);

/// `node` as code at `against` may see it (DOM "retarget"): the host of each
/// shadow tree it is in that `against` is not. Null for `against` is outside
/// every shadow tree.
Node* retargetNode(Node* node, Node* against);

// An element's event handler content attribute (`onclick="..."`, HTML
// §8.1.8.1) runs through this hook, set by the script layer: called at the
// target and in the bubbling phase, before the element's listeners, for an
// element carrying an `on<type>` attribute. The layer compiles it, and skips
// it where script set the handler property instead.
using AttributeHandlerHook = void (*)(Element* el, Event& event);
void setAttributeHandlerHook(AttributeHandlerHook hook);

template <typename T> class NodeHandle;

/// Who hears what the engine's own events and a document's load took
/// (performance entries). Times are util::currentTimeMs.
struct DispatchObserver {
    /// A trusted event was dispatched at `target`, its listeners running
    /// between the two times.
    void (*event)(const NodeHandle<Element>& target, const Event& event, double beginMs, double endMs) = nullptr;
    /// `doc` came to "domInteractive", "domContentLoadedEventStart",
    /// "domContentLoadedEventEnd", "domComplete", "loadEventStart" or
    /// "loadEventEnd".
    void (*loading)(Document* doc, const char* milestone) = nullptr;
};
void setDispatchObserver(const DispatchObserver& observer);

/// Dispatches an event directly at window listeners on the given document.
void dispatchWindowEvent(Document* doc, Event& event);

/// DOM 2.9 composedPath() of an event being dispatched: the nodes of its path
/// from the target out, then the document and the window when the path
/// reaches them (`reachesDocument` / `reachesWindow`), less the nodes inside
/// a closed shadow tree the current target is not in. Empty, both flags
/// false, for an event that is not being dispatched.
std::vector<Node*> composedPath(const Event& event, Document*& reachesDocument, bool& reachesWindow);

/// Sets `doc`'s readiness (Document::readyState) to `state` and fires
/// `readystatechange` at the document, as HTML's "update the current document
/// readiness" does. Nothing happens when the document is already in `state`.
void advanceDocumentReadiness(Document* doc, const char* state);

/// The end of a document's load (HTML "the end"): readiness "interactive" if
/// it is still loading, DOMContentLoaded at the document (bubbling to the
/// window), then readiness "complete" and `load` at the window. `loadFrames`
/// runs in between: the frames in it load before it has. Nothing happens for
/// a document that is already complete.
void completeDocumentLoad(Document* doc, const std::function<void()>& loadFrames = {});

} // namespace bro::dom
