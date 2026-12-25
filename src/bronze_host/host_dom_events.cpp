// Events between the engine's DOM and a bronze-compiled app: listener
// registration, the compartment invocation seam, EventTarget bindings, and
// programmatic dispatch. The event object is host_dom_events_object.cpp.
//
// THE SEAM, and why there is no second dispatch here. A listener is held
// natively, on its target's list, and the engine's dispatch (dom/
// event_dispatch.cpp) walks the event path with capture / at-target / bubble
// phases and shadow retargeting. A compiled listener is a native listener: it
// fires in the same walk, in registration order, with the same phases. So
// input dispatch reaches a compiled handler naturally.

#include "bronze_host/host_dom_events_internal.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_event_classes.h"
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
#include "dom/shadow_root.h"
#include "embed/embed_events.h"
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
// Registrations
// ---------------------------------------------------------------------------

enum class TargetKind : uint8_t { Element, Root, Node, Document, Window };

// Where a target's registrations are kept: under its node or its document. A
// shadow root's are its host's, whose lifetime and sweep group it shares.
struct TargetKey {
    dom::Node* node = nullptr;
    dom::Document* doc = nullptr;
    TargetKind kind = TargetKind::Node;
    const void* key() const { return node ? static_cast<const void*>(node) : static_cast<const void*>(doc); }
};

TargetKey keyOf(const EventTargetRef& t) {
    if (t.el) return {t.el, nullptr, TargetKind::Element};
    if (t.root) return {t.root->host(), nullptr, TargetKind::Root};
    if (t.doc) return {nullptr, t.doc, TargetKind::Document};
    if (t.window) return {nullptr, t.window, TargetKind::Window};
    return {t.node, nullptr, TargetKind::Node};
}

// What removeEventListener needs to find the engine handle again, given the
// (type, function) pair the program passes.
//
// The function and receiver live in a ListenerRef shared with the engine-side
// closure, not in Persistents captured by it: the detached-tree sweep takes
// them off the roots while it asks whether the tree is still reachable, and a
// copy captured in a closure would be a root nobody could take back.
struct Registration {
    std::string type;
    std::shared_ptr<ListenerRef> ref;
    dom::ListenerHandle handle;
    bool capture = false;
    TargetKind kind = TargetKind::Node;
};

// Process-lived and never freed, the same convention the rest of this layer's
// state follows. A node's entries go when it is freed (clearNodeListeners,
// from the registry's node-freed hook), so a key never outlives its node.
struct TargetEntry {
    dom::Node* node = nullptr;
    dom::Document* doc = nullptr;
    std::vector<Registration> list;
};
using Registrations = std::unordered_map<const void*, TargetEntry>;

Registrations& registrations() {
    static auto* map = new Registrations();
    return *map;
}

void dropRefs(TargetEntry& entry) {
    for (Registration& r : entry.list) {
        if (r.ref) {
            r.ref->fn.set(ev::undefined());
            r.ref->self.set(ev::undefined());
        }
        if (r.kind == TargetKind::Node) dom::dropNodeListeners(entry.node);
    }
}

dom::ListenerHandle addNative(const EventTargetRef& t, const std::string& type, dom::EventCallback cb,
                              const dom::ListenerOptions& opts) {
    if (t.el) {
        const dom::ListenerHandle h = t.el->addEventListener(type, std::move(cb), opts);
        if (h) t.el->addJsListener(type);
        return h;
    }
    if (t.root) return t.root->addEventListener(type, std::move(cb), opts);
    if (t.doc) return t.doc->documentListeners().add(type, std::move(cb), opts);
    if (t.window) return t.window->windowListeners().add(type, std::move(cb), opts);
    return dom::ensureNodeListeners(t.node).add(type, std::move(cb), opts);
}

void removeNative(const TargetEntry& at, const Registration& r) {
    switch (r.kind) {
        case TargetKind::Element:
            static_cast<dom::Element*>(at.node)->removeEventListener(r.handle);
            break;
        case TargetKind::Root:
            if (dom::ShadowRoot* sr = static_cast<dom::Element*>(at.node)->shadowRoot())
                sr->removeEventListener(r.handle);
            break;
        case TargetKind::Node:
            if (dom::NativeListenerList* list = dom::nodeListeners(at.node)) list->remove(r.handle);
            break;
        case TargetKind::Document:
            if (dom::Document::isLiveDocument(at.doc)) at.doc->documentListeners().remove(r.handle);
            break;
        case TargetKind::Window:
            if (dom::Document::isLiveDocument(at.doc)) at.doc->windowListeners().remove(r.handle);
            break;
    }
}

// Take out the first registration under `key` that `is` answers true for.
template <typename Is>
void removeRegistration(const void* key, bool native, Is&& is) {
    auto& map = registrations();
    auto found = map.find(key);
    if (found == map.end()) return;
    TargetEntry& entry = found->second;
    for (auto it = entry.list.begin(); it != entry.list.end(); ++it) {
        if (!is(*it)) continue;
        if (native) removeNative(entry, *it);
        if (it->kind == TargetKind::Element) static_cast<dom::Element*>(entry.node)->removeJsListener(it->type);
        entry.list.erase(it);
        break;
    }
    if (entry.list.empty()) map.erase(found);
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

// The listener calls running, innermost last, with the object each was given.
struct ActiveCall {
    const dom::Event* event = nullptr;
    const ev::Persistent* object = nullptr;
};

std::vector<ActiveCall>& activeCalls() {
    static auto* calls = new std::vector<ActiveCall>();
    return *calls;
}

// The target a node's wrapper stands for: the shared form of the trio, which
// reads the receiver, so ONE function object serves every node and two
// elements' `addEventListener` are the same value.
EventTargetRef targetOfReceiver(Value self) {
    EventTargetRef t;
    HostNodeState* st = hostNodeStateOfValue(self);
    if (!st) return t;
    if (st->el) t.el = st->el;
    else if (st->shadowRoot) t.root = st->shadowRoot;
    else t.node = st->node;
    return t;
}

// ---------------------------------------------------------------------------
// addEventListener's options
// ---------------------------------------------------------------------------

struct AddOptions {
    dom::ListenerOptions native;
    bool passiveGiven = false;
    ev::Persistent signal;  // undefined without one
};

bool captureOption(Value optV) {
    return ev::isObject(optV) ? ev::toBool(ev::getProperty(optV, "capture")) : ev::toBool(optV);
}

void readAddOptions(Value optV, AddOptions& out) {
    ev::Persistent opts(optV);
    out.native.capture = captureOption(optV);
    if (!ev::isObject(opts.get())) return;
    out.native.once = ev::toBool(ev::getProperty(opts.get(), "once"));
    const Value passive = ev::getProperty(opts.get(), "passive");
    out.passiveGiven = !ev::isUndefined(passive);
    out.native.passive = ev::toBool(passive);
    out.signal.set(ev::getProperty(opts.get(), "signal"));
    if (ev::isUndefined(out.signal.get())) return;
    ev::GlobalValue cls = ev::globalValue("AbortSignal");
    const Value proto = cls.found && ev::isObject(cls.value) ? ev::getProperty(cls.value, "prototype")
                                                             : ev::undefined();
    bool isSignal = false;
    if (ev::isObject(out.signal.get()) && ev::isObject(proto)) {
        for (Value p = ev::getPrototype(out.signal.get()); ev::isObject(p) && !isSignal; p = ev::getPrototype(p))
            isSignal = ev::toBits(p) == ev::toBits(proto);
    }
    if (!isSignal) ev::throwTypeError("addEventListener: member signal is not of type AbortSignal.");
}

// Passive unless said otherwise, for the events a scroll waits on, on the
// targets every scroll passes (DOM "default passive value").
bool passiveByDefault(const std::string& type, const EventTargetRef& t) {
    if (type != "touchstart" && type != "touchmove" && type != "wheel" && type != "mousewheel") return false;
    if (t.window || t.doc) return true;
    dom::Document* doc = t.el ? t.el->document() : nullptr;
    return doc && (t.el == doc->documentElement() || t.el == doc->body());
}

std::string typeArgument(Value v) { return ev::isString(v) ? ev::toUtf8(v) : hostDomString(v); }

Value addListener(const EventTargetSource& source, const std::string& what, Value thisValue,
                  std::span<const Value> a) {
    // thisValue is current at entry only; root it before anything below
    // allocates (embed.h's NativeFn contract).
    ev::Persistent self(thisValue);
    if (ev::isUndefined(argAt(a, 0)) && ev::isUndefined(argAt(a, 1)))
        return ev::throwTypeError(what + ".addEventListener: 2 arguments required");
    const std::string type = typeArgument(argAt(a, 0));
    const bool none = ev::isNull(argAt(a, 1)) || ev::isUndefined(argAt(a, 1));
    // A function, or an EventListener object (its handleEvent is called).
    if (!none && !ev::isObject(argAt(a, 1)))
        return ev::throwTypeError(what + ".addEventListener: listener must be a function or an object");
    AddOptions opts;
    readAddOptions(argAt(a, 2), opts);
    if (ev::isObject(opts.signal.get()) && ev::toBool(ev::getProperty(opts.signal.get(), "aborted")))
        return ev::undefined();
    if (none) return ev::undefined();
    if (type.rfind("gamepad", 0) == 0) {
        if (auto* eng = hostEngine()) eng->gameInput().useGamepads();
    }

    const EventTargetRef target = source(self.get());
    const TargetKey at = keyOf(target);
    // The registration says so rather than vanishing: a listener the program
    // believes is attached, on a target that does not exist, is a failure
    // nothing would show.
    if (!target || !at.key()) return ev::throwError(what + ".addEventListener: the target does not exist");
    if (!opts.passiveGiven) opts.native.passive = passiveByDefault(type, target);

    // A repeat (type, listener, capture) triple is a no-op on the web; the
    // engine's native list has no such rule of its own, so it is applied here.
    auto& entries = registrations();
    if (auto found = entries.find(at.key()); found != entries.end()) {
        for (const Registration& r : found->second.list) {
            if (r.kind == at.kind && r.capture == opts.native.capture && r.type == type &&
                ev::toBits(r.ref->fn.get()) == ev::toBits(argAt(a, 1)))
                return ev::undefined();
        }
    }

    auto ref = std::make_shared<ListenerRef>();
    ref->fn.set(argAt(a, 1));
    ref->self.set(target.window && !ev::isObject(self.get()) ? ev::globalValue("window").value : self.get());
    // A window's listeners run in the window's realm.
    ref->realm = target.window ? target.window : currentHostDocument();
    const std::string origin = (target.el ? target.el->tagName() : what) + " " + type + " listener";
    auto callback = [ref, origin, at, once = opts.native.once](dom::Event& evt) {
        // The target's demoted group, if any, comes back first.
        if (at.node) hostSweepTouchNode(at.node);
        else hostSweepTouchDocument(at.doc);
        // Rooted here: the once-removal below may drop the last registration
        // that shares this ListenerRef's roots.
        ev::Persistent fn(ref->fn.get());
        ev::Persistent thisObj(ref->self.get());
        if (once) {
            removeRegistration(at.key(), /*native=*/false,
                               [&ref](const Registration& r) { return r.ref == ref; });
        }
        if (!ev::isObject(fn.get())) return;
        callBronzeListener(fn, thisObj, evt, origin.c_str(), listenerRealm(*ref));
    };
    const dom::ListenerHandle handle = addNative(target, type, std::move(callback), opts.native);
    if (!handle) return ev::throwError(what + ".addEventListener: the engine refused the registration");
    TargetEntry& entry = entries[at.key()];
    entry.node = at.node;
    entry.doc = at.doc;
    entry.list.push_back({type, ref, handle, opts.native.capture, at.kind});

    if (ev::isObject(opts.signal.get())) {
        // The signal keeps the listener no more alive than the registration
        // does.
        std::weak_ptr<ListenerRef> weak = ref;
        ev::Persistent onAbort(ev::makeFunction(
            [weak, key = at.key()](Value, std::span<const Value>) -> Value {
                if (const auto held = weak.lock()) {
                    removeRegistration(key, /*native=*/true,
                                       [&held](const Registration& r) { return r.ref == held; });
                }
                return ev::undefined();
            },
            0));
        ev::Persistent abortType(ev::fromUtf8("abort"));
        ev::Persistent add(ev::getProperty(opts.signal.get(), "addEventListener"));
        const Value args[2] = {abortType.get(), onAbort.get()};
        ev::call(add.get(), opts.signal.get(), std::span<const Value>(args, 2));
    }
    return ev::undefined();
}

Value removeListener(const EventTargetSource& source, Value thisValue, std::span<const Value> a) {
    ev::Persistent self(thisValue);
    const std::string type = typeArgument(argAt(a, 0));
    const bool capture = captureOption(argAt(a, 2));
    const TargetKey at = keyOf(source(self.get()));
    // Identity by a compare of two CURRENT addresses with no allocation
    // between them — the one moment raw bits are a valid identity for heap
    // values. The listener is read from its argument slot after everything
    // that may allocate.
    const uint64_t fn = ev::toBits(argAt(a, 1));
    removeRegistration(at.key(), /*native=*/true, [&](const Registration& r) {
        return r.kind == at.kind && r.capture == capture && r.type == type && ev::toBits(r.ref->fn.get()) == fn;
    });
    return ev::undefined();
}

}  // namespace

// ---------------------------------------------------------------------------
// Lifetime
// ---------------------------------------------------------------------------

void clearNodeListeners(dom::Node* node) {
    auto& map = registrations();
    auto it = map.find(node);
    if (it != map.end()) {
        dropRefs(it->second);
        map.erase(it);
    }
}

void clearElementListenersForDocument(dom::Document* doc) {
    if (!doc) return;
    auto& map = registrations();
    for (auto it = map.begin(); it != map.end();) {
        const TargetEntry& e = it->second;
        if (e.doc == doc || (e.node && e.node->document() == doc)) {
            dropRefs(it->second);
            it = map.erase(it);
        } else {
            ++it;
        }
    }
}

void clearAllElementListeners() {
    auto& map = registrations();
    for (auto& [key, entry] : map) dropRefs(entry);
    map.clear();
}

void clearWindowListeners() {
    auto& map = registrations();
    for (auto it = map.begin(); it != map.end();) {
        TargetEntry& entry = it->second;
        std::erase_if(entry.list, [&entry](const Registration& r) {
            if (r.kind != TargetKind::Window) return false;
            removeNative(entry, r);
            return true;
        });
        if (entry.list.empty()) it = map.erase(it);
        else ++it;
    }
}

void eraseDocumentListeners(dom::Document* doc) {
    auto& map = registrations();
    const auto it = map.find(doc);
    if (it == map.end()) return;
    for (const Registration& r : it->second.list) removeNative(it->second, r);
    map.erase(it);
}

void forEachListenerRef(dom::Node* node,const std::function<void(const std::shared_ptr<ListenerRef>&)>& fn) {
    if (!node) return;
    auto& map = registrations();
    auto it = map.find(node);
    if (it != map.end()) {
        for (const Registration& r : it->second.list) fn(r.ref);
    }
    if (HostNodeState* st = hostNodeStateIfAny(node)) {
        for (const auto& [type, ref] : st->inlineFns) fn(ref);
        for (const auto& [type, ah] : st->attributeHandlers) {
            if (ah.second) fn(ah.second);
        }
    }
}

void forEachDocumentListenerRef(dom::Document* doc,
                                const std::function<void(const std::shared_ptr<ListenerRef>&)>& fn) {
    auto& map = registrations();
    auto it = map.find(doc);
    if (it == map.end()) return;
    for (const Registration& r : it->second.list) fn(r.ref);
}

// ---------------------------------------------------------------------------
// Calling a listener
// ---------------------------------------------------------------------------

dom::Document* listenerRealm(const ListenerRef& ref) {
    return ref.realm && dom::Document::isLiveDocument(ref.realm) ? ref.realm : nullptr;
}

Value hostCurrentWindowEvent() {
    const CurrentEvent& cur = currentEvent();
    return cur.compartment == currentCompartmentId() ? cur.value.get() : ev::undefined();
}

static bool isErrorEvent(const ev::Persistent& event) {
    const ev::GlobalValue cls = ev::globalValue("ErrorEvent");
    if (!cls.found || !ev::isFunction(cls.value)) return false;
    const uint64_t proto = ev::toBits(ev::getProperty(cls.value, "prototype"));
    for (Value p = ev::getPrototype(event.get()); ev::isObject(p); p = ev::getPrototype(p))
        if (ev::toBits(p) == proto) return true;
    return false;
}

static ev::CallResult callWithError(const ev::Persistent& fn, const ev::Persistent& self, const ev::Persistent& event) {
    const ev::Persistent message(ev::getProperty(event.get(), "message"));
    const ev::Persistent file(ev::getProperty(event.get(), "filename"));
    const ev::Persistent line(ev::getProperty(event.get(), "lineno"));
    const ev::Persistent column(ev::getProperty(event.get(), "colno"));
    const ev::Persistent error(ev::getProperty(event.get(), "error"));
    const Value args[5] = {message.get(), file.get(), line.get(), column.get(), error.get()};
    return ev::call(fn.get(), self.get(), std::span<const Value>(args, 5));
}

static void callListenerInCompartment(const ev::Persistent& fn, const ev::Persistent& thisObj, dom::Event& evt,
                                      const char* origin, ListenerCall how) {
    const bool callable = ev::isFunction(fn.get());
    if (how != ListenerCall::Listener && !callable) return;
    if (!evt.hostObject()) evt.setHostObject(std::make_shared<dom_events_detail::JsEvent>());
    // Every host object is this file's (dom::EventHostObject has no other).
    auto* js = static_cast<dom_events_detail::JsEvent*>(evt.hostObject());
    ev::Persistent evtObj(js->enter(evt));
    // window.event for the call, and the one before it again afterwards (a
    // listener may dispatch another event).
    CurrentEvent& cur = currentEvent();
    const uint64_t savedCompartment = cur.compartment;
    ev::Persistent savedEvent(cur.value.get());
    cur.compartment = currentCompartmentId();
    cur.value.set(evt.currentTargetInShadowTree() ? ev::undefined() : evtObj.get());
    activeCalls().push_back({&evt, &evtObj});
    // An EventListener object (DOM "inner invoke"): its handleEvent, read at
    // each call, with the object as `this`; a function is called with the
    // current target as `this`.
    ev::CallResult r;
    const bool withError = how == ListenerCall::WindowError && isErrorEvent(evtObj);
    if (withError) {
        r = callWithError(fn, thisObj, evtObj);
    } else if (callable) {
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
    activeCalls().pop_back();
    js->leave(evt);
    if (!r.thrown) {
        // (onerror's answer is the other way round.)
        if (how != ListenerCall::Listener && ev::isBool(r.value) && ev::toBool(r.value) == withError)
            evt.preventDefault();
    } else {
        // Report and keep going — one broken listener must not silence the
        // ones registered after it. The page's `error` handler sees this
        // event as window.event.
        ev::Persistent thrown(r.value);
        reportBronzeError(origin, thrown.get());
    }
    cur.compartment = savedCompartment;
    cur.value.set(savedEvent.get());
}

void callBronzeListener(const ev::Persistent& fn, const ev::Persistent& thisObj,
                        dom::Event& evt, const char* origin,
                        dom::Document* docOverride, ListenerCall how) {
    // A listener on a demoted tree has its function in the sweep's group;
    // the group comes back before `fn` is read.
    // A shadow root's listeners are its host's (registered under it).
    dom::Node* current = evt.currentTarget();
    if (!current && evt.currentTargetRoot()) current = evt.currentTargetRoot()->host();
    if (!current) current = evt.currentTargetNode();
    if (current) hostSweepTouchNode(current);
    dom::Document* targetDoc = docOverride;
    if (!targetDoc) targetDoc = current ? current->document() : evt.currentTargetDocument();

    // The event object, the call and the report of what it throws, all in
    // the compartment of the document the event is dispatched in: an element
    // belongs to its document's compartment, and so do its listeners. A
    // compartment torn down since hears nothing. A sync entry: the dispatch
    // reads what the listener did, so it runs to its end before this returns
    // (or the app is stopped), and may capture by reference.
    runEntry(targetDoc ? compartmentForDocument(targetDoc) : currentCompartment(), EntryKind::Sync,
             [&] { callListenerInCompartment(fn, thisObj, evt, origin, how); });
}

void installEventHooks() {
    ev::EventHostHooks hooks;
    hooks.now = [] { return hostClockMs(); };
    hooks.report = [](Value thrown) {
        if (!hostEngine()) return false;
        reportBronzeError("event", thrown);
        return true;
    };
    hooks.swapCurrent = [](Value event) {
        ev::Persistent before(hostCurrentWindowEvent());
        CurrentEvent& cur = currentEvent();
        cur.compartment = currentCompartmentId();
        cur.value.set(event);
        return before.get();
    };
    hooks.composedPath = [](Value event) {
        const auto& calls = activeCalls();
        for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
            if (ev::toBits(it->object->get()) == ev::toBits(event))
                return dom_events_detail::composedPathValue(*it->event);
        }
        return ev::undefined();
    };
    ev::setEventHostHooks(hooks);
}

// ---------------------------------------------------------------------------
// The EventTarget trio, and dispatch
// ---------------------------------------------------------------------------

void installEventTarget(ObjectBuilder& b, EventTargetSource source, const char* what) {
    const std::string name = what;
    if (!source) source = &targetOfReceiver;
    b.def("addEventListener", 2, [source, name](Value self, std::span<const Value> a) {
        return addListener(source, name, self, a);
    });
    b.def("removeEventListener", 2, [source](Value self, std::span<const Value> a) {
        return removeListener(source, self, a);
    });
    b.def("dispatchEvent", 1, [source, name](Value self, std::span<const Value> a) {
        return hostDispatchEvent(source(self), name.c_str(), argAt(a, 0));
    });
}

Value hostDispatchEvent(const EventTargetRef& target, const char* what, Value desc, bool trusted) {
    using namespace ev::EventFlag;
    // Rooted first: readEventSpec reads properties, which allocates.
    ev::Persistent descRoot(desc);
    const bool real = ev::isEvent(desc);
    if (real && (ev::eventFlags(desc) & (Dispatching | Uninitialized))) {
        return ev::throwValue(hostMakeDomError(
            "InvalidStateError", std::string(what) + ".dispatchEvent: the event is being dispatched already, or "
                                                     "is not initialized"));
    }
    EventSpec spec;
    readEventSpec(descRoot.get(), what, spec);
    if (trusted) spec.isTrusted = true;
    if (!target) return ev::throwError(std::string(what) + ".dispatchEvent: no target to dispatch at");
    if (real) ev::setEventFlags(descRoot.get(), Trusted, trusted);

    const bool notPrevented = dispatchEventSpec(spec, [&target, &descRoot, real](dom::Event& evt) {
        dom::Node* related = nullptr;
        if (real) {
            const uint32_t flags = ev::eventFlags(descRoot.get());
            if (flags & Canceled) evt.preventDefault();
            if (flags & StoppedNow) evt.stopImmediatePropagation();
            else if (flags & Stopped) evt.stopPropagation();
            const bool sourced = hasEventSource(descRoot.get());
            related = hostNodeOf(ev::getProperty(descRoot.get(), sourced ? "source" : "relatedTarget"));
            if (sourced) evt.setSource(related);
            else evt.setRelatedNode(related);
        }
        // Listeners on the path receive the caller's own object.
        evt.setHostObject(std::make_shared<dom_events_detail::JsEvent>(descRoot.get(), related));
        if (target.doc) {
            dom::dispatchDocumentEvent(target.doc, evt);
        } else if (target.window) {
            dom::dispatchWindowEvent(target.window, evt);
        } else {
            dom::Node* node = target.el ? target.el : target.root ? target.root : target.node;
            // A click runs its target's activation behaviour (DOM 2.9), as a
            // real one does: a dispatched click ticks a checkbox, follows a
            // link, submits a form.
            auto* click = evt.type() == "click" ? dynamic_cast<dom::MouseEvent*>(&evt) : nullptr;
            if (click) engine::dispatchActivatingClick(node, *click);
            else dom::dispatchDomEventAtNode(node, evt);
        }
    });
    return ev::fromBool(notPrevented);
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
    EventTargetRef target;
    target.window = doc;
    return hostDispatchEvent(target, "window", desc, trusted);
}

}  // namespace bro::bronze_host
