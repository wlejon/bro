// The event object bronze listeners are handed: made from the dom::Event on the
// class it is of (DataTransfer, TouchList and the rest included), or the one a
// program gave dispatchEvent(), and kept in step with the dispatch. The state
// Event.prototype reads (type, target, phase, flags) is the runtime's own
// (embed/embed_events.h); what a kind of event adds is data on the object.

#include "bronze_host/host_dom_events_internal.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_dom_events_types.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_event_classes.h"
#include "bronze_host/host_file_system.h"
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

#include "embed/embed_events.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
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
    if (e.target()) return describeTarget(e.target());
    if (e.targetIsWindow()) return windowObjectValue();
    if (e.targetDocument()) return hostDocumentValue(e.targetDocument());
    if (e.targetRoot()) return hostShadowRootValue(e.targetRoot());
    return e.targetNode() ? hostNodeValue(e.targetNode()) : ev::null();
}

Value eventCurrentTargetValue(const dom::Event& e) {
    if (e.currentTarget()) return describeTarget(e.currentTarget());
    if (e.currentTargetIsWindow()) return windowObjectValue();
    if (e.currentTargetDocument()) return hostDocumentValue(e.currentTargetDocument());
    if (e.currentTargetRoot()) return hostShadowRootValue(e.currentTargetRoot());
    return e.currentTargetNode() ? hostNodeValue(e.currentTargetNode()) : ev::null();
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

// A plain descriptor's methods, which an Event inherits. `live` is captured by
// value: the closures outlive the call that installs them (they live on the
// object), and the box is what tells them whether the dom::Event still exists.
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
    // Empty once the listener has returned, as for an event not dispatched.
    b.def("composedPath", 0, [live](Value, std::span<const Value>) {
        if (live->ev) return dom_events_detail::composedPathValue(*live->ev);
        return ArrayBuilder().get();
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
        item.def("getAsFileSystemHandle", 0, [path](Value, std::span<const Value>) {
            return fileSystemHandlePromise(path);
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

bool isFocusType(const std::string& t) {
    return t == "focus" || t == "blur" || t == "focusin" || t == "focusout";
}

Value relatedTargetValue(const dom::Event& e) {
    return e.relatedNode() ? hostNodeValue(e.relatedNode()) : ev::null();
}

// The member the related node is.
const char* relatedMember(const dom::Event& e) { return e.relatedIsSource() ? "source" : "relatedTarget"; }

// An engine event's object. The kind branches are dynamic_casts: one event
// hierarchy, and the carrier decides what is there to copy. The order is fixed
// source order, so the object's shape is the same every run — bronze's inline
// caches key off it. ALLOCATES heavily.
Value buildEventValue(dom::Event& e) {
    ObjectBuilder b(makeEventInstance(e));

    const bool mouse = dynamic_cast<dom::MouseEvent*>(&e) != nullptr;
    const bool focus = !mouse && isFocusType(e.type());
    if (mouse || focus) {
        Value related = relatedTargetValue(e);
        b.set("relatedTarget", related);
    }
    if (mouse || focus || dynamic_cast<dom::KeyboardEvent*>(&e) || dynamic_cast<dom::InputEvent*>(&e) ||
        dynamic_cast<dom::CompositionEvent*>(&e) || dynamic_cast<dom::TextEvent*>(&e)) {
        Value view = windowObjectValue();
        b.set("view", view);
        if (!mouse) b.set("detail", ev::fromDouble(0));
    }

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
            if (e.type() == "repeatEvent" || e.type() == "beginEvent" || e.type() == "endEvent") {
                detail = ev::fromDouble(std::atof(det.c_str()));   // SMIL's TimeEvent: a count
            } else if (ev::isNull(detail) || ev::isUndefined(detail)) {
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

    return b.get();
}

}  // namespace

namespace dom_events_detail {

Value composedPathValue(const dom::Event& e) {
    ArrayBuilder arr;
    dom::Document* doc = nullptr;
    bool window = false;
    const std::vector<dom::Node*> nodes = dom::composedPath(e, doc, window);
    for (dom::Node* n : nodes) {
        if (n->nodeType() == dom::NodeType::Element) arr.push(describeTarget(static_cast<dom::Element*>(n)));
        else arr.push(hostNodeValue(n));
    }
    if (doc) arr.push(hostDocumentValue(doc));
    if (window) arr.push(windowObjectValue());
    return arr.get();
}

// A plain descriptor is made usable as the event by writing the per-dispatch
// facts on it: its `detail` stays exactly what the program put there (a
// function, a node, a class instance).
JsEvent::JsEvent(Value provided, const dom::Node* related) : provided_(true) {
    views_.push_back({currentCompartmentId(), ev::Persistent(provided), related});
    if (ev::isEvent(provided)) {
        ev::setEventFlags(provided, ev::EventFlag::Dispatching, true);
        return;
    }
    plain_ = std::make_shared<LiveEvent>();
    ObjectBuilder b(provided);
    installEventPropagationMethods(b, plain_);
}

Value JsEvent::enter(dom::Event& e) {
    current_ = 0;
    if (!provided_) {
        const uint64_t compartment = currentCompartmentId();
        while (current_ < views_.size() && views_[current_].compartment != compartment) ++current_;
        if (current_ == views_.size()) {
            ev::Persistent made(buildEventValue(e));
            ev::setEventFlags(made.get(), ev::EventFlag::Dispatching, true);
            views_.push_back({compartment, std::move(made), e.relatedNode()});
        }
    }
    View& v = views_[current_];
    ev::Persistent target(eventTargetValue(e));
    ev::Persistent at(eventCurrentTargetValue(e));
    if (v.related != e.relatedNode()) {
        ObjectBuilder b(v.obj.get());
        Value related = relatedTargetValue(e);
        b.set(relatedMember(e), related);
        v.related = e.relatedNode();
    }
    if (plain_) {
        plain_->ev = &e;
        ObjectBuilder b(v.obj.get());
        b.set("target", target.get());
        b.set("currentTarget", at.get());
        b.set("eventPhase", ev::fromDouble(e.eventPhase()));
        b.set("defaultPrevented", ev::fromBool(e.defaultPrevented()));
        b.set("isTrusted", ev::fromBool(e.isTrusted()));
        return v.obj.get();
    }
    ev::setEventStep(v.obj.get(), target.get(), at.get(), e.eventPhase());
    ev::setEventFlags(v.obj.get(), ev::EventFlag::Passive, e.inPassiveListener());
    if (e.defaultPrevented()) ev::setEventFlags(v.obj.get(), ev::EventFlag::Canceled, true);
    return v.obj.get();
}

void JsEvent::leave(dom::Event& e) {
    if (plain_) {
        plain_->ev = nullptr;
        return;
    }
    const Value obj = views_[current_].obj.get();
    const uint32_t flags = ev::eventFlags(obj);
    if (e.inPassiveListener()) ev::setEventFlags(obj, ev::EventFlag::Passive, false);
    else if ((flags & ev::EventFlag::Canceled) && !e.defaultPrevented()) e.preventDefault();
    if (flags & ev::EventFlag::StoppedNow) e.stopImmediatePropagation();
    else if (flags & ev::EventFlag::Stopped) e.stopPropagation();
}

void JsEvent::dispatchEnded(dom::Event& e) {
    using namespace ev::EventFlag;
    for (View& v : views_) {
        CompartmentScope scope(compartmentById(v.compartment));
        if (!scope.entered()) continue;
        ev::Persistent target(eventTargetValue(e));
        if (v.related != e.relatedNode() ||
            (e.targetsCleared() && !ev::isUndefined(ev::getProperty(v.obj.get(), relatedMember(e))))) {
            ObjectBuilder b(v.obj.get());
            Value related = relatedTargetValue(e);
            b.set(relatedMember(e), related);
        }
        if (!plain_) {
            ev::setEventStep(v.obj.get(), target.get(), ev::null(), 0);
            ev::setEventFlags(v.obj.get(), Dispatching | Stopped | StoppedNow | Passive, false);
            if (e.defaultPrevented()) ev::setEventFlags(v.obj.get(), Canceled, true);
            continue;
        }
        plain_->ev = nullptr;
        for (const char* key : {"isTrusted", "preventDefault", "stopPropagation", "stopImmediatePropagation",
                                "composedPath"}) {
            ev::deleteProperty(v.obj.get(), key);
        }
        ObjectBuilder b(v.obj.get());
        b.set("target", target.get());
        b.set("currentTarget", ev::null());
        b.set("eventPhase", ev::fromDouble(0));
        b.set("defaultPrevented", ev::fromBool(e.defaultPrevented()));
    }
}

}  // namespace dom_events_detail

}  // namespace bro::bronze_host
