// The traps of the DOM's live lists (host_list_proxy.h).
//
// One handler a realm; a list is a view held by the proxy's target, which is
// born on the interface's prototype and takes what a script sets on the list.
// Reading an index or the length asks the view and nothing else, so a loop
// over a list pays one call a read.

#include "bronze_host/host_list_proxy.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_list_iteration.h"
#include "embed/embed_clone.h"

#include <algorithm>
#include <span>
#include <utility>

namespace bro::bronze_host {

namespace {

HostClass g_listTargetClass;
HostClass g_listHandlerClass;

const ListView* viewOf(Value target) {
    if (!g_listTargetClass.installed()) return nullptr;
    return static_cast<const ListView*>(g_listTargetClass.unwrap(target));
}

// An array index (a canonical decimal under 2^32 - 1) or "length", read off
// the key's own code units.
enum class Key { Other, Index, Length };

Key keyKind(Value key, uint32_t& index) {
    if (ev::isNumber(key)) {
        const double d = ev::toDouble(key);
        if (!(d >= 0 && d < 4294967295.0) || d != static_cast<double>(static_cast<uint32_t>(d))) return Key::Other;
        index = static_cast<uint32_t>(d);
        return Key::Index;
    }
    if (!ev::isString(key)) return Key::Other;
    const ev::clone::Chars c = ev::clone::stringChars(key);
    if (c.length == 0 || c.length > 10) return Key::Other;
    const auto at = [&](uint32_t i) -> uint32_t {
        return c.utf16 ? static_cast<const char16_t*>(c.data)[i] : static_cast<const unsigned char*>(c.data)[i];
    };
    if (c.length == 6 && at(0) == 'l' && at(1) == 'e' && at(2) == 'n' && at(3) == 'g' && at(4) == 't' && at(5) == 'h')
        return Key::Length;
    if (at(0) == '0' && c.length > 1) return Key::Other;
    uint64_t v = 0;
    for (uint32_t i = 0; i < c.length; ++i) {
        const uint32_t ch = at(i);
        if (ch < '0' || ch > '9') return Key::Other;
        v = v * 10 + (ch - '0');
    }
    if (v >= 4294967295ull) return Key::Other;
    index = static_cast<uint32_t>(v);
    return Key::Index;
}

// Whether `receiver` is the list itself and not an object inheriting from it.
bool isListItself(Value receiver, Value target) {
    const Value behind = ev::proxyTarget(receiver);
    return ev::isObject(behind) && behind.rawBits() == target.rawBits();
}

bool isNameOfItem(const ListView* v, Value key) {
    return v->hasName && !ev::isSymbol(key) && v->hasName(ev::toUtf8(key));
}

// A name which shows: neither the prototype nor the list has a property of it.
bool nameShows(const ListView* v, Value target, Value key) {
    return isNameOfItem(v, key) && !reflectHas(target, key);
}

Value descriptorOf(Value value, bool writable, bool enumerable) {
    const ev::Persistent held(value);
    ObjectBuilder d;
    d.set("value", held.get());
    d.set("writable", ev::fromBool(writable));
    d.set("enumerable", ev::fromBool(enumerable));
    d.set("configurable", ev::fromBool(true));
    return d.get();
}

Value trapGet(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1), receiver = argAt(a, 2);
    const ListView* v = viewOf(target);
    if (!v) return ev::undefined();
    uint32_t index = 0;
    const Key kind = keyKind(key, index);
    if (kind == Key::Index) {
        Value out = ev::undefined();
        return v->item(index, out) ? out : ev::undefined();
    }
    if (kind == Key::Length && isListItself(receiver, target)) return ev::fromDouble(v->length());
    const Value member = reflectGet(target, key, receiver);
    if (!ev::isUndefined(member) || !v->named || ev::isSymbol(key)) return member;
    Value out = ev::undefined();
    return v->named(ev::toUtf8(key), out) ? out : ev::undefined();
}

Value trapSet(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1), value = argAt(a, 2), receiver = argAt(a, 3);
    const ListView* v = viewOf(target);
    if (!v) return ev::fromBool(false);
    const bool itself = isListItself(receiver, target);
    uint32_t index = 0;
    if (keyKind(key, index) == Key::Index) {
        if (itself) {
            if (v->setItem) v->setItem(index, value);
            return ev::fromBool(static_cast<bool>(v->setItem));
        }
        if (index < v->length()) return ev::fromBool(false);
    } else if (itself && nameShows(v, target, key)) {
        return ev::fromBool(false);
    }
    return reflectCall("set", {target, key, value, receiver});
}

Value trapHas(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1);
    const ListView* v = viewOf(target);
    if (!v) return ev::fromBool(false);
    uint32_t index = 0;
    if (keyKind(key, index) == Key::Index && index < v->length()) return ev::fromBool(true);
    return ev::fromBool(reflectHas(target, key) || isNameOfItem(v, key));
}

Value trapDelete(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1);
    const ListView* v = viewOf(target);
    if (!v) return ev::fromBool(true);
    uint32_t index = 0;
    if (keyKind(key, index) == Key::Index) return ev::fromBool(index >= v->length());
    if (nameShows(v, target, key)) return ev::fromBool(false);
    return reflectCall("deleteProperty", {target, key});
}

Value trapDefine(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1), descriptor = argAt(a, 2);
    const ListView* v = viewOf(target);
    if (!v) return ev::fromBool(false);
    uint32_t index = 0;
    if (keyKind(key, index) == Key::Index) {
        if (!v->setItem || !reflectHas(descriptor, ev::fromUtf8("value"))) return ev::fromBool(false);
        v->setItem(index, ev::getProperty(descriptor, "value"));
        return ev::fromBool(true);
    }
    // (A name refuses even where the prototype hides it.)
    if (isNameOfItem(v, key) && ev::isUndefined(reflectCall("getOwnPropertyDescriptor", {target, key})))
        return ev::fromBool(false);
    return reflectCall("defineProperty", {target, key, descriptor});
}

Value trapDescriptor(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1);
    const ListView* v = viewOf(target);
    if (!v) return ev::undefined();
    uint32_t index = 0;
    Value out = ev::undefined();
    if (keyKind(key, index) == Key::Index) {
        if (!v->item(index, out)) return ev::undefined();
        return descriptorOf(out, static_cast<bool>(v->setItem), /*enumerable=*/true);
    }
    if (nameShows(v, target, key) && v->named(ev::toUtf8(key), out))
        return descriptorOf(out, /*writable=*/false, /*enumerable=*/false);
    return reflectCall("getOwnPropertyDescriptor", {target, key});
}

Value trapOwnKeys(Value, std::span<const Value> a) {
    const ev::Persistent target(argAt(a, 0));
    const ListView* v = viewOf(target.get());
    std::vector<ev::Persistent> keys;
    if (v) {
        const uint32_t n = v->length();
        for (uint32_t i = 0; i < n; ++i) keys.emplace_back(ev::fromUtf8(std::to_string(i)));
        std::vector<std::string> taken;
        for (std::string& name : v->names ? v->names() : std::vector<std::string>{}) {
            if (name.empty() || std::find(taken.begin(), taken.end(), name) != taken.end()) continue;
            const ev::Persistent key(ev::fromUtf8(name));
            uint32_t index = 0;
            if (keyKind(key.get(), index) == Key::Index || reflectHas(target.get(), key.get())) continue;
            keys.push_back(key);
            taken.push_back(std::move(name));
        }
    }
    const ev::Persistent own(reflectCall("ownKeys", {target.get()}));
    if (ev::isObject(own.get())) {
        const auto count = static_cast<uint32_t>(ev::toDouble(ev::getProperty(own.get(), "length")));
        for (uint32_t i = 0; i < count; ++i) keys.emplace_back(ev::getElement(own.get(), i));
    }
    return ev::hostArrayOf(keys.size(), [&keys](size_t i) { return keys[i].get(); });
}

void ensureClasses() {
    if (!g_listTargetClass.installed())
        g_listTargetClass.install("__BroListTarget", 0, nullptr, nullptr, /*global=*/false);
    if (g_listHandlerClass.installed()) return;
    g_listHandlerClass.install(
        "__BroListHandler", 0, nullptr,
        [](ObjectBuilder& b) {
            b.def("get", 3, trapGet);
            b.def("set", 4, trapSet);
            b.def("has", 2, trapHas);
            b.def("deleteProperty", 2, trapDelete);
            b.def("defineProperty", 3, trapDefine);
            b.def("getOwnPropertyDescriptor", 2, trapDescriptor);
            b.def("ownKeys", 1, trapOwnKeys);
            // Never: the list goes on changing.
            b.def("preventExtensions", 1, [](Value, std::span<const Value>) { return ev::fromBool(false); });
        },
        /*global=*/false);
}

}  // namespace

Value reflectCall(const char* name, std::initializer_list<Value> args) {
    const std::vector<ev::Persistent> held(args.begin(), args.end());
    const ev::GlobalValue reflect = ev::globalValue("Reflect");
    if (!reflect.found || !ev::isObject(reflect.value)) return ev::undefined();
    const ev::Persistent fn(ev::getProperty(reflect.value, name));
    if (!ev::isFunction(fn.get())) return ev::undefined();
    Value argv[4];
    const size_t n = std::min<size_t>(held.size(), 4);
    for (size_t i = 0; i < n; ++i) argv[i] = held[i].get();
    const ev::CallResult r = ev::call(fn.get(), ev::undefined(), std::span<const Value>(argv, n));
    if (r.thrown) ev::throwValue(r.value);
    return r.value;
}

const ListView* listViewOf(Value list) {
    const Value target = ev::proxyTarget(list);
    return ev::isObject(target) ? viewOf(target) : nullptr;
}

void* listViewState(Value list, uint32_t kindTag) {
    const ListView* v = listViewOf(list);
    return v && v->kindTag == kindTag ? v->state.get() : nullptr;
}

Value makeListProxy(ListView view) {
    const ev::Persistent proto(view.proto);
    ensureClasses();
    // (Held by the target's prototype from here on, not by the view.)
    view.proto = ev::undefined();
    const ev::Persistent target(g_listTargetClass.createInstance(
        std::make_unique<ListView>(std::move(view)), ev::Finalize::Deferred));
    if (ev::isObject(proto.get())) ev::setPrototype(target.get(), proto.get());
    const ev::GlobalValue proxy = ev::globalValue("Proxy");
    if (!proxy.found) return target.get();
    const ev::Persistent ctor(proxy.value), handler(g_listHandlerClass.prototype());
    const Value args[2] = {target.get(), handler.get()};
    const ev::CallResult r = ev::construct(ctor.get(), std::span<const Value>(args, 2));
    return r.thrown ? target.get() : r.value;
}

}  // namespace bro::bronze_host
