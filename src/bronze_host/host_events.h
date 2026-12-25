#pragma once

// Events: the `on<type>` + addEventListener lists on host objects that fire
// events of their own (host_events.cpp), and the listeners on host objects
// whose identity is a dom::Element, wired to the engine's dispatch
// (host_dom_events.cpp).

#include "embed/embed.h"
#include "embed/embed_object_builder.h"
#include "dom/event_target.h"

#include <functional>
#include <string>
#include <vector>

namespace bro::dom {
class Document;
class Element;
class Event;
class Node;
class ShadowRoot;
}  // namespace bro::dom

namespace bro::bronze_host {

namespace ev = bronze::embed;
using Value = bronze::Value;

using ObjectBuilder = bronze::embed::ObjectBuilder;
struct ListenerRef;  // host_node.h

// ---------------------------------------------------------------------------
// Events (host_events.cpp)
// ---------------------------------------------------------------------------

// A private list stored ON a host object under `key`: a plain object with
// numeric keys and a `length`, because the embed API builds plain objects and
// has no array constructor. This is the shape every "things to call later" list
// in this layer takes, and it is on the object rather than in host memory for
// the reason the GC rule gives — a host-side table would need Persistents owned
// by the object's finalizer, which is the one thing a finalizer may not own.
// The snapshot is taken whole before anything runs, so a list mutated by one
// entry does not disturb the run in progress.
void hostListAppend(ev::Persistent& obj, const std::string& key, Value v);
std::vector<ev::Persistent> hostListSnapshot(const ev::Persistent& obj,
                                             const std::string& key);

// The `on<type>` slot plus the addEventListener list, for the host objects that
// fire events. Both live as ordinary properties ON THE OBJECT — see above.
void addHostListener(ev::Persistent& obj, const std::string& type, Value fn);
void removeHostListener(ev::Persistent& obj, const std::string& type, Value fn);

// Fire `type` at `target`: the `on<type>` property first, then every
// addEventListener listener in registration order, each called with `target` as
// the receiver and a minimal `{type, target}` event object. A listener list
// mutated during dispatch does not disturb the run in progress (the list is
// snapshotted first) — three.js's ImageLoader removes its own listeners from
// inside them, so this is load-bearing, not defensive.
//
// This layer does NOT model the web's single registration-ordered listener list
// spanning both spellings: an `onload` assigned after an addEventListener('load')
// still runs first. Nothing three.js does can see the difference, and the
// alternative is a host-side registration counter that only a finalizer could
// own.
void dispatchHostEvent(ev::Persistent target, const std::string& type);

// ---------------------------------------------------------------------------
// DOM events (host_dom_events.cpp)
// ---------------------------------------------------------------------------

// What an event is dispatched at and listened for on: one of an element, a
// shadow root, a document, the window of a document, or another node (text,
// comment, fragment).
struct EventTargetRef {
    dom::Element* el = nullptr;
    dom::ShadowRoot* root = nullptr;
    dom::Document* doc = nullptr;
    dom::Document* window = nullptr;
    dom::Node* node = nullptr;
    explicit operator bool() const { return el || root || doc || window || node; }
};
// The target a receiver stands for, resolved at each call.
using EventTargetSource = std::function<EventTargetRef(Value self)>;

// addEventListener / removeEventListener / dispatchEvent wired to the ENGINE's
// listener lists, not to one of this layer's own: the engine runs one dispatch
// walk that calls listeners in registration order (dom/event_dispatch.cpp), so
// a compiled listener registered here fires from a real click, in the right
// phase, beside native ones. A null `source` reads the receiver, a node's
// wrapper, so one copy on Node.prototype serves every node. `what` names the
// object in diagnostics.
void installEventTarget(ObjectBuilder& b, EventTargetSource source, const char* what);

// dispatchEvent(event) at `target`: `event` is an Event, or a plain
// `{type, bubbles, cancelable, detail}` descriptor. Answers `!defaultPrevented`.
// Throws a TypeError for anything else, an InvalidStateError for an event
// being dispatched or not initialized. `trusted`: the event comes from the
// user agent, not the page, so `isTrusted` is true.
Value hostDispatchEvent(const EventTargetRef& target, const char* what, Value desc, bool trusted = false);

// The runtime's hooks for what a page's events need of the host (the clock,
// uncaught exceptions, window.event, composedPath).
void installEventHooks();

// The event handler attributes (`onload`, `onresize`, `onkeydown`, ...) of the
// window and of the document `source` answers (host_event_handlers.cpp).
using DocumentSource = std::function<dom::Document*()>;
void installWindowEventHandlers(ObjectBuilder& window);
void installDocumentEventHandlers(ObjectBuilder& document, const DocumentSource& source);
// The handlers <body> and <frameset> have for their window (`body.onload` is
// `window.onload`), and whether script set the window's for `type`.
void decorateWindowReflectingProto(ObjectBuilder& b);
bool windowHandlerSet(dom::Document* doc, const std::string& type);
// The function of an element's `on<type>` content attribute, null with none
// (host_element.cpp).
Value attributeHandlerValue(Value element, const std::string& type);
// on<type> set to null: the content attribute is not heard until it is
// written again (host_element.cpp).
void silenceAttributeHandler(dom::Element* el, const std::string& type);
// Whether the user agent's own dispatch of `type` at a window reads and calls
// window.on<type> itself (host_event_handlers.cpp).
bool windowDispatchReads(const std::string& type);
// Whether a <body>'s handler of `type` is its window's, and the end of the one
// script set there, which a `<body on...>` written takes the place of
// (host_event_handlers.cpp).
bool windowReflects(const std::string& type);
void dropWindowHandler(dom::Document* doc, const std::string& type);
// `location` and `history` on the window, registered as globals
// (host_location.cpp).
void installLocationAndHistory(ObjectBuilder& window);
// The document's base URL: its URL, or its first <base href> resolved
// against it (Node.baseURI, and the URL attributes that reflect absolute
// URLs) (host_location.cpp).
// The document's URL (dom::Document::url, else the app's root page).
std::string documentUrl(dom::Document* doc);
std::string documentBaseUrl(dom::Document* doc);
// The document's session history, for a tool that shows it or moves in it
// (src/cdp). An entry keeps its serial when it is replaced; a new one has a new
// one. The id is another one after a replacement too (host_history.cpp).
struct DocumentHistory {
    struct Entry {
        uint64_t serial = 0;
        std::string url;
        uint64_t id = 0;
        bool sameDocument = true;  // false: going there loads a page
    };
    std::vector<Entry> entries;
    size_t index = 0;
};
DocumentHistory documentHistory(dom::Document* doc);
// Another number after every change; 0 while script has not touched it.
uint64_t documentHistoryChanges(dom::Document* doc);
// history.go(delta) of `doc`, whose realm is entered.
void traverseDocumentHistory(dom::Document* doc, int delta);

// Hand `evt` to one compiled listener, as the one event object of its dispatch
// (host_dom_events_internal.h JsEvent), current for this listener. A throw out
// of the listener is reported through reportBronzeError under `origin` and
// dispatch continues. A Handler is an event handler attribute's: called only
// when it is a function, and its `false` cancels the event. A WindowError is
// the window's onerror: given an ErrorEvent it is called with the message, the
// file, the line, the column and the error, and its `true` cancels.
enum class ListenerCall { Listener, Handler, WindowError };
void callBronzeListener(const ev::Persistent& fn, const ev::Persistent& thisObj,
                        dom::Event& evt, const char* origin,
                        dom::Document* docOverride = nullptr,
                        ListenerCall how = ListenerCall::Listener);
// window.event: the event whose listener is running in the current
// compartment, undefined outside one and for a listener in a shadow tree
// (DOM 2.9 "inner invoke", the global's current event).
Value hostCurrentWindowEvent();
// The document a listener runs in: the realm that registered it while that
// document lives, else null (the target's).
dom::Document* listenerRealm(const ListenerRef& ref);

// hostDispatchEvent at the running realm's window.
Value hostDispatchToWindow(Value desc, bool trusted = false);
// element.focus()'s steps (host_element_interaction.cpp): blur, focusout,
// focus, focusin. A no-op for an inert element (outside a modal dialog).
void hostFocusElement(dom::Element* el);
// A link's activation (engine/element_activation.cpp): its href, resolved
// against the document's base URL, navigated to as location.href = url
// would; a target other than _self/_parent/_top opens as window.open.
void hostFollowHyperlink(dom::Element* anchor);
// hostDispatchEvent at one document's window — a secondary window's, an
// iframe's.
Value hostDispatchToWindowOf(dom::Document* doc, Value desc, bool trusted = false);
// A real event of the page's class `className` (StorageEvent,
// MediaQueryListEvent, ...): `new className(type, init)`, so it answers the
// whole Event surface, which a host-made object only resembling one cannot
// (Event's members refuse any other receiver). Undefined, the error
// reported, when the class is missing or its constructor throws.
Value hostMakeEvent(const char* className, const char* type, Value init);

}  // namespace bro::bronze_host
