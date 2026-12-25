// The DOM an app *builds*, rather than the one it is handed.
//
// Core Element / HTMLElement handle registry, tree navigation, layout geometry,
// pointer capture, inline event handlers, and class registration.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_element_video.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_form_objects.h"
#include "bronze_host/host_popover.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_membrane.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_shadow_dom.h"
#include "bronze_host/host_trusted_types.h"
#include "bronze_host/host_window_open.h"

#include "dom/custom_registry.h"
#include "dom/document.h"
#include "dom/document_fragment.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/event_target.h"
#include "dom/namespaced_attributes.h"
#include "dom/node.h"
#include "dom/shadow_root.h"
#include "engine/engine.h"
#include "layout/svg_geometry.h"
#include "platform/window.h"
#include "util/log.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

HostNodeState* stateFor(dom::Node* node) { return hostNodeStateFor(node); }

}  // namespace

// ---------------------------------------------------------------------------
// Geometry helpers
// ---------------------------------------------------------------------------

dom::AbsoluteRect borderBoxOf(dom::Element* el) {
    auto* eng = hostEngine();
    eng->flushLayoutForRead(el->document());
    // Elements inside an <svg> subtree have no layout boxes (the svg is a
    // replaced element); their rect comes from the SVG geometry itself —
    // shape bounds through the transform/viewBox chain, zeros for
    // non-rendered elements. The renderer supplies font measurement for
    // <text>/<tspan>. absoluteBorderBox() would answer 0x0 at the svg origin.
    dom::AbsoluteRect r;
    if (layout::svgChildBoundingClientRect(el, r, eng->renderer())) return r;
    return dom::absoluteBorderBox(el);
}

// See host_values.h: `ev::isObject(null)` is false, so this is the only
// thing standing between a nullable DOMString setter and the word "null".
std::string hostNullableString(Value v) {
    if (ev::isUndefined(v) || ev::isNull(v)) return std::string();
    return ev::toUtf8(v);
}

std::string hostDomString(Value v) {
    if (ev::isSymbol(v)) ev::throwTypeError("Cannot convert a Symbol value to a string");
    if (!ev::isObject(v) && !ev::isFunction(v)) return ev::toUtf8(v);
    ev::Persistent arg(v);
    ev::Persistent stringCtor(ev::globalValue("String").value);
    const Value args[1] = {arg.get()};
    ev::CallResult r = ev::call(stringCtor.get(), ev::undefined(), std::span<const Value>(args, 1));
    if (r.thrown) ev::throwValue(r.value);
    return ev::toUtf8(r.value);
}

namespace {

dom::Element* siblingOf(dom::Element* el, int direction) {
    dom::Node* parent = el->parentNode();
    if (!parent) return nullptr;
    const std::vector<dom::Node*>& kids = parent->childNodes();
    const size_t at = childIndexOf(kids, el);
    if (at == kids.size()) return nullptr;
    for (size_t i = at + direction; i < kids.size(); i += direction)   // (one before the first is past the end)
        if (kids[i]->nodeType() == dom::NodeType::Element) return static_cast<dom::Element*>(kids[i]);
    return nullptr;
}

dom::Element* endChildOf(dom::Element* el, bool last) {
    const std::vector<dom::Node*>& kids = el->childNodes();
    for (size_t i = 0; i < kids.size(); ++i) {
        dom::Node* kid = kids[last ? kids.size() - 1 - i : i];
        if (kid->nodeType() == dom::NodeType::Element) return static_cast<dom::Element*>(kid);
    }
    return nullptr;
}

// The name an attribute method was given: in lower case for an HTML element,
// whose attributes are all named so.
std::string attributeNameArg(const dom::Element* el, Value v) {
    std::string name = hostDomString(v);
    if (el->ns() != dom::Element::Namespace::HTML || (el->document() && el->document()->isXml())) return name;
    for (char& c : name)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return name;
}

// DOM's "valid attribute local name".
void requireAttributeName(const std::string& name) {
    if (!name.empty() && name.find_first_of(std::string_view(" \t\n\f\r\0/=>", 9)) == std::string::npos) return;
    ev::throwValue(hostMakeDomError("InvalidCharacterError", "'" + name + "' is not a valid attribute name."));
}

// removeAttribute(name) where the first attribute of that name is one of
// namespacedAttributes(); false where it is not.
bool removeFirstNamespaced(dom::Element* el, const std::string& name) {
    const dom::NamespacedAttribute* own = dom::firstNamespacedAttribute(el, name);
    if (!own) return false;
    const std::string ns = own->ns;
    const CustomAttributeNamespace custom(ns);
    dom::removeNamespacedAttribute(el, ns, dom::attributeLocalName(ns, name));
    runCustomElementReactions();
    return true;
}

// The state behind a receiver. Every member below reads this rather than
// closing over the pointer: one copy of each method lives on the prototype and
// serves every element, so the only way to know WHICH element is to ask the
// object the call arrived on.
HostNodeState* nodeStateOf(Value v) {
    if (!ev::isObject(v)) return nullptr;
    if (auto* st = static_cast<HostNodeState*>(nodeHostClass().unwrap(v))) {
        hostSweepTouch(st);
        return st;
    }
    // A form's and a select's wrapper stands over its handle.
    const Value handle = indexedElementHandle(v);
    return ev::isUndefined(handle) ? nullptr : static_cast<HostNodeState*>(nodeHostClass().unwrap(handle));
}

// The name of an event's handler, as an attribute and a property. SVG
// animation's are not `on` and the type.
std::string handlerName(const std::string& type) {
    if (type == "beginEvent") return "onbegin";
    if (type == "endEvent") return "onend";
    if (type == "repeatEvent") return "onrepeat";
    return "on" + type;
}

// An event handler content attribute's function (HTML §8.1.8.1, "getting
// the current value of the event handler"): the attribute's text compiled as
// the body of a function named for the attribute, in the realm of the
// element's document. Its parameter is `event`; a <body>'s onerror, the
// window's, has the five of window.onerror. Compiled on first use and again
// when the attribute is written; null, with the SyntaxError reported, when it
// does not compile, and null in a document without a window and in template
// content, where no script runs. The scope is the global one: the element, its
// form and the document are not on the handler's scope chain (bronze has no
// `with`), so a bare `submit()` in the text does not reach the form's.
std::shared_ptr<ListenerRef> attributeHandlerFor(HostNodeState* st, Value self_, const std::string& type) {
    if (!st || !st->el) return nullptr;
    const std::string name = handlerName(type);
    if (!st->el->hasAttribute(name)) return nullptr;
    // These two are handlers of the document alone.
    if (type == "readystatechange" || type == "visibilitychange") return nullptr;
    ev::Persistent self(self_);
    const std::string source = st->el->getAttribute(name);
    auto it = st->attributeHandlers.find(type);
    if (it != st->attributeHandlers.end() && it->second.first == source) return it->second.second;
    dom::Document* doc = st->el->document();
    if (!doc || !doc->hasWindow() || dom::inTemplateContent(st->el)) return nullptr;
    const CompartmentScope scope(doc);
    const std::string& tag = st->el->tagName();
    const bool ofWindow = type == "error" && (tag == "BODY" || tag == "FRAMESET");
    // An event's type may be no identifier; its handler goes without a name.
    const bool named = std::all_of(name.begin(), name.end(),
                                   [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '$'; });
    const std::string body = "return function " + (named ? name : std::string()) + "(" +
                             (ofWindow ? "event, source, lineno, colno, error" : "event") + ") {\n" + source + "\n}";
    ev::Persistent ctor(ev::globalValue("Function").value);
    ev::Persistent argBody(ev::fromUtf8(body));
    const Value args[1] = {argBody.get()};
    ev::CallResult made = ev::construct(ctor.get(), std::span<const Value>(args, 1));
    if (!made.thrown) {
        const ev::Persistent factory(made.value);
        made = ev::call(factory.get(), ev::undefined(), {});
    }
    std::shared_ptr<ListenerRef> ref;
    if (made.thrown) {
        const ev::Persistent error(made.value);
        // Kept first: the report reads window.onerror, which may be this one.
        st->attributeHandlers.insert_or_assign(type, std::make_pair(source, ref));
        reportBronzeError((tag + " " + name + " attribute").c_str(), error.get());
        return ref;
    }
    ref = std::make_shared<ListenerRef>();
    ref->fn.set(made.value);
    ref->self.set(self.get());
    ref->realm = currentHostDocument();
    st->attributeHandlers.insert_or_assign(type, std::make_pair(source, ref));
    return ref;
}

// dom's attribute handler hook (dom/event_dispatch.h): the element's
// on<type> attribute, unless script set the on<type> property, which
// replaces it.
void runAttributeHandler(dom::Element* el, dom::Event& evt) {
    ev::Persistent self(hostElementValue(el));
    HostNodeState* st = nodeStateOf(self.get());
    if (!st || st->inlineFns.count(evt.type())) return;
    // A <body>'s called for the window, whose own attribute replaces it.
    const bool atWindow = evt.currentTargetIsWindow();
    if (atWindow && (windowHandlerSet(el->document(), evt.type()) ||
                     (evt.isTrusted() && windowDispatchReads(evt.type()))))
        return;
    std::shared_ptr<ListenerRef> ref = attributeHandlerFor(st, self.get(), evt.type());
    if (!ref) return;
    const std::string origin = el->tagName() + " on" + evt.type() + " attribute";
    if (!atWindow) {
        callBronzeListener(ref->fn, ref->self, evt, origin.c_str(), listenerRealm(*ref), ListenerCall::Handler);
        return;
    }
    const CompartmentScope scope(el->document());
    const ev::Persistent window(windowProxyFor(compartmentForDocument(el->document())));
    callBronzeListener(ref->fn, window, evt, origin.c_str(), listenerRealm(*ref),
                       evt.type() == "error" ? ListenerCall::WindowError : ListenerCall::Handler);
}

// The content attribute `name` was written: its handler is compiled anew, and
// takes the place of one script set.
void handlerAttributeWritten(HostNodeState* st, const std::string& name) {
    std::string type = name.substr(2);
    if (type == "begin" || type == "end" || type == "repeat") type += "Event";
    st->attributeHandlers.erase(type);
    const auto handle = st->inlineHandles.find(type);
    if (handle == st->inlineHandles.end()) return;
    if (st->el && handle->second != 0) st->el->removeEventListener(dom::ListenerHandle{handle->second});
    st->inlineHandles.erase(handle);
    st->inlineFns.erase(type);
}

void installInlineEventHandler(ObjectBuilder& b, const char* propName, const char* eventType) {
    std::string type = eventType;
    b.accessor(
        propName,
        [type](Value self_, std::span<const Value>) {
            HostNodeState* st = nodeStateOf(self_);
            if (!st) return ev::null();
            auto it = st->inlineFns.find(type);
            if (it != st->inlineFns.end() && !ev::isUndefined(it->second->fn.get())) {
                return it->second->fn.get();
            }
            if (std::shared_ptr<ListenerRef> attr = attributeHandlerFor(st, self_, type)) return attr->fn.get();
            return ev::null();
        },
        [type](Value self_, std::span<const Value> a) {
            HostNodeState* st = nodeStateOf(self_);
            if (!st || !st->el) return ev::undefined();
            // Any object is held ([LegacyTreatNonObjectAsNull]); one that is
            // not callable hears nothing (ListenerCall::Handler).
            Value fn = argAt(a, 0);
            const bool holds = ev::isObject(fn) || ev::isFunction(fn);
            auto hIt = st->inlineHandles.find(type);
            if (hIt != st->inlineHandles.end() && hIt->second != 0) {
                // One set over another takes its place among the listeners.
                auto fIt = st->inlineFns.find(type);
                if (holds && fIt != st->inlineFns.end()) {
                    fIt->second->fn.set(fn);
                    fIt->second->self.set(self_);
                    fIt->second->realm = currentHostDocument();
                    return ev::undefined();
                }
                st->el->removeEventListener(dom::ListenerHandle{hIt->second});
                st->inlineHandles.erase(hIt);
                st->inlineFns.erase(type);
            }
            if (holds) {
                auto ref = std::make_shared<ListenerRef>();
                ref->fn.set(fn);
                ref->self.set(self_);
                ref->realm = currentHostDocument();
                std::string origin = st->el->tagName() + " inline on" + type + " listener";
                dom::ListenerHandle handle = st->el->addEventListener(
                    type,
                    [ref, origin](dom::Event& evt) {
                        callBronzeListener(ref->fn, ref->self, evt, origin.c_str(), listenerRealm(*ref),
                                           ListenerCall::Handler);
                    });
                if (handle) {
                    st->inlineHandles[type] = handle.id;
                    // insert_or_assign, not emplace: emplace KEEPS the existing
                    // value on a key collision, so any path that leaves a stale
                    // entry behind would hand the getter the previous function.
                    st->inlineFns.insert_or_assign(type, ref);
                }
            } else {
                silenceAttributeHandler(st->el, type);
            }
            return ev::undefined();
        });
}

}  // namespace

void silenceAttributeHandler(dom::Element* el, const std::string& type) {
    const std::string name = handlerName(type);
    if (!el || !el->hasAttribute(name)) return;
    if (HostNodeState* st = hostNodeStateFor(el))
        st->attributeHandlers.insert_or_assign(type,
                                               std::make_pair(el->getAttribute(name), std::shared_ptr<ListenerRef>()));
}

Value attributeHandlerValue(Value element, const std::string& type) {
    const std::shared_ptr<ListenerRef> ref = attributeHandlerFor(nodeStateOf(element), element, type);
    return ref ? ref->fn.get() : ev::null();
}

void installAttributeHandlerHook() {
    dom::setAttributeHandlerHook(&runAttributeHandler);
}

dom::Element* hostElementOf(Value v) {
    HostNodeState* st = nodeStateOf(v);
    return st ? st->el : nullptr;
}

dom::Node* hostNodeOf(Value v) {
    HostNodeState* st = nodeStateOf(v);
    return st ? st->node : nullptr;
}

Value hostNodeValue(dom::Node* node) {
    if (!node) return ev::null();
    if (node->nodeType() == dom::NodeType::Element)
        return hostElementValue(static_cast<dom::Element*>(node));

    if (node->nodeType() == dom::NodeType::Document) return hostDocumentObject(node->document());
    if (node->nodeType() == dom::NodeType::DocumentFragment && node->nodeName() == "#shadow-root")
        return hostShadowRootValue(static_cast<dom::ShadowRoot*>(node));

    HostNodeState* st = stateFor(node);
    Value existing = st->jsObj.get();
    if (!ev::isUndefined(existing)) return existing;

    Value v;
    switch (node->nodeType()) {
        case dom::NodeType::Text:
        case dom::NodeType::Comment:
            v = makeCharacterDataValue(node);
            break;
        case dom::NodeType::DocumentFragment:
            v = makeFragmentValue(node);
            break;
        case dom::NodeType::DocumentType:
            v = makeDocumentTypeValue(node);
            break;
        default:
            return ev::null();
    }
    // The make* call allocates, and allocation can grow the registry, so the
    // entry is re-fetched rather than reused across it.
    if (HostNodeState* again = stateFor(node)) again->jsObj.set(v);
    return v;
}

Value hostElementValue(dom::Element* el) {
    if (!el) return ev::null();
    HostNodeState* st = stateFor(el);
    Value existing = st->jsObj.get();
    if (!ev::isUndefined(existing)) return existing;
    // A canvas is more than an element — it owns a drawing buffer and a
    // rendering context — so dom_globals.cpp builds that one, on top of this same core.
    Value v = isCanvasTag(el->tagName()) ? makeCanvasElementValue(el)
                                         : makePlainElementValue(el);
    // makeCanvas/makePlain allocate, and allocation can grow the registry, so
    // the entry is re-fetched rather than reused across the call.
    if (HostNodeState* again = stateFor(el)) again->jsObj.set(v);
    return v;
}

// Record a wrapper built outside hostElementValue (canvas, upgraded custom
// element). Every valid element wrapper is a branded nodeHostClass handle.
void noteHostElementValue(dom::Element* el, Value v) {
    HostNodeState* st = stateFor(el);
    if (!st) return;
    if (nodeStateOf(v) != st) st->pinned = true;
    st->jsObj.set(v);
}

bool isCanvasTag(const std::string& tag) {
    return tag == "CANVAS" || tag == "canvas";
}

bool isImgTag(const std::string& tag) { return tag == "IMG" || tag == "img"; }

// Element is a real class: one prototype carrying the whole element surface,
// with every instance born on it. Before this, an element carried its own copy
// of all fifty-eight members — a thousand-element UI allocated fifty-eight
// thousand function objects to say the same fifty-eight things.
Value makeNodeHandleObject(dom::Node* node) {
    HostNodeState* st = stateFor(node);
    return nodeHostClass().make(st, stateHandleDtor(st));
}

Value makeElementHandleObject(dom::Element* el) {
    HostNodeState* st = stateFor(el);
    return elementInterfaceClass(el).make(st, stateHandleDtor(st));
}

HostNodeState* hostNodeStateOfValue(Value v) { return nodeStateOf(v); }

Value makePlainElementValue(dom::Element* el) {
    ObjectBuilder b(makeElementHandleObject(el));
    installElementCore(b, el);
    if (isImgTag(el->tagName())) primeImageFromMarkup(el);
    return indexedElementValue(el, b.get());
}

void installElementGlobals() {
    installHtmlInterfaces();
}

void installElementCore(ObjectBuilder& b, dom::Element* el) {
    b.set("nodeType", ev::fromDouble(1));
    // The DOM's name, not the engine's key: `linearGradient` for an SVG
    // element, `DIV` for an HTML one (dom::Element::domTagName).
    const std::string domName = el->domTagName();
    b.set("tagName", ev::fromUtf8(domName));
    b.set("nodeName", ev::fromUtf8(domName));

}

void decorateElementProto(ObjectBuilder& b) {
    // One per event type the ENGINE actually dispatches to an element. A name
    // that is absent reads as `undefined` and an assignment to it goes nowhere,
    // which is the failure a library hits silently — so the list tracks
    // event_dispatch.cpp rather than a chosen subset of it.
    // Touch is left out: a page takes `'ontouchstart' in el` for a touch screen.
    for (const char* type : {
             "click", "dblclick", "auxclick", "contextmenu", "wheel",
             "mousedown", "mouseup", "mousemove", "mouseover", "mouseout", "mouseenter", "mouseleave",
             "pointerdown", "pointerup", "pointermove", "pointerover", "pointerout", "pointerenter", "pointerleave",
             "pointercancel", "gotpointercapture", "lostpointercapture",
             "keydown", "keyup", "keypress", "beforeinput", "input", "change", "submit", "reset", "invalid", "select",
             "copy", "cut", "paste", "drag", "dragstart", "dragend", "dragenter", "dragover", "dragleave", "drop",
             "scroll", "scrollend", "scrollsnapchange", "scrollsnapchanging", "focus", "blur", "load", "error",
             "transitionrun", "transitionstart", "transitionend", "transitioncancel",
             "animationstart", "animationiteration", "animationend", "animationcancel",
             // <dialog>, <details> and popovers
             "close", "cancel", "toggle", "beforetoggle", "slotchange",
             // media
             "loadstart", "emptied", "loadedmetadata", "durationchange", "loadeddata", "canplay", "canplaythrough",
             "play", "playing", "waiting", "pause", "seeking", "seeked", "timeupdate", "ended", "volumechange", "ratechange",
             "cuechange",
             // SVG animation
             "beginEvent", "endEvent", "repeatEvent",
         }) {
        installInlineEventHandler(b, handlerName(type).c_str(), type);
    }

    // DOM §4.9: the namespace the parser or createElementNS gave the element
    // (XHTML for HTML elements, SVG / MathML for foreign content, null for
    // the null namespace), the local name as the element was created (case
    // kept: an SVG `linearGradient` is not `lineargradient`), and the prefix.
    b.accessor("namespaceURI",
               [](Value self_, std::span<const Value>) -> Value {
                   HostNodeState* st = nodeStateOf(self_);
                   if (!st || !st->el) return ev::undefined();
                   if (st->el->nodeType() == dom::NodeType::DocumentFragment) return ev::undefined();
                   if (st->el->ns() == dom::Element::Namespace::None) return ev::null();
                   return ev::fromUtf8(st->el->namespaceURI());
               },
               nullptr);
    b.accessor("localName",
               [](Value self_, std::span<const Value>) -> Value {
                   HostNodeState* st = nodeStateOf(self_);
                   if (!st || !st->el) return ev::undefined();
                   if (st->el->nodeType() == dom::NodeType::DocumentFragment) return ev::undefined();
                   return ev::fromUtf8(st->el->localName());
               },
               nullptr);
    b.accessor("prefix",
               [](Value self_, std::span<const Value>) -> Value {
                   HostNodeState* st = nodeStateOf(self_);
                   if (!st || !st->el) return ev::undefined();
                   if (st->el->nodeType() == dom::NodeType::DocumentFragment) return ev::undefined();
                   std::string p = st->el->prefix();
                   return p.empty() ? ev::null() : ev::fromUtf8(p);
               },
               nullptr);

    b.accessorDirect("id",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            return ev::fromUtf8(st->el ? st->el->id() : std::string()).rawBits();
        },
        [](uint64_t, uint64_t selfBits, uint32_t argc, const uint64_t* argv) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            const ev::Persistent receiver(Value::fromRawBits(selfBits));
            const std::string v = hostDomString(argc > 0 ? Value::fromRawBits(argv[0]) : ev::undefined());
            if (!st->el) return ev::undefined().rawBits();
            st->el->setId(v);
            onCustomElementAttributeChanged(st->el, "id", nullptr, v.c_str());
            return ev::undefined().rawBits();
        });
    b.accessorDirect("className",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            return ev::fromUtf8(st->el ? st->el->className() : std::string()).rawBits();
        },
        [](uint64_t, uint64_t selfBits, uint32_t argc, const uint64_t* argv) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            const ev::Persistent receiver(Value::fromRawBits(selfBits));
            const std::string v = hostDomString(argc > 0 ? Value::fromRawBits(argv[0]) : ev::undefined());
            if (st->el) st->el->setClassName(v);
            runCustomElementReactions();
            return ev::undefined().rawBits();
        });
    b.accessor("textContent",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = nodeStateOf(self_);
                   if (!st) return ev::undefined();
                   return ev::fromUtf8(st->el ? st->el->textContent() : std::string());
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = nodeStateOf(self_);
                   if (!st) return ev::undefined();
                   const ev::Persistent receiver(self_);
                   const Value v = argAt(a, 0);
                   // `textContent` is DOMString? — a NULLABLE string — so both
                   // null and undefined clear the element rather than writing
                   // their names into it.
                   const std::string text = ev::isObject(v) ? hostDomString(v) : hostNullableString(v);
                   if (!st->el) return ev::undefined();
                   CustomChildrenReplaced custom(st->el);
                   st->el->setTextContent(text);
                   custom.finish();
                   return ev::undefined();
               });
    b.accessor("innerHTML",
               [](Value self_, std::span<const Value>) {
                   HostNodeState* st = nodeStateOf(self_);
                   if (!st) return ev::undefined();
                   return ev::fromUtf8(st->el ? st->el->innerHTML() : std::string());
               },
               [](Value self_, std::span<const Value> a) {
                   HostNodeState* st = nodeStateOf(self_);
                   if (!st) return ev::undefined();
                   const ev::Persistent receiver(self_);
                   // [LegacyNullToEmptyString], like textContent above.
                   const std::string html = trustedSinkTextOrEmpty(argAt(a, 0), TrustedKind::Html, "Element innerHTML");
                   if (!st->el) return ev::undefined();
                   CustomChildrenReplaced custom(st->el);
                   st->el->setInnerHTML(html);
                   custom.finish();
                   return ev::undefined();
               });

    // ---- style, classList, dataset proxies --------------------------------
    decorateElementStyle(b);
    decorateElementDataset(b);

    // ---- attributes -------------------------------------------------------
    b.def("setAttribute", 2, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st) return ev::undefined();
        if (!st->el) return ev::undefined();
        const ev::Persistent receiver(self_);
        if (a.size() < 2) return ev::throwTypeError("setAttribute: 2 arguments required");
        const std::string name = attributeNameArg(st->el, a[0]);
        requireAttributeName(name);
        std::string val = trustedAttributeText(st->el, name, argAt(a, 1));
        if (!st->el) return ev::undefined();  // the value's toString may have run script
        if (const auto* own = dom::firstNamespacedAttribute(st->el, name)) {
            const std::string ns = own->ns;
            const CustomAttributeNamespace custom(ns);
            dom::setNamespacedAttribute(st->el, ns, name, val);
            runCustomElementReactions();
            return ev::undefined();
        }
        std::string oldVal;
        bool had = st->el->hasAttribute(name);
        if (had) oldVal = st->el->getAttribute(name);
        if (name != "src" || !setMediaSource(st->el, val)) st->el->setAttribute(name, val);
        if (name.size() > 2 && name[0] == 'o' && name[1] == 'n') handlerAttributeWritten(st, name);
        onCustomElementAttributeChanged(st->el, name, had ? oldVal.c_str() : nullptr, val.c_str());
        return ev::undefined();
    });
    b.def("getAttribute", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st) return ev::undefined();
        if (!st->el || a.empty()) return ev::null();
        const std::string name = attributeNameArg(st->el, a[0]);
        if (const auto* own = dom::firstNamespacedAttribute(st->el, name)) return ev::fromUtf8(own->value);
        if (!st->el->hasAttribute(name)) return ev::null();
        return ev::fromUtf8(st->el->getAttribute(name));
    });
    b.def("hasAttribute", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st) return ev::undefined();
        if (!st->el || a.empty()) return ev::fromBool(false);
        const std::string name = attributeNameArg(st->el, a[0]);
        return ev::fromBool(st->el->hasAttribute(name) || dom::firstNamespacedAttribute(st->el, name));
    });
    b.def("removeAttribute", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st) return ev::undefined();
        if (st->el && !a.empty()) {
            const std::string name = attributeNameArg(st->el, a[0]);
            if (removeFirstNamespaced(st->el, name)) return ev::undefined();
            if (st->el->hasAttribute(name)) {
                std::string oldVal = st->el->getAttribute(name);
                st->el->removeAttribute(name);
                onCustomElementAttributeChanged(st->el, name, oldVal.c_str(), nullptr);
            }
        }
        return ev::undefined();
    });
    b.def("toggleAttribute", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st || !st->el || a.empty()) return ev::fromBool(false);
        const std::string name = attributeNameArg(st->el, a[0]);
        requireAttributeName(name);
        const bool had = st->el->hasAttribute(name) || dom::firstNamespacedAttribute(st->el, name);
        const bool want = a.size() >= 2 && !ev::isUndefined(a[1]) ? ev::toBool(a[1]) : !had;
        if (had == want) return ev::fromBool(want);
        if (!want && removeFirstNamespaced(st->el, name)) return ev::fromBool(false);
        if (want) {
            st->el->setAttribute(name, "");
            onCustomElementAttributeChanged(st->el, name, nullptr, "");
        } else {
            const std::string old = st->el->getAttribute(name);
            st->el->removeAttribute(name);
            onCustomElementAttributeChanged(st->el, name, old.c_str(), nullptr);
        }
        return ev::fromBool(want);
    });
    b.def("getAttributeNames", 0, [](Value self_, std::span<const Value>) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st || !st->el) return hostArrayOf(0, [](size_t) { return ev::undefined(); });
        const std::vector<dom::AttributeEntry> all = dom::allAttributes(st->el);
        return hostArrayOf(all.size(), [&all](size_t i) { return ev::fromUtf8(all[i].name); });
    });
    b.def("hasAttributes", 0, [](Value self_, std::span<const Value>) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st || !st->el) return ev::fromBool(false);
        return ev::fromBool(!st->el->attributes().empty() || st->el->hasAttribute("style") ||
                            st->el->namespacedAttributes());
    });
    // `attributes` (a NamedNodeMap of Attr nodes) is js/attr.js.

    // ---- the tree ---------------------------------------------------------
    installNodeTree(b);
    decorateElementMutate(b);
    decorateElementPopover(b);
    decorateElementNamespacedAttributes(b);

    b.accessor("children",
               [](Value self_, std::span<const Value>) {
                   return hostChildrenCollection(nodeStateOf(self_));
               },
               nullptr);
    b.accessorDirect("childElementCount",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            return ev::fromDouble(
                st->el ? static_cast<double>(st->el->children().size()) : 0.0).rawBits();
        });

    // A Document reached as some node's parent answers null: there is no
    // wrapper for it here — `document` is a global built by dom_globals.cpp,
    // not a registry entry — and null is what the web answers for
    // parentElement at the root anyway.
    b.accessorDirect("parentElement",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            if (!st) return ev::undefined().rawBits();
            return (st->el ? hostElementValue(st->el->parentElement())
                           : ev::null()).rawBits();
        });
    b.accessorDirect("ownerDocument",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            if (!st || !st->node) return ev::null().rawBits();
            if (dom::Document* doc = st->node->document()) {
                if (hostEngine() && doc == hostEngine()->document()) {
                    ev::GlobalValue g = ev::globalValue("document");
                    return (g.found ? g.value : ev::null()).rawBits();
                }
                return hostDocumentValue(doc).rawBits();
            }
            ev::GlobalValue g = ev::globalValue("document");
            return (g.found ? g.value : ev::null()).rawBits();
        });

    b.accessorDirect("firstElementChild",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            if (!st || !st->el) return ev::null().rawBits();
            return hostElementValue(endChildOf(st->el, false)).rawBits();
        });
    b.accessorDirect("lastElementChild",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            if (!st || !st->el) return ev::null().rawBits();
            return hostElementValue(endChildOf(st->el, true)).rawBits();
        });
    b.accessorDirect("nextElementSibling",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            return (st && st->el ? hostElementValue(siblingOf(st->el, +1)) : ev::null()).rawBits();
        });
    b.accessorDirect("previousElementSibling",
        [](uint64_t, uint64_t selfBits, uint32_t, const uint64_t*) -> uint64_t {
            HostNodeState* st = nodeStateOf(Value::fromRawBits(selfBits));
            return (st && st->el ? hostElementValue(siblingOf(st->el, -1)) : ev::null()).rawBits();
        });

    b.def("querySelector", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st) return ev::undefined();
        Value selV = argAt(a, 0);
        if (!st->el || ev::isObject(selV) || ev::isUndefined(selV)) return ev::null();
        std::string sel = ev::toUtf8(selV);
        if (!dom::Element::isValidSelector(sel)) {
            return ev::throwValue(hostMakeDomError("SyntaxError", "'" + sel + "' is not a valid selector"));
        }
        return hostElementValue(st->el->querySelector(sel));
    });
    b.def("querySelectorAll", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st) return ev::undefined();
        Value selV = argAt(a, 0);
        if (!st->el || ev::isObject(selV) || ev::isUndefined(selV)) return makeStaticNodeList({});
        std::string sel = ev::toUtf8(selV);
        if (!dom::Element::isValidSelector(sel)) {
            return ev::throwValue(hostMakeDomError("SyntaxError", "'" + sel + "' is not a valid selector"));
        }
        return makeStaticNodeList(st->el->querySelectorAll(sel));
    });
    b.def("matches", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st || !st->el || a.empty() || ev::isUndefined(a[0])) return ev::fromBool(false);
        std::string sel = ev::toUtf8(a[0]);
        if (!dom::Element::isValidSelector(sel)) {
            return ev::throwValue(hostMakeDomError("SyntaxError", "'" + sel + "' is not a valid selector"));
        }
        return ev::fromBool(st->el->matches(sel));
    });
    b.def("closest", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st || !st->el || a.empty() || ev::isUndefined(a[0])) return ev::null();
        std::string sel = ev::toUtf8(a[0]);
        if (!dom::Element::isValidSelector(sel)) {
            return ev::throwValue(hostMakeDomError("SyntaxError", "'" + sel + "' is not a valid selector"));
        }
        dom::Element* found = st->el->closest(sel);
        return found ? hostElementValue(found) : ev::null();
    });
    b.def("getElementsByTagName", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st || !st->el) return hostArrayOf(0, [](size_t) { return ev::undefined(); });
        std::string tag = a.empty() || ev::isUndefined(a[0]) ? "*" : ev::toUtf8(a[0]);
        return makeLiveHTMLCollection(st->el, st->el->document(), tag);
    });
    b.def("getElementsByTagNameNS", 2, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st || !st->el) return ev::throwTypeError("Illegal invocation");
        return makeLiveCollectionNS(st->el, st->el->document(), a);
    });
    b.def("getElementsByClassName", 1, [](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st || !st->el) return hostArrayOf(0, [](size_t) { return ev::undefined(); });
        const StateRef ref(st);
        const std::string cls = hostDomString(argAt(a, 0));
        if (!ref->el) return ev::null();
        return makeLiveHTMLCollection(ref->el, ref->el->document(), "." + cls);
    });

    // ---- geometry, scrolling & the rendered-tree serializations -----------
    decorateElementGeometry(b);

    // ---- pointer capture --------------------------------------------------
    auto pointerId = [](std::span<const Value> a) {
        return a.empty() || ev::isUndefined(a[0]) ? engine::Engine::kMousePointerId
                                                  : i32At(a, 0);
    };
    b.def("setPointerCapture", 1, [pointerId](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (st && st->el) hostEngine()->setPointerCapture(st->el, pointerId(a));
        return ev::undefined();
    });
    b.def("releasePointerCapture", 1,
          [pointerId](Value self_, std::span<const Value> a) {
              HostNodeState* st = nodeStateOf(self_);
              if (st && st->el) hostEngine()->releasePointerCapture(st->el, pointerId(a));
              return ev::undefined();
          });
    b.def("hasPointerCapture", 1, [pointerId](Value self_, std::span<const Value> a) {
        HostNodeState* st = nodeStateOf(self_);
        if (!st || !st->el) return ev::fromBool(false);
        return ev::fromBool(hostEngine()->hasPointerCapture(st->el, pointerId(a)));
    });

    // ---- interaction, form controls & shadow DOM ------------------------
    decorateElementInteraction(b);
    decorateElementForms(b);
    decorateElementShadow(b);
}

}  // namespace bro::bronze_host
