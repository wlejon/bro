// The event handler IDL attributes of the window and the document
// (`window.onload`, `window.onresize`, `document.onkeydown`,
// `document.onreadystatechange`, ...): HTML §8.1.8.1. Element's own are
// host_element.cpp's installInlineEventHandler.
//
// A handler is one listener in the target's list, added when the attribute
// is first set to a function and removed when it is set to anything else; a
// function set over a function takes the place of the first, so the handler
// keeps its position among the target's listeners as the web's does. The
// listener reads the slot when the event comes, so it calls whatever the
// attribute holds then.
//
// The slots are the document's (dom::Document::hostSlots): a window's under
// "window:<type>", the document's own under "document:<type>". They go with
// the document, and so does the listener, which lives in a list the document
// owns (its window's list, its own).
//
// The window's onerror, onmessage, onmessageerror, onunhandledrejection and
// onrejectionhandled only hold their value here: their own dispatches read
// them as properties and call them (host_error_events.cpp,
// host_window_message.cpp, host_rejection_events.cpp).

#include "bronze_host/host_events.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_membrane.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_web_globals.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "engine/engine.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {

namespace {

// GlobalEventHandlers: the types the window and the document both carry.
constexpr const char* kGlobalHandlerTypes[] = {
    "abort", "animationend", "animationiteration", "animationstart", "auxclick", "beforetoggle", "blur", "cancel",
    "change", "click", "close", "contextmenu", "copy", "cut", "dblclick", "drag", "dragend",
    "dragenter", "dragleave", "dragover", "dragstart", "drop", "focus", "gotpointercapture", "input",
    "invalid", "keydown", "keypress", "keyup", "load", "lostpointercapture", "mousedown",
    "mouseenter", "mouseleave", "mousemove", "mouseout", "mouseover", "mouseup", "paste",
    "pointercancel", "pointerdown", "pointerenter", "pointerleave", "pointermove", "pointerout",
    "pointerover", "pointerup", "reset", "resize", "scroll", "scrollend", "scrollsnapchange", "scrollsnapchanging", "select", "selectionchange",
    "submit", "toggle", "touchcancel", "touchend", "touchmove", "touchstart", "transitionend", "wheel",
};

// WindowEventHandlers and the window's own, less the three read elsewhere.
constexpr const char* kWindowHandlerTypes[] = {
    "afterprint", "beforeprint", "beforeunload", "gamepadconnected", "gamepaddisconnected",
    "hashchange", "languagechange", "offline", "online", "orientationchange", "pagehide",
    "pageshow", "popstate", "storage", "unload",
};

// The document's own (DocumentAndElementEventHandlers aside, which the
// global list has).
constexpr const char* kDocumentHandlerTypes[] = {
    "error", "fullscreenchange", "fullscreenerror", "pointerlockchange", "pointerlockerror",
    "readystatechange", "visibilitychange",
};

struct HandlerSlot {
    ev::Persistent fn;    // the attribute's value; undefined when it holds none
    ev::Persistent self;  // the object the attribute was set on: the handler's `this`
    dom::ListenerHandle handle;
    bool onWindow = false;  // the listener is the window's, not the document's
};

dom::NativeListenerList& listOf(dom::Document* doc, bool onWindow) {
    return onWindow ? doc->windowListeners() : doc->documentListeners();
}

std::shared_ptr<HandlerSlot> findSlot(dom::Document* doc, const std::string& key) {
    if (!doc) return nullptr;
    auto it = doc->hostSlots().find(key);
    return it == doc->hostSlots().end() ? nullptr : std::static_pointer_cast<HandlerSlot>(it->second);
}

void dropSlot(dom::Document* doc, const std::string& key) {
    auto slot = findSlot(doc, key);
    if (!slot) return;
    listOf(doc, slot->onWindow).remove(slot->handle);
    doc->hostSlots().erase(key);
}

// A handler attribute holds any object, and is null for anything else
// ([LegacyTreatNonObjectAsNull]); one that is not callable hears nothing.
bool holds(Value v) { return ev::isObject(v) || ev::isFunction(v); }

std::string slotKey(const std::string& type, bool onWindow) { return (onWindow ? "window:" : "document:") + type; }

Value readHandler(dom::Document* doc, const std::string& key) {
    auto slot = findSlot(doc, key);
    return slot && holds(slot->fn.get()) ? slot->fn.get() : ev::null();
}

// `self` is what the handler is called on.
void writeHandler(dom::Document* doc, const std::string& type, bool onWindow, const ev::Persistent& self,
                  const ev::Persistent& fn) {
    if (!doc) return;
    const std::string key = slotKey(type, onWindow);
    if (!holds(fn.get())) {
        dropSlot(doc, key);
        return;
    }
    if (auto slot = findSlot(doc, key)) {
        slot->fn.set(fn.get());
        slot->self.set(self.get());
        return;
    }
    auto slot = std::make_shared<HandlerSlot>();
    slot->fn.set(fn.get());
    slot->self.set(self.get());
    slot->onWindow = onWindow;
    std::weak_ptr<HandlerSlot> weak = slot;
    const std::string origin = (onWindow ? "window on" : "document on") + type + " handler";
    auto call = [weak, origin, doc](dom::Event& evt) {
        auto s = weak.lock();
        if (!s || !ev::isFunction(s->fn.get())) return;
        // Copies: the handler may set the attribute again, which
        // replaces what the slot holds while it runs.
        ev::Persistent handler(s->fn.get());
        ev::Persistent thisObj(s->self.get());
        callBronzeListener(handler, thisObj, evt, origin.c_str(), doc, ListenerCall::Handler);
    };
    slot->handle = listOf(doc, onWindow).add(type, call);
    if (!slot->handle) return;
    doc->hostSlots()[key] = slot;
}

// One attribute of the window or, `onWindow` false, the document. `targetOf`
// answers the document whose slot it is.
void installHandlerAttribute(ObjectBuilder& b, const std::string& type, bool onWindow,
                             const DocumentSource& targetOf) {
    const std::string key = slotKey(type, onWindow);
    const std::string prop = "on" + type;
    b.accessor(
        prop.c_str(),
        [key, targetOf](Value, std::span<const Value>) -> Value { return readHandler(targetOf(), key); },
        [type, onWindow, targetOf](Value self_, std::span<const Value> a) -> Value {
            ev::Persistent self(self_);
            ev::Persistent fn(argAt(a, 0));
            writeHandler(targetOf(), type, onWindow, self, fn);
            return ev::undefined();
        });
}

std::string valueKey(const std::string& type) { return "window-value:" + type; }

Value readValueHandler(dom::Document* doc, const std::string& key) {
    if (!doc) return ev::null();
    auto it = doc->hostSlots().find(key);
    if (it == doc->hostSlots().end()) return ev::null();
    return std::static_pointer_cast<ev::Persistent>(it->second)->get();
}

void writeValueHandler(dom::Document* doc, const std::string& key, Value v) {
    if (!doc) return;
    if (!holds(v)) doc->hostSlots().erase(key);
    else doc->hostSlots()[key] = std::make_shared<ev::Persistent>(v);
}

// An attribute that holds its value for a dispatch that reads it.
void installValueHandlerAttribute(ObjectBuilder& b, const std::string& type, const DocumentSource& targetOf) {
    const std::string key = valueKey(type);
    const std::string prop = "on" + type;
    b.accessor(
        prop.c_str(),
        [key, targetOf](Value, std::span<const Value>) -> Value { return readValueHandler(targetOf(), key); },
        [key, targetOf](Value, std::span<const Value> a) -> Value {
            writeValueHandler(targetOf(), key, argAt(a, 0));
            return ev::undefined();
        });
}

constexpr const char* kValueHandlerTypes[] = {"error", "message", "messageerror", "unhandledrejection",
                                              "rejectionhandled"};

bool isValueHandler(std::string_view type) {
    for (const char* t : kValueHandlerTypes)
        if (type == t) return true;
    return false;
}

// The document whose window a <body> or <frameset> reflects the handlers of.
dom::Document* reflectedWindow(Value self) {
    HostNodeState* st = hostNodeStateOfValue(self);
    dom::Document* doc = st && st->el ? st->el->document() : nullptr;
    return doc && doc->hasWindow() ? doc : nullptr;
}

// An attribute of <body> and <frameset> that is the window's. Set, it is
// called on the window, as window.on<type> = f would have it.
void installReflectingAttribute(ObjectBuilder& b, const std::string& type) {
    const bool byValue = isValueHandler(type);
    const std::string key = byValue ? valueKey(type) : slotKey(type, /*onWindow=*/true);
    const std::string prop = "on" + type;
    b.accessor(
        prop.c_str(),
        [byValue, key, type](Value self_, std::span<const Value>) -> Value {
            dom::Document* doc = reflectedWindow(self_);
            if (!doc) return ev::null();
            const ev::Persistent set(byValue ? readValueHandler(doc, key) : readHandler(doc, key));
            return ev::isNull(set.get()) ? attributeHandlerValue(self_, type) : set.get();
        },
        [byValue, key, type](Value self_, std::span<const Value> a) -> Value {
            const ev::Persistent fn(argAt(a, 0));
            dom::Document* doc = reflectedWindow(self_);
            if (!doc) return ev::undefined();
            if (byValue) {
                writeValueHandler(doc, key, fn.get());
                return ev::undefined();
            }
            const ev::Persistent window(windowProxyFor(compartmentForDocument(doc)));
            writeHandler(doc, type, /*onWindow=*/true, window, fn);
            return ev::undefined();
        });
}

}  // namespace

bool windowDispatchReads(const std::string& type) { return isValueHandler(type); }

bool windowHandlerSet(dom::Document* doc, const std::string& type) {
    if (!doc) return false;
    return doc->hostSlots().count(isValueHandler(type) ? valueKey(type) : slotKey(type, /*onWindow=*/true)) != 0;
}

void eraseDocumentHandlers(dom::Document* doc) {
    if (!doc) return;
    std::vector<std::string> listening;
    std::erase_if(doc->hostSlots(), [&](const auto& slot) {
        const std::string& key = slot.first;
        if (key.starts_with("window:") || key.starts_with("document:")) listening.push_back(key);
        return key.starts_with("window-value:");
    });
    for (const std::string& key : listening) dropSlot(doc, key);
}

void decorateWindowReflectingProto(ObjectBuilder& b) {
    for (const char* t : {"blur", "error", "focus", "load", "resize", "scroll", "afterprint", "beforeprint",
                          "beforeunload", "hashchange", "languagechange", "message", "messageerror", "offline",
                          "online", "pagehide", "pageshow", "popstate", "rejectionhandled", "storage",
                          "unhandledrejection", "unload"})
        installReflectingAttribute(b, t);
}

void installWindowEventHandlers(ObjectBuilder& window) {
    // The window's document is its realm's, whichever realm sets the
    // attribute (`frame.contentWindow.onload = f` is the frame's).
    const uint64_t home = currentCompartmentId();
    const DocumentSource target = [home] { return compartmentDocument(home); };
    for (const char* t : kGlobalHandlerTypes) installHandlerAttribute(window, t, /*onWindow=*/true, target);
    for (const char* t : kWindowHandlerTypes) installHandlerAttribute(window, t, /*onWindow=*/true, target);
    for (const char* t : kValueHandlerTypes) installValueHandlerAttribute(window, t, target);
}

void installDocumentEventHandlers(ObjectBuilder& document, const DocumentSource& source) {
    for (const char* t : kGlobalHandlerTypes) installHandlerAttribute(document, t, /*onWindow=*/false, source);
    for (const char* t : kDocumentHandlerTypes) installHandlerAttribute(document, t, /*onWindow=*/false, source);
}

}  // namespace bro::bronze_host
