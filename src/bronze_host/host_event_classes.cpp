#include "bronze_host/host_event_classes.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_dom_events_types.h"
#include "bronze_host/host_touch.h"
#include "bronze_host/host_web_globals.h"

#include "dom/event.h"
#include "embed/embed_events.h"

#include <span>

namespace bro::bronze_host {

namespace {

HostClass g_eventClass;
HostClass g_pointerEventClass;
HostClass g_dragEventClass;
HostClass g_inputEventClass;
HostClass g_compositionEventClass;
HostClass g_textEventClass;
HostClass g_transitionEventClass;
HostClass g_animationEventClass;
HostClass g_clipboardEventClass;
HostClass g_submitEventClass;
HostClass g_toggleEventClass;
HostClass g_commandEventClass;
HostClass g_snapEventClass;

template <typename T>
bool is(const dom::Event& e) {
    return dynamic_cast<const T*>(&e) != nullptr;
}

// The most derived classes first.
const HostClass& classOf(const dom::Event& e) {
    const std::string& type = e.type();
    if (is<dom::TouchEvent>(e)) return g_touchEventClass;
    if (is<dom::GestureEvent>(e)) return g_gestureEventClass;
    if (is<dom::WheelEvent>(e)) return wheelEventHostClass();
    if (is<dom::DragEvent>(e)) return g_dragEventClass;
    if (is<dom::MouseEvent>(e)) return isPointerEventType(type) ? g_pointerEventClass : mouseEventHostClass();
    if (is<dom::KeyboardEvent>(e)) return keyboardEventHostClass();
    if (type == "focus" || type == "blur" || type == "focusin" || type == "focusout") return focusEventHostClass();
    if (type == "gamepadconnected" || type == "gamepaddisconnected") return gamepadEventHostClass();
    if (is<dom::InputEvent>(e)) return g_inputEventClass;
    if (is<dom::CompositionEvent>(e)) return g_compositionEventClass;
    if (is<dom::TextEvent>(e)) return g_textEventClass;
    if (is<dom::TransitionEvent>(e)) return g_transitionEventClass;
    if (is<dom::AnimationEvent>(e)) return g_animationEventClass;
    if (is<dom::ClipboardEvent>(e)) return g_clipboardEventClass;
    if (is<dom::SubmitEvent>(e)) return g_submitEventClass;
    if (is<dom::ToggleEvent>(e)) return g_toggleEventClass;
    if (is<dom::CommandEvent>(e)) return g_commandEventClass;
    if (is<dom::SnapEvent>(e)) return g_snapEventClass;
    if (is<dom::CustomEvent>(e)) return customEventHostClass();
    return g_eventClass;
}

}  // namespace

void bindEventClasses() {
    g_eventClass.bind("Event");
    g_pointerEventClass.bind("PointerEvent");
    g_dragEventClass.bind("DragEvent");
    g_inputEventClass.bind("InputEvent");
    g_compositionEventClass.bind("CompositionEvent");
    g_textEventClass.bind("TextEvent");
    g_transitionEventClass.bind("TransitionEvent");
    g_animationEventClass.bind("AnimationEvent");
    g_clipboardEventClass.bind("ClipboardEvent");
    g_submitEventClass.bind("SubmitEvent");
    g_toggleEventClass.bind("ToggleEvent");
    g_commandEventClass.bind("CommandEvent");
    g_snapEventClass.bind("SnapEvent");
}

Value makeEventInstance(const dom::Event& e) {
    using namespace ev::EventFlag;
    const uint32_t flags = (e.bubbles() ? Bubbles : 0u) | (e.cancelable() ? Cancelable : 0u) |
                           (e.composed() ? Composed : 0u) | (e.isTrusted() ? Trusted : 0u);
    return ev::makeEvent(classOf(e).prototype(), e.type(), flags);
}

bool hasEventSource(Value event) {
    const uint64_t command = ev::toBits(g_commandEventClass.prototype());
    const uint64_t toggle = ev::toBits(g_toggleEventClass.prototype());
    for (Value p = ev::getPrototype(event); ev::isObject(p); p = ev::getPrototype(p))
        if (ev::toBits(p) == command || ev::toBits(p) == toggle) return true;
    return false;
}

bool isPointerEventType(const std::string& type) {
    return type.rfind("pointer", 0) == 0 || type == "gotpointercapture" || type == "lostpointercapture" ||
           type == "click" || type == "auxclick" || type == "contextmenu";
}

Value makeHostEvent(const char* className, const std::string& type, Value init) {
    ev::GlobalValue cls = ev::globalValue(className);
    if (cls.found && ev::isFunction(cls.value)) {
        const Value args[2] = {ev::fromUtf8(type), init};
        const ev::CallResult made = ev::construct(cls.value, std::span<const Value>(args, 2));
        if (!made.thrown) return made.value;
    }
    ObjectBuilder b(ev::isObject(init) ? init : ev::createObject());
    b.set("type", ev::fromUtf8(type));
    return b.get();
}

}  // namespace bro::bronze_host
