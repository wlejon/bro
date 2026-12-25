// makeHostProxy: the property trap behind live DOM views (style, classList,
// dataset, localStorage). The live lists have their own (host_list_proxy.h).
//
// Normal non-callable views share one per-realm Proxy handler object (6 shared
// NativeFn traps via HostClass) and attach each view's callback pack + typed
// shared_ptr state as a native handle payload on an empty Proxy target whose
// [[Prototype]] is the WebIDL interface prototype. Each view allocates zero
// handler objects, zero trap closures, and at most one Persistent (when a
// `methods` surface is supplied).

#include "bronze_host/host_values.h"
#include "bronze_host/host_proxy.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_list_iteration.h"

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

struct TrapPack {
    HostProxyTraps t;
    ev::Persistent methods;
};

HostClass g_hostProxyTargetClass;
HostClass g_hostProxyHandlerClass;

void destroyTrapPack(void* p) {
    delete static_cast<TrapPack*>(p);
}

std::vector<ev::Persistent> listElements(Value listIn) {
    std::vector<ev::Persistent> out;
    if (!ev::isObject(listIn)) return out;
    const Rooted list(listIn);
    uint32_t n = 0;
    if (!lengthWithin(ev::toDouble(ev::getProperty(list, "length")), kMaxHostListLength, n)) return out;
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) out.emplace_back(ev::getElement(list, i));
    return out;
}

std::vector<Value> currentValues(const std::vector<ev::Persistent>& rooted) {
    std::vector<Value> out;
    out.reserve(rooted.size());
    for (const ev::Persistent& p : rooted) out.push_back(p.get());
    return out;
}

TrapPack* unwrapPack(Value target) {
    if (!g_hostProxyTargetClass.installed()) return nullptr;
    return static_cast<TrapPack*>(g_hostProxyTargetClass.unwrap(target));
}

Value sharedTrapGet(Value, std::span<const Value> a) {
    TrapPack* pack = unwrapPack(argAt(a, 0));
    if (!pack) return ev::undefined();
    Value key = argAt(a, 1);
    Value target = argAt(a, 0);
    Value receiver = argAt(a, 2);

    if (ev::isSymbol(key)) {
        if (!ev::isUndefined(pack->methods.get())) {
            Value m = reflectGet(pack->methods.get(), key, receiver);
            if (!ev::isUndefined(m)) return m;
        }
        Value proto = ev::getPrototype(target);
        if (ev::isObject(proto)) return reflectGet(proto, key, receiver);
        return ev::undefined();
    }

    if (!ev::isUndefined(pack->methods.get())) {
        Value m = reflectGet(pack->methods.get(), key, receiver);
        if (!ev::isUndefined(m)) return m;
    }
    Value proto = ev::getPrototype(target);
    if (ev::isObject(proto)) {
        Value m = reflectGet(proto, key, receiver);
        if (!ev::isUndefined(m)) return m;
    }

    const std::string k = ev::toUtf8(key);
    Value out = ev::undefined();
    if (pack->t.get && pack->t.get(k, out)) return out;
    return ev::undefined();
}

Value sharedTrapSet(Value, std::span<const Value> a) {
    TrapPack* pack = unwrapPack(argAt(a, 0));
    if (!pack) return ev::fromBool(true);
    Value key = argAt(a, 1);
    if (ev::isSymbol(key)) return ev::fromBool(true);
    const std::string k = ev::toUtf8(key);
    if (pack->t.set) pack->t.set(k, argAt(a, 2));
    return ev::fromBool(true);
}

Value sharedTrapHas(Value, std::span<const Value> a) {
    TrapPack* pack = unwrapPack(argAt(a, 0));
    if (!pack) return ev::fromBool(false);
    Value key = argAt(a, 1);
    Value target = argAt(a, 0);
    Value proto = ev::getPrototype(target);

    if (!ev::isUndefined(pack->methods.get()) && reflectHas(pack->methods.get(), key))
        return ev::fromBool(true);
    if (ev::isObject(proto) && reflectHas(proto, key))
        return ev::fromBool(true);
    if (ev::isSymbol(key)) return ev::fromBool(false);
    const std::string k = ev::toUtf8(key);
    return ev::fromBool(pack->t.has && pack->t.has(k));
}

Value sharedTrapDelete(Value, std::span<const Value> a) {
    TrapPack* pack = unwrapPack(argAt(a, 0));
    if (!pack) return ev::fromBool(true);
    Value key = argAt(a, 1);
    if (ev::isSymbol(key)) return ev::fromBool(true);
    const std::string k = ev::toUtf8(key);
    if (pack->t.remove) pack->t.remove(k);
    return ev::fromBool(true);
}

Value sharedTrapOwnKeys(Value, std::span<const Value> a) {
    TrapPack* pack = unwrapPack(argAt(a, 0));
    std::vector<std::string> keys;
    if (pack && pack->t.ownKeys) keys = pack->t.ownKeys();
    return hostArrayOf(keys.size(), [&keys](size_t i) { return ev::fromUtf8(keys[i]); });
}

Value sharedTrapOwnPropDesc(Value, std::span<const Value> a) {
    TrapPack* pack = unwrapPack(argAt(a, 0));
    if (!pack) return ev::undefined();
    Value key = argAt(a, 1);
    if (ev::isSymbol(key)) return ev::undefined();
    const std::string k = ev::toUtf8(key);
    if (!(pack->t.has && pack->t.has(k))) return ev::undefined();
    Value out = ev::undefined();
    if (pack->t.get) pack->t.get(k, out);
    ObjectBuilder d;
    d.set("value", out);
    d.set("writable", ev::fromBool(true));
    d.set("enumerable", ev::fromBool(true));
    d.set("configurable", ev::fromBool(true));
    return d.get();
}

void ensureProxyClassesInstalled() {
    if (!g_hostProxyTargetClass.installed()) {
        g_hostProxyTargetClass.install("__BroHostProxyTarget", 0, nullptr, nullptr, /*global=*/false);
    }
    if (!g_hostProxyHandlerClass.installed()) {
        g_hostProxyHandlerClass.install(
            "__BroHostProxyHandler", 0, nullptr,
            [](ObjectBuilder& b) {
                b.def("get", 3, sharedTrapGet);
                b.def("set", 4, sharedTrapSet);
                b.def("has", 2, sharedTrapHas);
                b.def("deleteProperty", 2, sharedTrapDelete);
                b.def("ownKeys", 1, sharedTrapOwnKeys);
                b.def("getOwnPropertyDescriptor", 2, sharedTrapOwnPropDesc);
            },
            /*global=*/false);
    }
}

Value makeCallableProxy(HostProxyTraps traps) {
    auto pack = std::make_shared<TrapPack>();
    pack->t = std::move(traps);
    pack->methods.set(pack->t.methods);
    ev::Persistent proto(pack->t.proto);
    if (ev::isObject(pack->methods.get()) && ev::isObject(proto.get()) &&
        !ev::isNull(ev::getPrototype(pack->methods.get()))) {
        pack->methods.set(ev::setPrototype(pack->methods.get(), ev::null()));
    }

    ObjectBuilder h;
    h.def("get", 3, [pack, protoVal = proto](Value, std::span<const Value> a) -> Value {
        Value key = argAt(a, 1);
        Value receiver = argAt(a, 2);
        if (!ev::isUndefined(pack->methods.get())) {
            Value m = reflectGet(pack->methods.get(), key, receiver);
            if (!ev::isUndefined(m)) return m;
        }
        if (ev::isObject(protoVal.get())) {
            Value m = reflectGet(protoVal.get(), key, receiver);
            if (!ev::isUndefined(m)) return m;
        }
        if (ev::isSymbol(key)) return ev::undefined();
        Value out = ev::undefined();
        if (pack->t.get && pack->t.get(ev::toUtf8(key), out)) return out;
        return ev::undefined();
    });
    h.def("set", 4, [pack](Value, std::span<const Value> a) -> Value {
        Value key = argAt(a, 1);
        if (!ev::isSymbol(key) && pack->t.set) pack->t.set(ev::toUtf8(key), argAt(a, 2));
        return ev::fromBool(true);
    });
    h.def("has", 2, [pack, protoVal = proto](Value, std::span<const Value> a) -> Value {
        Value key = argAt(a, 1);
        if (!ev::isUndefined(pack->methods.get()) && reflectHas(pack->methods.get(), key))
            return ev::fromBool(true);
        if (ev::isObject(protoVal.get()) && reflectHas(protoVal.get(), key))
            return ev::fromBool(true);
        if (ev::isSymbol(key)) return ev::fromBool(false);
        return ev::fromBool(pack->t.has && pack->t.has(ev::toUtf8(key)));
    });
    h.def("deleteProperty", 2, [pack](Value, std::span<const Value> a) -> Value {
        Value key = argAt(a, 1);
        if (!ev::isSymbol(key) && pack->t.remove) pack->t.remove(ev::toUtf8(key));
        return ev::fromBool(true);
    });
    h.def("ownKeys", 1, [pack](Value, std::span<const Value>) -> Value {
        std::vector<std::string> keys;
        if (pack->t.ownKeys) keys = pack->t.ownKeys();
        return hostArrayOf(keys.size(), [&keys](size_t i) { return ev::fromUtf8(keys[i]); });
    });
    h.def("getOwnPropertyDescriptor", 2, [pack](Value, std::span<const Value> a) -> Value {
        Value key = argAt(a, 1);
        if (ev::isSymbol(key)) return ev::undefined();
        const std::string k = ev::toUtf8(key);
        if (!(pack->t.has && pack->t.has(k))) return ev::undefined();
        Value out = ev::undefined();
        if (pack->t.get) pack->t.get(k, out);
        ObjectBuilder d;
        d.set("value", out);
        d.set("writable", ev::fromBool(true));
        d.set("enumerable", ev::fromBool(true));
        d.set("configurable", ev::fromBool(true));
        return d.get();
    });
    if (pack->t.apply) {
        h.def("apply", 3, [pack](Value, std::span<const Value> a) -> Value {
            const std::vector<ev::Persistent> rooted = listElements(argAt(a, 2));
            const std::vector<Value> args = currentValues(rooted);
            return pack->t.apply(argAt(a, 1), std::span<const Value>(args));
        });
    }
    if (pack->t.construct) {
        h.def("construct", 3, [pack](Value, std::span<const Value> a) -> Value {
            const std::vector<ev::Persistent> rooted = listElements(argAt(a, 1));
            const std::vector<Value> args = currentValues(rooted);
            return pack->t.construct(std::span<const Value>(args));
        });
    }

    ev::Persistent handler(h.get());
    ev::Persistent target(ev::isUndefined(pack->t.target) ? ev::createObject() : pack->t.target);
    if (ev::isObject(proto.get())) ev::setPrototype(target.get(), proto.get());

    ev::GlobalValue proxyCtor = ev::globalValue("Proxy");
    if (!proxyCtor.found) return target.get();
    ev::Persistent ctor(proxyCtor.value);
    const Value args[2] = {target.get(), handler.get()};
    ev::CallResult r = ev::construct(ctor.get(), std::span<const Value>(args, 2));
    return r.thrown ? target.get() : r.value;
}

}  // namespace

void* hostProxyState(Value proxyOrTarget, uint32_t expectedKindTag) {
    if (!g_hostProxyTargetClass.installed()) return nullptr;
    Value target = ev::proxyTarget(proxyOrTarget);
    if (ev::isUndefined(target)) target = proxyOrTarget;
    TrapPack* pack = static_cast<TrapPack*>(g_hostProxyTargetClass.unwrap(target));
    if (!pack || pack->t.kindTag != expectedKindTag) return nullptr;
    return pack->t.state.get();
}

Value makeHostProxy(HostProxyTraps traps) {
    if (!ev::isUndefined(traps.target) || traps.apply || traps.construct) {
        return makeCallableProxy(std::move(traps));
    }

    ensureProxyClassesInstalled();

    auto* pack = new TrapPack();
    pack->t = std::move(traps);
    ev::Persistent methodsP(pack->t.methods);
    ev::Persistent protoP(pack->t.proto);
    if (!ev::isUndefined(methodsP.get())) pack->methods.set(methodsP.get());

    if (ev::isObject(pack->methods.get()) && ev::isObject(protoP.get()) &&
        !ev::isNull(ev::getPrototype(pack->methods.get()))) {
        pack->methods.set(ev::setPrototype(pack->methods.get(), ev::null()));
    }

    ev::Persistent target(
        g_hostProxyTargetClass.make(pack, destroyTrapPack, ev::Finalize::Deferred));
    if (ev::isObject(protoP.get())) {
        ev::setPrototype(target.get(), protoP.get());
    }

    ev::GlobalValue proxyCtor = ev::globalValue("Proxy");
    if (!proxyCtor.found) return target.get();
    ev::Persistent ctor(proxyCtor.value);
    const Value args[2] = {target.get(), g_hostProxyHandlerClass.prototype()};
    ev::CallResult r = ev::construct(ctor.get(), std::span<const Value>(args, 2));
    return r.thrown ? target.get() : r.value;
}

}  // namespace bro::bronze_host
