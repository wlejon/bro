#include "bronze_host/host_touch.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_element.h"
#include "dom/element.h"

namespace bro::bronze_host {

HostClass g_touchClass;
HostClass g_touchListClass;
HostClass g_touchEventClass;
HostClass g_gestureEventClass;

namespace {

// The initializer readers the W3C dictionaries want: a missing member is the
// declared default, never a throw, so `new TouchEvent('touchstart')` with no
// second argument is as legal as the full form.
double optNum(Value opts, const char* key, double dflt) {
    if (!ev::isObject(opts)) return dflt;
    Value v = ev::getProperty(opts, key);
    if (ev::isUndefined(v) || ev::isNull(v)) return dflt;
    return ev::toDouble(v);
}

bool optFlag(Value opts, const char* key) {
    if (!ev::isObject(opts)) return false;
    Value v = ev::getProperty(opts, key);
    return ev::toBool(v);
}

Value optRef(Value opts, const char* key) {
    if (!ev::isObject(opts)) return ev::null();
    Value v = ev::getProperty(opts, key);
    return ev::isUndefined(v) ? ev::null() : v;
}

// An empty TouchList, for the three lists a TouchEvent initializer left out.
// `touches` is not optional on the web in the sense that reading it must
// answer a list — code does `e.touches.length` without a guard.
Value emptyTouchList() {
    Value listObj = g_touchListClass.make(nullptr, [](void*) {});
    ev::Persistent root(listObj);
    Value zero = ev::fromDouble(0);
    ev::setProperty(root.get(), "length", zero);
    return root.get();
}

// A TouchList out of whatever the initializer gave for one of the three
// lists: an array (what a program writes), an existing TouchList (what a
// dispatched event carries), or nothing.
Value touchListFrom(Value opts, const char* key) {
    Value v = optRef(opts, key);
    if (!ev::isObject(v)) return emptyTouchList();
    ev::Persistent src(v);
    Value lenV = ev::getProperty(src.get(), "length");
    const uint32_t len = ev::isUndefined(lenV)
                             ? 0u
                             : static_cast<uint32_t>(satCast<int64_t>(ev::toDouble(lenV)));
    Value listObj = g_touchListClass.make(nullptr, [](void*) {});
    ev::Persistent root(listObj);
    for (uint32_t i = 0; i < len; ++i) {
        Value item = ev::getElement(src.get(), i);
        ev::setElement(root.get(), i, item);
    }
    Value lenOut = ev::fromDouble(len);
    ev::setProperty(root.get(), "length", lenOut);
    return root.get();
}

// A constructed TouchEvent or GestureEvent: a real event made by UIEvent (its
// type, flags, view and detail in the builtin Event's slots, which Event's
// getters and preventDefault / stopPropagation read), given `cls`'s
// prototype. A host object carrying copies of those fields answers every one
// of Event's methods with "Illegal invocation". `type` and `opts` are rooted:
// the construction allocates.
Value makeUIEventBase(HostClass& cls, ev::Persistent& type, ev::Persistent& opts, size_t argc) {
    ev::GlobalValue base = ev::globalValue("UIEvent");
    if (!base.found || !ev::isFunction(base.value)) base = ev::globalValue("Event");
    if (!base.found || !ev::isFunction(base.value)) return ev::throwTypeError("Event is not installed");
    ev::Persistent ctor(base.value);
    Value args[2] = {type.get(), opts.get()};
    ev::CallResult made = ev::construct(ctor.get(), std::span<const Value>(args, argc < 2 ? argc : 2));
    if (made.thrown) return ev::throwValue(made.value);
    ev::Persistent evt(made.value);
    ev::setPrototype(evt.get(), cls.prototype());
    return evt.get();
}

Value touchConstructor(Value self, std::span<const Value> a) {
    ev::Persistent me(self);
    ev::Persistent opts(argAt(a, 0));
    static const char* kNums[] = {"identifier", "clientX",  "clientY", "screenX",
                                  "screenY",    "pageX",    "pageY",   "radiusX",
                                  "radiusY",    "rotationAngle", "force"};
    for (const char* key : kNums) {
        Value v = ev::fromDouble(optNum(opts.get(), key, 0.0));
        ev::setProperty(me.get(), key, v);
    }
    Value target = optRef(opts.get(), "target");
    ev::setProperty(me.get(), "target", target);
    return me.get();
}

Value touchListConstructor(Value self, std::span<const Value> a) {
    ev::Persistent me(self);
    Value src = argAt(a, 0);
    uint32_t len = 0;
    if (ev::isObject(src)) {
        ev::Persistent srcRoot(src);
        Value lenV = ev::getProperty(srcRoot.get(), "length");
        len = ev::isUndefined(lenV)
                  ? 0u
                  : static_cast<uint32_t>(satCast<int64_t>(ev::toDouble(lenV)));
        for (uint32_t i = 0; i < len; ++i) {
            Value item = ev::getElement(srcRoot.get(), i);
            ev::setElement(me.get(), i, item);
        }
    }
    Value lenOut = ev::fromDouble(len);
    ev::setProperty(me.get(), "length", lenOut);
    return me.get();
}

// Both arguments are rooted BEFORE anything allocates: `a` is a span of plain
// Values and a moving collection leaves every one of them stale.
Value touchEventConstructor(Value, std::span<const Value> a) {
    ev::Persistent type(argAt(a, 0));
    ev::Persistent opts(argAt(a, 1));
    ev::Persistent me(makeUIEventBase(g_touchEventClass, type, opts, a.size()));
    static const char* kLists[] = {"touches", "targetTouches", "changedTouches"};
    for (const char* key : kLists) {
        Value list = touchListFrom(opts.get(), key);
        ev::setProperty(me.get(), key, list);
    }
    static const char* kMods[] = {"ctrlKey", "shiftKey", "altKey", "metaKey"};
    for (const char* key : kMods) {
        Value v = ev::fromBool(optFlag(opts.get(), key));
        ev::setProperty(me.get(), key, v);
    }
    return me.get();
}

Value gestureEventConstructor(Value, std::span<const Value> a) {
    ev::Persistent type(argAt(a, 0));
    ev::Persistent opts(argAt(a, 1));
    ev::Persistent me(makeUIEventBase(g_gestureEventClass, type, opts, a.size()));
    Value scale = ev::fromDouble(optNum(opts.get(), "scale", 1.0));
    ev::setProperty(me.get(), "scale", scale);
    Value rot = ev::fromDouble(optNum(opts.get(), "rotation", 0.0));
    ev::setProperty(me.get(), "rotation", rot);
    Value cx = ev::fromDouble(optNum(opts.get(), "clientX", 0.0));
    ev::setProperty(me.get(), "clientX", cx);
    Value cy = ev::fromDouble(optNum(opts.get(), "clientY", 0.0));
    ev::setProperty(me.get(), "clientY", cy);
    return me.get();
}

}  // namespace

void installTouchGlobals() {
    // Constructible, all four: a program that synthesises a touch — a test
    // harness, a library's own input emulation — calls
    // `new TouchEvent('touchstart', {touches: [new Touch({...})]})` and hands
    // the result to dispatchEvent. Brands only would make every one of those
    // calls "not constructible".
    g_touchClass.install("Touch", 1, touchConstructor, [](ObjectBuilder&) {});

    g_touchListClass.install("TouchList", 0, touchListConstructor, [](ObjectBuilder& b) {
        b.def("item", 1, [](Value self, std::span<const Value> a) -> Value {
            int32_t idx = i32At(a, 0);
            if (idx < 0) return ev::null();
            Value item = ev::getElement(self, static_cast<uint32_t>(idx));
            return ev::isUndefined(item) ? ev::null() : item;
        });
    });

    g_touchEventClass.install("TouchEvent", 1, touchEventConstructor, [](ObjectBuilder&) {});
    g_gestureEventClass.install("GestureEvent", 1, gestureEventConstructor,
                                [](ObjectBuilder&) {});

    ev::GlobalValue baseClass = ev::globalValue("UIEvent");
    if (!baseClass.found || !ev::isFunction(baseClass.value)) {
        baseClass = ev::globalValue("Event");
    }
    if (baseClass.found && ev::isFunction(baseClass.value)) {
        // Rooted across the first setPrototype, which may allocate.
        ev::Persistent baseProto(ev::getProperty(baseClass.value, "prototype"));
        if (ev::isObject(baseProto.get())) {
            ev::setPrototype(g_touchEventClass.prototype(), baseProto.get());
            ev::setPrototype(g_gestureEventClass.prototype(), baseProto.get());
        }
    }
}

Value makeTouchValue(const dom::TouchPoint& pt) {
    Value touchObj = g_touchClass.make(nullptr, [](void*) {});
    ObjectBuilder b(touchObj);
    b.set("identifier", ev::fromDouble(pt.identifier));
    b.set("target", describeTarget(pt.target));
    b.set("clientX", ev::fromDouble(pt.clientX));
    b.set("clientY", ev::fromDouble(pt.clientY));
    b.set("pageX", ev::fromDouble(pt.pageX));
    b.set("pageY", ev::fromDouble(pt.pageY));
    b.set("screenX", ev::fromDouble(pt.screenX));
    b.set("screenY", ev::fromDouble(pt.screenY));
    b.set("force", ev::fromDouble(pt.force));
    return b.get();
}

Value makeTouchListValue(const std::vector<dom::TouchPoint>& points) {
    Value listObj = g_touchListClass.make(nullptr, [](void*) {});
    ev::Persistent root(listObj);
    for (size_t i = 0; i < points.size(); ++i) {
        Value t = makeTouchValue(points[i]);
        ev::setElement(root.get(), static_cast<uint32_t>(i), t);
    }
    ev::setProperty(root.get(), "length", ev::fromDouble(points.size()));
    return root.get();
}

} // namespace bro::bronze_host
