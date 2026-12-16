// DOM event object marshaling for bronze listeners: building fresh event
// objects from dom::Event subclasses (including DataTransfer, TouchList,
// propagation methods, and target identity) and decorating / cleaning up
// caller-supplied objects handed to dispatchEvent().

#include "bronze_host/host_dom_events_internal.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_dom_events_types.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_shadow_dom.h"
#include "bronze_host/host_touch.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_globals.h"

#include "dom/drag_data_store.h"
#include "dom/element.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/shadow_root.h"
#include "engine/engine.h"
#include "engine/game_input.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <string>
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

Value staleEventThrow(const char* method) {
    return ev::throwTypeError(
        std::string("event.") + method +
        ": the event is no longer being dispatched. The event object handed to a "
        "listener is only live for the duration of that listener call.");
}

// ---------------------------------------------------------------------------
// Propagation methods
// ---------------------------------------------------------------------------

// The three write-throughs. `live` is captured by value: the closures outlive
// the call that installs them (they live on the event object), and the box is
// what tells them whether the dom::Event still exists.
void installEventPropagationMethods(ObjectBuilder& b, const dom_events_detail::LiveEventPtr& live) {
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

void populateDragDataTransfer(ObjectBuilder& b, const dom::DragEvent& drag) {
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
    const bool dropHasFiles = !drag.files().empty();
    dt.accessor(
        "types",
        [dropHasFiles, dropText = drag.dataText()](Value, std::span<const Value>) {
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

    std::string dtText = drag.dataText();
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
    const auto& files = drag.files();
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
                const uint32_t compId = currentCompartmentId();
                postHostTask([held, path, compId]() {
                    CompartmentScope scope(compartmentById(compId));
                    if (!scope.entered()) return;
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

}  // namespace

namespace dom_events_detail {

// Every field is read off the dom::Event and copied in. The kind branches are
// dynamic_casts for the same reason js/event_dispatch.cpp's populateJsEvent
// uses them: one event hierarchy, and the carrier decides what is there to
// copy. Order of registration is fixed source order, so the object's shape is
// the same every run — bronze's inline caches key off it. ALLOCATES heavily.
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
        populateDragDataTransfer(b, *drag);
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

}  // namespace dom_events_detail

}  // namespace bro::bronze_host
