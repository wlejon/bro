// Events between the engine's DOM and a bronze-compiled app: listener
// registration, the compartment invocation seam, EventTarget bindings, and
// programmatic dispatch. Event object marshaling lives in
// host_dom_events_object.cpp.
//
// THE SEAM, and why there is no second dispatch here. The DOM listener
// registration is held natively on dom::Element, and dom::dispatchDomEvent
// walks the event path with capture / at-target / bubble phases and shadow
// retargeting. A compiled listener is a native listener: it fires in the same
// walk, in registration order, with the same phases. So input dispatch reaches
// a compiled handler naturally.

#include "bronze_host/host_dom_events_internal.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_event_spec.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/event_target.h"
#include "dom/node_handle.h"
#include "dom/shadow_root.h"
#include "engine/element_activation.h"
#include "engine/engine.h"
#include "engine/game_input.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

// ---------------------------------------------------------------------------
// The event object a dispatchEvent() caller supplied
// ---------------------------------------------------------------------------
//
// A stack, not a slot: a listener may dispatch another event from inside this
// one, and each level has its own object. Entries are pushed for the duration
// of one dom::dispatchDomEvent walk and matched by the dom::Event's address,
// which is unique for as long as the walk owns it.
struct ProvidedEvent {
    dom::Event* ev = nullptr;
    ev::Persistent obj;
};

std::vector<ProvidedEvent>& providedEvents() {
    static auto* list = new std::vector<ProvidedEvent>();
    return *list;
}

Value providedEventObjectFor(dom::Event& e) {
    auto& list = providedEvents();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if (it->ev == &e) return it->obj.get();
    }
    return ev::undefined();
}

// Pushes on construction, pops on scope exit — including when a listener
// throws its way out, which is why this is a guard and not two calls.
struct ProvidedEventScope {
    explicit ProvidedEventScope(dom::Event& e, Value obj) {
        providedEvents().push_back({&e, ev::Persistent(obj)});
    }
    ~ProvidedEventScope() { providedEvents().pop_back(); }
};

// ---------------------------------------------------------------------------
// Registrations
// ---------------------------------------------------------------------------

// What removeEventListener needs to find the engine handle again, given the
// (type, function) pair the program passes, keyed by element. Process-lived
// and never freed, the same convention the rest of this layer's state follows.
// An element's entries go when the element is freed (clearElementListeners,
// from the registry's node-freed hook), so a key never outlives its node.
//
// The function and receiver live in a ListenerRef shared with the engine-side
// closure, not in Persistents captured by it: the detached-tree sweep takes
// them off the roots while it asks whether the tree is still reachable, and a
// copy captured in a closure would be a root nobody could take back.
struct ElementListener {
    std::string type;
    std::shared_ptr<ListenerRef> ref;
    dom::ListenerHandle handle;
    bool capture = false;
    bool once = false;
    // Registered on the element's shadow root (keyed by its host, whose
    // lifetime and sweep group it shares), not on the element.
    bool onRoot = false;
};

using Registrations = std::unordered_map<dom::Element*, std::vector<ElementListener>>;

Registrations& registrations() {
    static auto* map = new Registrations();
    return *map;
}

void dropRef(const std::shared_ptr<ListenerRef>& ref) {
    if (!ref) return;
    ref->fn.set(ev::undefined());
    ref->self.set(ev::undefined());
}

// The global's current event (window.event), with the compartment whose
// global it is.
struct CurrentEvent {
    uint64_t compartment = 0;
    ev::Persistent value;
};

CurrentEvent& currentEvent() {
    static auto* slot = new CurrentEvent();
    return *slot;
}

// The receiver's element, for the shared form of the trio below. An
// ElementSource captures ONE element, so a method built from it can only live
// on that element's own object — which is why these three were the last
// per-instance members an element had. Reading the receiver instead is the
// same answer without the capture, so ONE function object serves every
// element and two elements' `addEventListener` are the same value, the way
// they are on the web and the way the other fifty-eight members here already
// are.
dom::Element* elementOfReceiver(Value self) {
    HostNodeState* st = hostNodeStateOfValue(self);
    return st ? st->el : nullptr;
}

// `source` may be null, and that is the prototype form: resolve the element
// from the receiver, and name it in diagnostics by its own tag.
dom::Element* targetElement(const ElementSource& source, Value thisValue) {
    return source ? source() : elementOfReceiver(thisValue);
}

// The shadow root a ShadowRoot receiver is (the prototype form only).
dom::ShadowRoot* targetRoot(const ElementSource& source, Value thisValue) {
    if (source) return nullptr;
    HostNodeState* st = hostNodeStateOfValue(thisValue);
    return st && !st->el ? st->shadowRoot : nullptr;
}

std::string targetName(const ElementSource& source, const std::string& name,
                       dom::Element* el) {
    if (source || !el) return name;
    return el->tagName();
}

}  // namespace

void clearElementListeners(dom::Element* el) {
    if (!el) return;
    auto& map = registrations();
    auto it = map.find(el);
    if (it == map.end()) return;
    for (ElementListener& r : it->second) dropRef(r.ref);
    map.erase(it);
}

void clearElementListenersForDocument(dom::Document* doc) {
    if (!doc) return;
    auto& map = registrations();
    for (auto it = map.begin(); it != map.end(); ) {
        if (it->first && it->first->document() == doc) {
            for (ElementListener& r : it->second) dropRef(r.ref);
            it = map.erase(it);
        } else {
            ++it;
        }
    }
}

void clearAllElementListeners() {
    auto& map = registrations();
    for (auto& [el, list] : map) {
        for (ElementListener& r : list) dropRef(r.ref);
    }
    map.clear();
}

void forEachElementListenerRef(
    dom::Element* el, const std::function<void(const std::shared_ptr<ListenerRef>&)>& fn) {
    if (!el) return;
    auto& map = registrations();
    auto it = map.find(el);
    if (it != map.end()) {
        for (const ElementListener& r : it->second) fn(r.ref);
    }
    if (HostNodeState* st = hostNodeStateIfAny(el)) {
        for (const auto& [type, ref] : st->inlineFns) fn(ref);
        for (const auto& [type, ah] : st->attributeHandlers) {
            if (ah.second) fn(ah.second);
        }
    }
}

// addEventListener's third argument: `true` for capture, or an options object.
// Anything else (absent, false, a number) is the default — the same shape the
// web accepts. `passive` promises not to call preventDefault, which spares a
// browser waiting for the listener before it scrolls; nothing here waits.
dom::ListenerOptions readOptions(Value optV) {
    dom::ListenerOptions opts;
    if (ev::isObject(optV)) {
        ev::Persistent root(optV);
        Value capture = ev::getProperty(root.get(), "capture");
        opts.capture = ev::toBool(capture);
        Value once = ev::getProperty(root.get(), "once");
        opts.once = ev::toBool(once);
        ev::getProperty(root.get(), "passive");
        return opts;
    }
    opts.capture = ev::toBool(optV);
    return opts;
}

// ---------------------------------------------------------------------------
// The public seam
// ---------------------------------------------------------------------------

dom::Document* listenerRealm(const ListenerRef& ref) {
    return ref.realm && dom::Document::isLiveDocument(ref.realm) ? ref.realm : nullptr;
}

Value hostCurrentWindowEvent() {
    const CurrentEvent& cur = currentEvent();
    return cur.compartment == currentCompartmentId() ? cur.value.get() : ev::undefined();
}

static void callListenerInCompartment(const ev::Persistent& fn, const ev::Persistent& thisObj, dom::Event& evt,
                                      const char* origin) {
    auto live = std::make_shared<dom_events_detail::LiveEvent>();
    live->ev = &evt;
    // The event object is rooted for the call: buildEventValue's own
    // allocations are done, but ev::call allocates to root the arguments.
    //
    // When this dispatch started from `el.dispatchEvent(obj)`, THAT object is
    // the event — same identity for every listener on the path, and with the
    // program's own `detail` untouched.
    Value provided = providedEventObjectFor(evt);
    ev::Persistent evtObj(ev::isObject(provided)
                              ? dom_events_detail::decorateProvidedEventValue(provided, evt, live)
                              : dom_events_detail::buildEventValue(evt, live));
    // window.event for the call, and the one before it again afterwards (a
    // listener may dispatch another event).
    CurrentEvent& cur = currentEvent();
    const uint64_t savedCompartment = cur.compartment;
    ev::Persistent savedEvent(cur.value.get());
    const bool inShadowTree =
        evt.currentTargetRoot() || (evt.currentTarget() && evt.currentTarget()->containingShadowRoot());
    cur.compartment = currentCompartmentId();
    cur.value.set(inShadowTree ? ev::undefined() : evtObj.get());
    // An EventListener object (DOM "inner invoke"): its handleEvent, read at
    // each call, with the object as `this`; a function is called with the
    // current target as `this`.
    ev::CallResult r;
    if (ev::isFunction(fn.get())) {
        Value arg = evtObj.get();
        r = ev::call(fn.get(), thisObj.get(), std::span<const Value>(&arg, 1));
    } else {
        ev::CallResult got = ev::catchThrow([&] { return ev::getProperty(fn.get(), "handleEvent"); });
        if (got.thrown) {
            r = got;
        } else if (!ev::isFunction(got.value)) {
            r = ev::catchThrow([] { return ev::throwTypeError("The listener's handleEvent is not a function"); });
        } else {
            ev::Persistent handler(got.value);
            Value arg = evtObj.get();
            r = ev::call(handler.get(), fn.get(), std::span<const Value>(&arg, 1));
        }
    }
    cur.compartment = savedCompartment;
    cur.value.set(savedEvent.get());
    // Before the report, and before anything else can run: from here on the
    // dom::Event may be destroyed at any point and the object must not reach
    // it. A listener that stashed the object gets the named refusal instead.
    live->ev = nullptr;
    ev::Persistent thrown(r.thrown ? r.value : ev::undefined());

    // Report and keep going — one broken listener must not silence the ones
    // registered after it, which is what the rAF and window paths do too.
    if (r.thrown) reportBronzeError(origin, thrown.get());
}

void callBronzeListener(const ev::Persistent& fn, const ev::Persistent& thisObj,
                        dom::Event& evt, const char* origin,
                        dom::Document* docOverride) {
    // A listener on a demoted tree has its function in the sweep's group;
    // the group comes back before `fn` is read.
    // A shadow root's listeners are its host's (registered under it).
    dom::Element* current = evt.currentTarget();
    if (!current && evt.currentTargetRoot()) current = evt.currentTargetRoot()->host();
    if (current) hostSweepTouchNode(current);
    dom::Document* targetDoc = docOverride;
    if (!targetDoc) {
        if (evt.target()) targetDoc = evt.target()->document();
        else if (evt.targetRoot() && evt.targetRoot()->host()) targetDoc = evt.targetRoot()->host()->document();
        else if (current) targetDoc = current->document();
    }

    // The event object, the call and the report of what it throws, all in
    // the compartment of the document the event is dispatched in: an element
    // belongs to its document's compartment, and so do its listeners. A
    // compartment torn down since hears nothing. A sync entry: the dispatch
    // reads what the listener did, so it runs to its end before this returns
    // (or the app is stopped), and may capture by reference.
    runEntry(targetDoc ? compartmentForDocument(targetDoc) : currentCompartment(), EntryKind::Sync,
             [&] { callListenerInCompartment(fn, thisObj, evt, origin); });
}

void installElementEventTarget(ObjectBuilder& b, ElementSource source,
                               const char* what) {
    std::string name = what;

    b.def("addEventListener", 3, [source, name](Value thisValue,
                                                std::span<const Value> a) {
        // thisValue is current at entry only; root it before anything below
        // allocates (embed.h's NativeFn contract).
        auto ref = std::make_shared<ListenerRef>();
        ref->self.set(thisValue);
        ref->realm = currentHostDocument();
        dom::ShadowRoot* root = targetRoot(source, ref->self.get());
        dom::Element* el = root ? root->host() : targetElement(source, ref->self.get());
        const std::string who = root ? std::string("ShadowRoot") : targetName(source, name, el);
        Value typeV = argAt(a, 0);
        Value fn = argAt(a, 1);
        if (ev::isObject(typeV) || ev::isUndefined(typeV)) {
            return ev::throwTypeError(who + ".addEventListener: type must be a string");
        }
        // A null listener is no registration (DOM addEventListener step 2).
        if (ev::isNull(fn) || ev::isUndefined(fn)) return ev::undefined();
        // A function, or an EventListener object (its handleEvent is called).
        if (!ev::isObject(fn)) {
            return ev::throwTypeError(who +
                                      ".addEventListener: listener must be a function or an object");
        }
        ref->fn.set(fn);
        // The type string first: readOptions reads properties, which may
        // allocate, and `typeV` is a plain copy (the `a` slots themselves
        // are what the collector updates).
        std::string type = ev::toUtf8(argAt(a, 0));
        dom::ListenerOptions opts = readOptions(argAt(a, 2));
        if (type.rfind("gamepad", 0) == 0) {
            if (auto* eng = hostEngine()) eng->gameInput().useGamepads();
        }

        if (!el) {
            // The registration says so rather than vanishing: a listener the
            // program believes is attached, on a target that does not exist,
            // is the failure this whole file is here to end.
            return ev::throwError(who +
                                  ".addEventListener: the element does not exist yet");
        }

        // A repeat (type, listener, capture) triple is a no-op on the web; the engine's
        // native list has no such rule of its own, so it is applied here.
        auto& mine = registrations()[el];
        for (const ElementListener& r : mine) {
            if (r.type == type && r.capture == opts.capture && r.onRoot == (root != nullptr) &&
                ev::toBits(r.ref->fn.get()) == ev::toBits(ref->fn.get())) {
                return ev::undefined();
            }
        }

        std::string origin = who + " " + type + " listener";
        bool isOnce = opts.once;
        ListenerRef* key = ref.get();
        const bool onRoot = root != nullptr;
        auto callback =
            [ref, origin, el, type, isOnce, key, onRoot](dom::Event& evt) {
                // Rooted here: the once-removal below may drop the last
                // registration that shares this ListenerRef's roots. The
                // element's demoted group, if any, comes back first.
                hostSweepTouchNode(el);
                ev::Persistent fn(ref->fn.get());
                ev::Persistent self(ref->self.get());
                if (isOnce) {
                    if (el && !onRoot) el->removeJsListener(type);
                    auto& map = registrations();
                    auto found = map.find(el);
                    if (found != map.end()) {
                        auto& list = found->second;
                        for (auto it = list.begin(); it != list.end(); ++it) {
                            if (it->ref.get() == key) {
                                list.erase(it);
                                break;
                            }
                        }
                    }
                }
                callBronzeListener(fn, self, evt, origin.c_str(), listenerRealm(*ref));
            };
        dom::ListenerHandle handle = root ? root->addEventListener(type, std::move(callback), opts)
                                          : el->addEventListener(type, std::move(callback), opts);
        if (!handle) {
            return ev::throwError(who + ".addEventListener: the engine refused the "
                                        "registration");
        }
        if (!onRoot) el->addJsListener(type);
        registrations()[el].push_back({std::move(type), ref, handle, opts.capture, opts.once, onRoot});
        return ev::undefined();
    });

    b.def("removeEventListener", 3, [source, name](Value thisValue,
                                                   std::span<const Value> a) {
        dom::ShadowRoot* root = targetRoot(source, thisValue);
        dom::Element* el = root ? root->host() : targetElement(source, thisValue);
        Value typeV = argAt(a, 0);
        if (ev::isObject(typeV) || ev::isUndefined(typeV)) {
            return ev::throwTypeError((root ? std::string("ShadowRoot") : targetName(source, name, el)) +
                                      ".removeEventListener: type must be a string");
        }
        std::string type = ev::toUtf8(typeV);
        dom::ListenerOptions opts = readOptions(argAt(a, 2));
        auto& map = registrations();
        auto found = map.find(el);
        if (found == map.end()) return ev::undefined();
        auto& list = found->second;
        for (auto it = list.begin(); it != list.end(); ++it) {
            // Identity by a compare of two CURRENT addresses with no
            // allocation between them — the one moment raw bits are a valid
            // identity for heap values. The listener is re-read from its
            // argument slot here, after readOptions, which may allocate.
            if (it->type != type) continue;
            if (it->capture != opts.capture) continue;
            if (it->onRoot != (root != nullptr)) continue;
            if (ev::toBits(it->ref->fn.get()) != ev::toBits(argAt(a, 1))) continue;
            if (root) {
                root->removeEventListener(it->handle);
            } else if (el) {
                el->removeEventListener(it->handle);
                el->removeJsListener(type);
            }
            list.erase(it);
            break;
        }
        if (list.empty()) map.erase(found);
        return ev::undefined();
    });

    b.def("dispatchEvent", 1, [source, name](Value thisValue,
                                             std::span<const Value> a) {
        if (dom::ShadowRoot* root = targetRoot(source, thisValue)) return hostDispatchToShadowRoot(root, argAt(a, 0));
        dom::Element* el = targetElement(source, thisValue);
        const std::string who = targetName(source, name, el);
        return hostDispatchToElement([el]() { return el; }, who.c_str(), argAt(a, 0));
    });
}

Value hostDispatchToElement(ElementSource source, const char* what, Value desc) {
    // Rooted first: readEventSpec reads properties, which allocates.
    ev::Persistent descRoot(desc);
    EventSpec spec;
    if (!readEventSpec(descRoot.get(), what, spec)) return ev::undefined();
    engine::Engine* engine = hostEngine();
    dom::Element* el = source();
    if (!engine || !el) {
        return ev::throwError(std::string(what) +
                              ".dispatchEvent: no element to dispatch at");
    }
    const bool notPrevented = dispatchEventSpec(spec, [engine, el, &descRoot](dom::Event& evt) {
        // Listeners on the path receive the caller's own object, not a copy of
        // its fields — see decorateProvidedEventValue.
        {
            ProvidedEventScope scope(evt, descRoot.get());
            // A click runs its target's activation behaviour (DOM 2.9), as
            // a real one does: a dispatched click ticks a checkbox, follows a
            // link, submits a form.
            auto* click = evt.type() == "click" ? dynamic_cast<dom::MouseEvent*>(&evt) : nullptr;
            if (click) engine::dispatchActivatingClick(el, *click);
            else engine->dispatchElementEvent(el, evt);
        }
        dom_events_detail::finishProvidedEventValue(descRoot.get(), evt);
    });
    return ev::fromBool(notPrevented);
}

Value hostDispatchToShadowRoot(dom::ShadowRoot* root, Value desc) {
    ev::Persistent descRoot(desc);
    EventSpec spec;
    if (!readEventSpec(descRoot.get(), "ShadowRoot", spec)) return ev::undefined();
    if (!root || !root->host()) return ev::throwError("ShadowRoot.dispatchEvent: the root has no host");
    dom::Document* doc = root->host()->document();
    dom::NodeHandle<dom::Element> host(doc, root->host());
    return ev::fromBool(dispatchEventSpec(spec, [&host, &descRoot](dom::Event& evt) {
        {
            ProvidedEventScope scope(evt, descRoot.get());
            dom::Element* h = host.get();
            if (h && h->shadowRoot()) dom::dispatchDomEventAtRoot(h->shadowRoot(), evt);
        }
        dom_events_detail::finishProvidedEventValue(descRoot.get(), evt);
    }));
}

// The window of the realm the caller is running in: a secondary window's or an
// iframe's own document when one is current, the main document otherwise.
// Every realm shares one `window` object, so dispatching at "the" window has
// to mean this one — the main document's listeners are not a secondary
// window's.
Value hostDispatchToWindow(Value desc, bool trusted) {
    engine::Engine* engine = hostEngine();
    if (!engine) return ev::throwError("window.dispatchEvent: no engine");
    dom::Document* doc = currentHostDocument();
    return hostDispatchToWindowOf(doc ? doc : engine->document(), desc, trusted);
}

Value hostDispatchToWindowOf(dom::Document* doc, Value desc, bool trusted) {
    // Rooted first: readEventSpec reads properties, which allocates.
    ev::Persistent descRoot(desc);
    EventSpec spec;
    if (!readEventSpec(descRoot.get(), "window", spec)) return ev::undefined();
    if (trusted) spec.isTrusted = true;
    if (!doc) return ev::throwError("window.dispatchEvent: no document");
    return ev::fromBool(dispatchEventSpec(spec, [doc, &descRoot](dom::Event& evt) {
        {
            ProvidedEventScope scope(evt, descRoot.get());
            dom::dispatchWindowEvent(doc, evt);
        }
        dom_events_detail::finishProvidedEventValue(descRoot.get(), evt);
    }));
}

}  // namespace bro::bronze_host
