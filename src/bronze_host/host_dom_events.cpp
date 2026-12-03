// Events between the engine's DOM and a bronze-compiled app: the canvas and
// document listeners a compiled program registers, the event data that reaches
// them, and the dispatch it can start itself.
//
// THE SEAM, and why there is no second dispatch here. The DOM listener
// registration is held natively on dom::Element, and dom::dispatchDomEvent
// walks the event path with capture / at-target / bubble phases and shadow
// retargeting. A compiled listener is a native listener: it fires in the same
// walk, in registration order, with the same phases. So input dispatch reaches
// a compiled handler naturally.
//
// WHAT CROSSES: The listener is handed a freshly built bronze object with
// copies of the fields the event kind carries. The engine object behind `target`
// is resolved to its wrapper because identity is the whole use of a target.
//
// PROPAGATION, which needs a live event and therefore a lifetime. preventDefault
// / stopPropagation / stopImmediatePropagation must reach the dom::Event that
// dispatch is still walking with, so the event object carries a pointer to it —
// valid only while the listener is on the stack. It is cleared the instant the
// call returns, and a later call on a stored event object is a named TypeError
// rather than a write through a dangling pointer or a silent no-op.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_web_globals.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_event_spec.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_touch.h"
#include "bronze_host/host_dom_events_types.h"
#include "bronze_host/host_shadow_dom.h"

#include "engine/element_activation.h"
#include "engine/engine.h"
#include "engine/game_input.h"
#include "dom/document.h"
#include "dom/drag_data_store.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_target.h"
#include "dom/event_dispatch.h"
#include "dom/node_handle.h"
#include "dom/shadow_root.h"
#include "util/log.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::bronze_host {

// The drag data store is the engine's too: it offers it to other
// applications when a drag leaves the window.
static dom::DragDataStore& g_dragSession = dom::dragDataStore();

// ---------------------------------------------------------------------------
// Target identity
// ---------------------------------------------------------------------------

Value describeTarget(dom::Element* el) {
    if (!el) return ev::null();
    Value host = hostValueForElement(el);
    if (!ev::isUndefined(host)) return host;
    return hostElementValue(el);
}

namespace {

// The window is an event target without an Element behind it; dom::Event
// flags it, and this answers the realm's `window` object for it.
Value windowObjectValue() {
    ev::GlobalValue w = ev::globalValue("window");
    return w.found ? w.value : ev::null();
}

Value eventTargetValue(const dom::Event& e) {
    if (e.targetRoot()) return hostShadowRootValue(e.targetRoot());
    return e.targetIsWindow() ? windowObjectValue() : describeTarget(e.target());
}

Value eventCurrentTargetValue(const dom::Event& e) {
    if (e.currentTargetRoot()) return hostShadowRootValue(e.currentTargetRoot());
    return e.currentTargetIsWindow() ? windowObjectValue() : describeTarget(e.currentTarget());
}

// ---------------------------------------------------------------------------
// The live event, and the window it is live in
// ---------------------------------------------------------------------------

// One box per listener invocation, shared with the three propagation methods
// on the event object handed over. `ev` is the dispatching dom::Event while
// the listener runs and nullptr the moment it returns — so an event object the
// program squirrelled away is inert rather than dangerous.
struct LiveEvent {
    dom::Event* ev = nullptr;
};
using LiveEventPtr = std::shared_ptr<LiveEvent>;

Value staleEventThrow(const char* method) {
    return ev::throwTypeError(
        std::string("event.") + method +
        ": the event is no longer being dispatched. The event object handed to a "
        "listener is only live for the duration of that listener call.");
}

// ---------------------------------------------------------------------------
// The event object
// ---------------------------------------------------------------------------

// Every field is read off the dom::Event and copied in. The kind branches are
// dynamic_casts for the same reason js/event_dispatch.cpp's populateJsEvent
// uses them: one event hierarchy, and the carrier decides what is there to
// copy. Order of registration is fixed source order, so the object's shape is
// the same every run — bronze's inline caches key off it. ALLOCATES heavily.
// The three write-throughs. `live` is captured by value: the closures outlive
// the call that installs them (they live on the event object), and the box is
// what tells them whether the dom::Event still exists.
void installEventPropagationMethods(ObjectBuilder& b, const LiveEventPtr& live) {
    b.def("preventDefault", 0, [live](Value self_, std::span<const Value>) {
        if (!live->ev) return staleEventThrow("preventDefault");
        live->ev->preventDefault();
        ev::setProperty(self_, "defaultPrevented", ev::fromBool(true));
        return ev::undefined();
    });
    b.def("stopPropagation", 0, [live](Value, std::span<const Value>) {
        if (!live->ev) return staleEventThrow("stopPropagation");
        live->ev->stopPropagation();
        return ev::undefined();
    });
    b.def("stopImmediatePropagation", 0, [live](Value, std::span<const Value>) {
        if (!live->ev) return staleEventThrow("stopImmediatePropagation");
        live->ev->stopImmediatePropagation();
        return ev::undefined();
    });
    // The path the dispatch walks (dom::composedPath), read when called: the
    // current target decides which closed shadow trees it may see into.
    // Empty once the listener has returned, as for an event not dispatched.
    b.def("composedPath", 0, [live](Value, std::span<const Value>) {
        ArrayBuilder arr;
        if (!live->ev) return arr.get();
        dom::Document* doc = nullptr;
        bool window = false;
        const std::vector<dom::Node*> nodes = dom::composedPath(*live->ev, doc, window);
        for (dom::Node* n : nodes) {
            if (n->nodeType() == dom::NodeType::Element) arr.push(describeTarget(static_cast<dom::Element*>(n)));
            else arr.push(hostNodeValue(n));
        }
        if (doc) arr.push(hostDocumentValue(doc));
        if (window) arr.push(windowObjectValue());
        return arr.get();
    });
}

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

Value buildEventValue(dom::Event& e, const LiveEventPtr& live) {
    Value baseObj = ev::undefined();
    if (dynamic_cast<dom::TouchEvent*>(&e)) {
        baseObj = g_touchEventClass.make(nullptr, [](void*) {});
    } else if (dynamic_cast<dom::GestureEvent*>(&e)) {
        baseObj = g_gestureEventClass.make(nullptr, [](void*) {});
    } else if (dynamic_cast<dom::WheelEvent*>(&e)) {
        baseObj = wheelEventHostClass().make(nullptr, [](void*) {});
    } else if (dynamic_cast<dom::MouseEvent*>(&e)) {
        baseObj = mouseEventHostClass().make(nullptr, [](void*) {});
    } else if (dynamic_cast<dom::KeyboardEvent*>(&e)) {
        baseObj = keyboardEventHostClass().make(nullptr, [](void*) {});
    } else if (e.type() == "focus" || e.type() == "blur" || e.type() == "focusin" || e.type() == "focusout") {
        baseObj = focusEventHostClass().make(nullptr, [](void*) {});
    } else if (e.type() == "gamepadconnected" || e.type() == "gamepaddisconnected") {
        baseObj = gamepadEventHostClass().make(nullptr, [](void*) {});
    } else if (dynamic_cast<dom::CustomEvent*>(&e)) {
        baseObj = customEventHostClass().make(nullptr, [](void*) {});
    }
    ObjectBuilder b(ev::isUndefined(baseObj) ? ev::createObject() : baseObj);

    {
        Value type = ev::fromUtf8(e.type());
        b.set("type", type);
    }
    {
        Value target = eventTargetValue(e);
        b.set("target", target);
    }
    {
        Value cur = eventCurrentTargetValue(e);
        b.set("currentTarget", cur);
    }
    b.set("eventPhase", ev::fromDouble(e.eventPhase()));
    b.set("bubbles", ev::fromBool(e.bubbles()));
    b.set("cancelable", ev::fromBool(e.cancelable()));
    b.set("composed", ev::fromBool(e.composed()));
    b.set("defaultPrevented", ev::fromBool(e.defaultPrevented()));
    b.set("isTrusted", ev::fromBool(e.isTrusted()));
    b.set("timeStamp", ev::fromDouble(e.timeStamp()));

    // CustomEvent first, so `detail` reads as the string payload for a custom
    // event and as the click count for a mouse event — the same two meanings
    // the web gives the name, on the same two event kinds.
    if (auto* custom = dynamic_cast<dom::CustomEvent*>(&e)) {
        const std::string& det = custom->detail();
        Value detail = ev::null();
        if (!det.empty()) {
            if (det.front() == '{' || det.front() == '[') {
                ev::GlobalValue g = ev::globalValue("JSON");
                if (g.found && ev::isObject(g.value)) {
                    // Rooted across the string's allocation.
                    ev::Persistent json(g.value);
                    ev::Persistent parseFn(ev::getProperty(json.get(), "parse"));
                    if (ev::isFunction(parseFn.get())) {
                        Value sVal = ev::fromUtf8(det);
                        ev::CallResult res = ev::call(parseFn.get(), json.get(), std::span<const Value>(&sVal, 1));
                        if (!res.thrown && !ev::isUndefined(res.value)) {
                            detail = res.value;
                        }
                    }
                }
            }
            if (ev::isNull(detail) || ev::isUndefined(detail)) {
                detail = ev::fromUtf8(det);
            }
        }
        b.set("detail", detail);
    }

    if (e.type() == "gamepadconnected" || e.type() == "gamepaddisconnected") {
        auto* custom = dynamic_cast<dom::CustomEvent*>(&e);
        int idx = -1;
        if (custom && !custom->detail().empty()) {
            try { idx = std::stoi(custom->detail()); } catch (...) {}
        }
        auto* eng = hostEngine();
        if (eng && idx >= 0 && idx < static_cast<int>(eng->gameInput().gamepads().size())) {
            b.set("gamepad", buildGamepadSnapshot(eng->gameInput().gamepads()[idx]));
        } else {
            b.set("gamepad", ev::null());
        }
    }

    populateMouseEvent(b, e);

    if (auto* drag = dynamic_cast<dom::DragEvent*>(&e)) {
        // The store is emptied by the engine before dragstart is dispatched
        // (DragDrop), not here: this runs once per listener, and a second
        // dragstart listener would wipe what the first one set.

        ObjectBuilder dt;

        dt.accessor(
            "effectAllowed",
            [](Value, std::span<const Value>) {
                return ev::fromUtf8(g_dragSession.effectAllowed);
            },
            [](Value, std::span<const Value> a) {
                if (!a.empty()) g_dragSession.effectAllowed = ev::toUtf8(a[0]);
                return ev::undefined();
            });

        dt.accessor(
            "dropEffect",
            [](Value, std::span<const Value>) {
                return ev::fromUtf8(g_dragSession.dropEffect);
            },
            [](Value, std::span<const Value> a) {
                if (!a.empty()) g_dragSession.dropEffect = ev::toUtf8(a[0]);
                return ev::undefined();
            });

        // The getter outlives the dispatch — a handler can keep the
        // DataTransfer and read it later — so it holds copies, never the
        // event: a `drag` captured here was read after it was freed.
        const bool dropHasFiles = !drag->files().empty();
        dt.accessor(
            "types",
            [dropHasFiles, dropText = drag->dataText()](Value, std::span<const Value>) {
                std::vector<std::string> typeList;
                if (dropHasFiles) typeList.push_back("Files");
                for (const auto& [k, v] : g_dragSession.data) {
                    if (std::find(typeList.begin(), typeList.end(), k) == typeList.end()) {
                        typeList.push_back(k);
                    }
                }
                if (typeList.empty() && !dropText.empty()) {
                    typeList.push_back("text/plain");
                }
                return hostArrayOf(typeList.size(), [&typeList](size_t i) {
                    return ev::fromUtf8(typeList[i]);
                });
            },
            nullptr);

        std::string dtText = drag->dataText();
        dt.def("getData", 1, [dtText](Value, std::span<const Value> a) {
            Value fV = argAt(a, 0);
            if (ev::isObject(fV) || ev::isUndefined(fV)) return ev::fromUtf8("");
            std::string fmt = ev::toUtf8(fV);
            for (char& c : fmt) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (fmt == "text") fmt = "text/plain";
            auto it = g_dragSession.data.find(fmt);
            if (it != g_dragSession.data.end()) return ev::fromUtf8(it->second);
            if (fmt == "text/plain" && !dtText.empty()) return ev::fromUtf8(dtText);
            return ev::fromUtf8("");
        });

        dt.def("setData", 2, [](Value, std::span<const Value> a) {
            if (a.size() < 2) return ev::undefined();
            std::string fmt = ev::toUtf8(a[0]);
            for (char& c : fmt) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (fmt == "text") fmt = "text/plain";
            std::string val = ev::toUtf8(a[1]);
            g_dragSession.data[fmt] = val;
            return ev::undefined();
        });

        dt.def("clearData", 1, [](Value, std::span<const Value> a) {
            if (a.empty() || ev::isUndefined(a[0])) {
                g_dragSession.data.clear();
            } else {
                std::string fmt = ev::toUtf8(a[0]);
                for (char& c : fmt) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (fmt == "text") fmt = "text/plain";
                g_dragSession.data.erase(fmt);
            }
            return ev::undefined();
        });

        // A dropped file is a REAL File — bytes and all (host_file_path.cpp);
        // one the disk cannot supply is the {name, path} descriptor, so the
        // list is as long as the drop was. `items` carries the same Files
        // behind `getAsFile`, and its `webkitGetAsEntry().file(cb)` calls
        // back on the FRAME SEAM rather than synchronously, because that
        // call is asynchronous on the web and code written against it counts
        // on it — the three.js editor's `getFilesFromItemList` increments
        // its "handled" counter in the callback and its "total" on the next
        // line, so a synchronous callback makes it decide the batch is
        // unfinished and drop every dropped file.
        const auto& files = drag->files();
        Value filesArr = hostArrayOf(files.size(), [&files](size_t i) {
            return makeFileOrDescriptorFromPath(files[i]);
        });
        dt.set("files", filesArr);

        Value itemsArr = hostArrayOf(files.size(), [&files](size_t i) {
            const std::string& path = files[i];
            const std::string name = std::filesystem::path(path).filename().string();
            ObjectBuilder item;
            item.set("kind", ev::fromUtf8("file"));
            item.set("type", ev::fromUtf8(""));
            item.def("getAsFile", 0, [path](Value, std::span<const Value>) {
                Value f = makeFileFromPath(path);
                return ev::isUndefined(f) ? ev::null() : f;
            });
            item.def("webkitGetAsEntry", 0, [name, path](Value, std::span<const Value>) {
                ObjectBuilder entry;
                entry.set("isFile", ev::fromBool(true));
                entry.set("isDirectory", ev::fromBool(false));
                entry.set("name", ev::fromUtf8(name));
                entry.set("fullPath", ev::fromUtf8("/" + name));
                entry.def("file", 1, [path](Value, std::span<const Value> a) {
                    Value cb = argAt(a, 0);
                    if (!ev::isFunction(cb)) {
                        return ev::throwTypeError("FileSystemFileEntry.file: the argument must be a function");
                    }
                    auto held = std::make_shared<ev::Persistent>(cb);
                    postHostTask([held, path]() {
                        Value fileVal = makeFileFromPath(path);
                        if (ev::isUndefined(fileVal)) return;
                        ev::CallResult r = ev::call(held->get(), ev::undefined(),
                                                    std::span<const Value>(&fileVal, 1));
                        if (r.thrown) reportBronzeError("FileSystemFileEntry.file", r.value);
                    });
                    return ev::undefined();
                });
                return entry.get();
            });
            return item.get();
        });
        dt.set("items", itemsArr);

        b.set("dataTransfer", ev::setPrototype(dt.get(), dataTransferHostClass().prototype()));
        // dragend's listeners read the store as the drag left it (dropEffect
        // says what the target did); the engine resets it once dragend has
        // been dispatched to all of them (DragDrop).
    }

    populateKeyboardEvent(b, e);

    if (auto* te = dynamic_cast<dom::TouchEvent*>(&e)) {
        b.set("touches", makeTouchListValue(te->touches()));
        b.set("targetTouches", makeTouchListValue(te->targetTouches()));
        b.set("changedTouches", makeTouchListValue(te->changedTouches()));
        b.set("ctrlKey", ev::fromBool(te->ctrlKey()));
        b.set("shiftKey", ev::fromBool(te->shiftKey()));
        b.set("altKey", ev::fromBool(te->altKey()));
        b.set("metaKey", ev::fromBool(te->metaKey()));
    }

    if (auto* ge = dynamic_cast<dom::GestureEvent*>(&e)) {
        b.set("scale", ev::fromDouble(ge->scale()));
        b.set("rotation", ev::fromDouble(ge->rotation()));
        b.set("clientX", ev::fromDouble(ge->clientX()));
        b.set("clientY", ev::fromDouble(ge->clientY()));
    }

    populateInputAndFormEvents(b, e);
    populateClipboardEvent(b, e);

    installEventPropagationMethods(b, live);

    return b.get();
}

// The object a program handed to dispatchEvent, made usable as THE event.
//
// Only the per-dispatch facts are written: which element the event is at now,
// which phase, whether the default has been prevented, and the three methods
// that reach the live dom::Event. Everything else — `type`, `bubbles`, and
// above all `detail` — is left exactly as the program wrote it, which is the
// whole point. Copying the descriptor into a fresh object would lose object
// identity, and a `detail` round-tripped through JSON.stringify would lose
// its contents as well: a function, a DOM node or a class instance in a
// CustomEvent's payload would arrive as `[object Object]` or vanish.
Value decorateProvidedEventValue(Value provided, dom::Event& e, const LiveEventPtr& live) {
    ObjectBuilder b(provided);
    {
        Value target = eventTargetValue(e);
        b.set("target", target);
    }
    {
        Value cur = eventCurrentTargetValue(e);
        b.set("currentTarget", cur);
    }
    b.set("eventPhase", ev::fromDouble(e.eventPhase()));
    b.set("defaultPrevented", ev::fromBool(e.defaultPrevented()));
    b.set("isTrusted", ev::fromBool(e.isTrusted()));
    installEventPropagationMethods(b, live);
    return b.get();
}

// The caller's own object once dispatch returns: it keeps its target (even
// when no listener ran to see it), and its currentTarget and phase are
// cleared, which is what the program reads off it after dispatchEvent().
//
// The per-dispatch members decorateProvidedEventValue wrote come off again.
// On a builtin Event (bronze's, whose members are getters over its slots)
// they would shadow those getters for good — `initEvent` resetting the slot
// would change nothing a program reads — so the cancellation is recorded
// through the builtin preventDefault instead. Any other object (a plain
// descriptor) keeps them as data.
void finishProvidedEventValue(Value providedIn, const dom::Event& e) {
    ev::Persistent provided(providedIn);
    for (const char* key : {"currentTarget", "eventPhase", "defaultPrevented", "isTrusted",
                            "preventDefault", "stopPropagation", "stopImmediatePropagation",
                            "composedPath"}) {
        ev::deleteProperty(provided.get(), key);
    }
    {
        ObjectBuilder b(provided.get());
        Value target = eventTargetValue(e);
        b.set("target", target);
    }
    ev::Persistent own(ev::getProperty(provided.get(), "preventDefault"));
    ev::Persistent builtin(ev::undefined());
    if (ev::GlobalValue eventG = ev::globalValue("Event"); eventG.found && ev::isFunction(eventG.value)) {
        Value proto = ev::getProperty(eventG.value, "prototype");
        if (ev::isObject(proto)) builtin.set(ev::getProperty(proto, "preventDefault"));
    }
    if (ev::isFunction(builtin.get()) && ev::toBits(own.get()) == ev::toBits(builtin.get())) {
        if (e.defaultPrevented()) ev::call(builtin.get(), provided.get(), {});
        return;
    }
    ObjectBuilder b(provided.get());
    b.set("currentTarget", ev::null());
    b.set("eventPhase", ev::fromDouble(0));
    b.set("defaultPrevented", ev::fromBool(e.defaultPrevented()));
}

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

} // namespace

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
    }
}

// addEventListener's third argument: `true` for capture, or an options object.
// Anything else (absent, false, a number) is the default — the same shape the
// web accepts, minus `passive`, which this DOM does not model anywhere.
dom::ListenerOptions readOptions(Value optV) {
    dom::ListenerOptions opts;
    if (ev::isObject(optV)) {
        ev::Persistent root(optV);
        Value capture = ev::getProperty(root.get(), "capture");
        opts.capture = ev::toBool(capture);
        Value once = ev::getProperty(root.get(), "once");
        opts.once = ev::toBool(once);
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

// The listener's call, inside its compartment (below).
static void callListenerInCompartment(const ev::Persistent& fn, const ev::Persistent& thisObj, dom::Event& evt,
                                      const char* origin);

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

namespace {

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

}  // namespace

Value hostCurrentWindowEvent() {
    const CurrentEvent& cur = currentEvent();
    return cur.compartment == currentCompartmentId() ? cur.value.get() : ev::undefined();
}

static void callListenerInCompartment(const ev::Persistent& fn, const ev::Persistent& thisObj, dom::Event& evt,
                                      const char* origin) {
    auto live = std::make_shared<LiveEvent>();
    live->ev = &evt;
    // The event object is rooted for the call: buildEventValue's own
    // allocations are done, but ev::call allocates to root the arguments.
    //
    // When this dispatch started from `el.dispatchEvent(obj)`, THAT object is
    // the event — same identity for every listener on the path, and with the
    // program's own `detail` untouched.
    Value provided = providedEventObjectFor(evt);
    ev::Persistent evtObj(ev::isObject(provided)
                              ? decorateProvidedEventValue(provided, evt, live)
                              : buildEventValue(evt, live));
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

namespace {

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
        finishProvidedEventValue(descRoot.get(), evt);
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
        finishProvidedEventValue(descRoot.get(), evt);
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

Value hostMakeEvent(const char* className, const char* type, Value init) {
    ev::Persistent initP(init);
    ev::GlobalValue cls = ev::globalValue(className);
    if (!cls.found || !ev::isFunction(cls.value)) {
        LOG_ERROR("[bronze:event] %s is not installed", className);
        return ev::undefined();
    }
    ev::Persistent ctor(cls.value);
    ev::Persistent typeV(ev::fromUtf8(type));
    Value args[2] = {typeV.get(), initP.get()};
    ev::CallResult made = ev::construct(ctor.get(), std::span<const Value>(args, 2));
    if (made.thrown) {
        reportBronzeError(className, made.value);
        return ev::undefined();
    }
    return made.value;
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
        finishProvidedEventValue(descRoot.get(), evt);
    }));
}

}  // namespace bro::bronze_host
