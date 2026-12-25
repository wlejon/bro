// <form> and <select> as WebIDL's legacy platform objects: their wrappers have
// the indexed properties of their controls and options, and a form the named
// ones of its controls, which come before its own members (`form.action` is
// the control of that name when there is one).
//
// The wrapper is a Proxy over the element's handle, one handler a realm.
// Everything that is no index and no control's name goes on to the handle.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_form_objects.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_list_iteration.h"
#include "bronze_host/host_list_proxy.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/element.h"
#include "layout/form_validation.h"

#include <algorithm>
#include <initializer_list>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

HostClass g_indexedHandlerClass;

HostNodeState* stateBehind(Value target) {
    auto* st = static_cast<HostNodeState*>(nodeHostClass().unwrap(target));
    if (!st || !st->el) return nullptr;
    hostSweepTouch(st);
    return st;
}

std::vector<dom::Element*> itemsOf(dom::Element* el) {
    return dom::isHtmlTag(el, "SELECT") ? dom::optionsOf(el) : listedElementsOf(el);
}

// What every element's handle has of its own, which a control's name hides.
bool isElementOwn(const std::string& key) { return key == "nodeType" || key == "tagName" || key == "nodeName"; }

bool named(const dom::Element* el, const std::string& name) {
    return el->getAttribute("id") == name || el->getAttribute("name") == name;
}

// The images of a form, which it answers to by name when no control has it.
void collectImages(dom::Element* form, dom::Element* under, const std::string& name, std::vector<dom::Element*>& out) {
    for (dom::Element* el : under->children()) {
        if (dom::isHtmlTag(el, "IMG") && named(el, name) && dom::formOwner(el) == form) out.push_back(el);
        collectImages(form, el, name, out);
    }
}

std::vector<dom::Element*> formElementsNamed(dom::Element* form, const std::string& name) {
    std::vector<dom::Element*> out = listedElementsOf(form);
    std::erase_if(out, [&](const dom::Element* el) { return !named(el, name); });
    if (out.empty()) collectImages(form, form, name, out);
    return out;
}

// form[name]: the control, a list when there are several, or the control that
// had been asked for by that name before it changed it. Undefined for none.
Value formNamed(HostNodeState* st, const std::string& name) {
    dom::Element* form = st->el;
    if (name.empty() || !dom::mayNameControl(form->document(), name)) return ev::undefined();
    const std::vector<dom::Element*> found = formElementsNamed(form, name);
    if (found.size() > 1) {
        const StateRef ref(st);
        return makeLiveCollection(
            [ref, name] { return ref->el ? formElementsNamed(ref->el, name) : std::vector<dom::Element*>{}; },
            CollectionKind::RadioNodes);
    }
    const ev::Persistent past(hostCachedMember(st, "pastNames", [] { return ev::createObject(); }));
    const std::string key = ":" + name;  // (never one of Object.prototype's)
    if (found.empty()) {
        const Value was = ev::getProperty(past.get(), key);
        dom::Element* el = hostElementOf(was);
        return el && dom::formOwner(el) == form ? was : ev::undefined();
    }
    const ev::Persistent value(hostElementValue(found.front()));
    ev::setProperty(past.get(), key, value.get());
    dom::noteControlName(name);
    return value.get();
}

// The named property as it shows: a property set on the form itself before
// there was a control of that name stays.
Value visibleNamed(HostNodeState* st, Value target, Value key, const std::string& name) {
    if (!dom::isHtmlTag(st->el, "FORM")) return ev::undefined();
    const ev::Persistent value(formNamed(st, name));
    if (ev::isUndefined(value.get()) || isElementOwn(name)) return value.get();
    return ev::isUndefined(reflectCall("getOwnPropertyDescriptor", {target, key})) ? value.get() : ev::undefined();
}

Value trapGet(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1);
    HostNodeState* st = stateBehind(target);
    if (st && !ev::isSymbol(key)) {
        const std::string name = ev::toUtf8(key);
        uint32_t index = 0;
        if (isIndexKey(name, index)) {
            const std::vector<dom::Element*> items = itemsOf(st->el);
            if (index < items.size()) return hostElementValue(items[index]);
        } else if (const Value v = visibleNamed(st, target, key, name); !ev::isUndefined(v)) {
            return v;
        }
    }
    return reflectGet(target, key, argAt(a, 2));
}

Value trapSet(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1);
    HostNodeState* st = stateBehind(target);
    if (st && !ev::isSymbol(key)) {
        const std::string name = ev::toUtf8(key);
        uint32_t index = 0;
        if (isIndexKey(name, index)) {
            if (!dom::isHtmlTag(st->el, "SELECT")) return ev::fromBool(false);
            setOptionAt(st->el, index, argAt(a, 2));
            return ev::fromBool(true);
        }
        if (!ev::isUndefined(visibleNamed(st, target, key, name))) return ev::fromBool(false);
    }
    return reflectCall("set", {target, key, argAt(a, 2), argAt(a, 3)});
}

Value trapHas(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1);
    HostNodeState* st = stateBehind(target);
    if (st && !ev::isSymbol(key)) {
        const std::string name = ev::toUtf8(key);
        uint32_t index = 0;
        if (isIndexKey(name, index)) {
            if (index < itemsOf(st->el).size()) return ev::fromBool(true);
        } else if (!ev::isUndefined(visibleNamed(st, target, key, name))) {
            return ev::fromBool(true);
        }
    }
    return reflectCall("has", {target, key});
}

Value trapDelete(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1);
    HostNodeState* st = stateBehind(target);
    if (st && !ev::isSymbol(key)) {
        const std::string name = ev::toUtf8(key);
        uint32_t index = 0;
        if (isIndexKey(name, index)) return ev::fromBool(index >= itemsOf(st->el).size());
        if (!ev::isUndefined(visibleNamed(st, target, key, name))) return ev::fromBool(false);
    }
    return reflectCall("deleteProperty", {target, key});
}

Value trapDefine(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1);
    HostNodeState* st = stateBehind(target);
    if (st && !ev::isSymbol(key)) {
        const std::string name = ev::toUtf8(key);
        uint32_t index = 0;
        if (isIndexKey(name, index)) {
            if (!dom::isHtmlTag(st->el, "SELECT") || !reflectHas(argAt(a, 2), ev::fromUtf8("value")))
                return ev::fromBool(false);
            setOptionAt(st->el, index, ev::getProperty(argAt(a, 2), "value"));
            return ev::fromBool(true);
        }
        if (!ev::isUndefined(visibleNamed(st, target, key, name))) return ev::fromBool(false);
    }
    return reflectCall("defineProperty", {target, key, argAt(a, 2)});
}

Value descriptorOf(Value value, bool writable, bool enumerable) {
    const ev::Persistent v(value);
    ObjectBuilder d;
    d.set("value", v.get());
    d.set("writable", ev::fromBool(writable));
    d.set("enumerable", ev::fromBool(enumerable));
    d.set("configurable", ev::fromBool(true));
    return d.get();
}

Value trapDescriptor(Value, std::span<const Value> a) {
    const Value target = argAt(a, 0), key = argAt(a, 1);
    HostNodeState* st = stateBehind(target);
    if (st && !ev::isSymbol(key)) {
        const std::string name = ev::toUtf8(key);
        uint32_t index = 0;
        if (isIndexKey(name, index)) {
            const std::vector<dom::Element*> items = itemsOf(st->el);
            if (index >= items.size()) return ev::undefined();
            return descriptorOf(hostElementValue(items[index]), dom::isHtmlTag(st->el, "SELECT"), true);
        }
        if (const Value v = visibleNamed(st, target, key, name); !ev::isUndefined(v)) return descriptorOf(v, false, false);
    }
    return reflectCall("getOwnPropertyDescriptor", {target, key});
}

// The indices, the names of a form's controls, then what was set on the
// element itself.
Value trapOwnKeys(Value, std::span<const Value> a) {
    HostNodeState* st = stateBehind(argAt(a, 0));
    const ev::Persistent own(reflectCall("ownKeys", {argAt(a, 0)}));
    if (!st || !ev::isObject(own.get())) return own.get();
    const std::vector<dom::Element*> items = itemsOf(st->el);
    std::vector<std::string> keys;
    for (size_t i = 0; i < items.size(); ++i) keys.push_back(std::to_string(i));
    std::vector<ev::Persistent> rest;
    const auto count = static_cast<uint32_t>(ev::toDouble(ev::getProperty(own.get(), "length")));
    std::vector<std::string> ownNames;
    for (uint32_t i = 0; i < count; ++i) {
        const Value key = ev::getElement(own.get(), i);
        const std::string name = ev::isSymbol(key) ? std::string() : ev::toUtf8(key);
        if (isElementOwn(name)) continue;
        if (!name.empty()) ownNames.push_back(name);
        rest.emplace_back(key);
    }
    if (dom::isHtmlTag(st->el, "FORM")) {
        uint32_t index = 0;
        for (const dom::Element* el : items) {
            for (const char* attr : {"id", "name"}) {
                const std::string& name = el->getAttribute(attr);
                if (name.empty() || isIndexKey(name, index)) continue;
                if (std::find(keys.begin(), keys.end(), name) != keys.end()) continue;
                if (std::find(ownNames.begin(), ownNames.end(), name) == ownNames.end()) keys.push_back(name);
            }
        }
    }
    return hostArrayOf(keys.size() + rest.size(), [&](size_t i) {
        return i < keys.size() ? ev::fromUtf8(keys[i]) : rest[i - keys.size()].get();
    });
}

}  // namespace

bool isIndexKey(const std::string& key, uint32_t& out) {
    if (key.empty() || key.size() > 9 || (key.size() > 1 && key[0] == '0')) return false;
    uint32_t v = 0;
    for (const char c : key) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<uint32_t>(c - '0');
    }
    out = v;
    return true;
}

std::vector<dom::Element*> listedElementsOf(dom::Element* form) {
    std::vector<dom::Element*> out;
    if (!form) return out;
    layout::collectFormElements(form, out);
    std::erase_if(out, [](const dom::Element* el) {
        return dom::isHtmlTag(el, "INPUT") && dom::inputKindOf(el) == dom::InputKind::Image;
    });
    return out;
}

Value indexedElementValue(dom::Element* el, Value handle) {
    if (!dom::isHtmlTag(el, "FORM") && !dom::isHtmlTag(el, "SELECT")) return handle;
    const ev::Persistent target(handle);
    if (!g_indexedHandlerClass.installed()) {
        g_indexedHandlerClass.install(
            "__BroIndexedElementHandler", 0, nullptr,
            [](ObjectBuilder& b) {
                b.def("get", 3, trapGet);
                b.def("set", 4, trapSet);
                b.def("has", 2, trapHas);
                b.def("deleteProperty", 2, trapDelete);
                b.def("defineProperty", 3, trapDefine);
                b.def("getOwnPropertyDescriptor", 2, trapDescriptor);
                b.def("ownKeys", 1, trapOwnKeys);
            },
            /*global=*/false);
    }
    const ev::GlobalValue proxy = ev::globalValue("Proxy");
    if (!proxy.found) return target.get();
    const ev::Persistent ctor(proxy.value), handler(g_indexedHandlerClass.prototype());
    const Value args[2] = {target.get(), handler.get()};
    const ev::CallResult r = ev::construct(ctor.get(), std::span<const Value>(args, 2));
    return r.thrown ? target.get() : r.value;
}

Value indexedElementHandle(Value v) {
    const Value target = ev::proxyTarget(v);
    if (ev::isUndefined(target)) return target;
    const HostNodeState* st = stateBehind(target);
    return st && (dom::isHtmlTag(st->el, "FORM") || dom::isHtmlTag(st->el, "SELECT")) ? target : ev::undefined();
}

}  // namespace bro::bronze_host
