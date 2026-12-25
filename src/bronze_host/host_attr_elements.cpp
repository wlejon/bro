#include "bronze_host/host_attr_elements.h"

#include "bronze_host/host_element.h"
#include "bronze_host/host_list_iteration.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/element.h"
#include "dom/node_handle.h"
#include "dom/shadow_root.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

// An element script named, for as long as it lives. A handle finds it in the
// document it was in then; one adopted by another since is found by its entry.
class Named {
public:
    explicit Named(dom::Element* el) : handle_(el->document(), el), at_(el), id_(el->nodeId()) {}

    dom::Element* get() const {
        if (dom::Element* el = handle_.get()) return el;
        const HostNodeState* st = hostNodeStateIfAny(at_);
        return st && st->el && st->el->nodeId() == id_ ? st->el : nullptr;
    }

private:
    dom::ElementHandle handle_;
    const dom::Element* at_;  // compared, never followed
    uint32_t id_;
};

}  // namespace

// By content attribute. The attribute is "" while one is set.
struct AttrElements {
    std::map<std::string, std::vector<Named>> set;
};

namespace {

// Whether `other` is in the tree of `el` or of a host it is in the shadow of.
bool canName(const dom::Element* el, const dom::Element* other) {
    const dom::Node* in = dom::treeRootOf(other);
    for (const dom::Node* root = dom::treeRootOf(el); root;) {
        if (root == in) return true;
        const auto* shadow = dynamic_cast<const dom::ShadowRoot*>(root);
        root = shadow ? dom::treeRootOf(shadow->host()) : nullptr;
    }
    return false;
}

// Those script set that `el` can see from where it is now.
std::vector<dom::Element*> namedByScript(dom::Element* el, const char* attr) {
    std::vector<dom::Element*> out;
    if (!hostHasNodeState(el)) return out;
    const std::shared_ptr<AttrElements> named = hostNodeStateFor(el)->attrElements;
    if (!named) return out;
    const auto it = named->set.find(attr);
    if (it == named->set.end()) return out;
    for (const Named& n : it->second) {
        dom::Element* other = n.get();
        if (other && canName(el, other)) out.push_back(other);
    }
    return out;
}

void setNamed(dom::Element* el, const char* attr, std::vector<Named> named) {
    HostNodeState* st = hostNodeStateFor(el);
    if (!st->attrElements) st->attrElements = std::make_shared<AttrElements>();
    st->attrElements->set.insert_or_assign(attr, std::move(named));
    writeReflected(el, attr, "");
}

void clearNamed(dom::Element* el, const char* attr) {
    HostNodeState* st = hostNodeStateFor(el);
    if (st->attrElements) st->attrElements->set.erase(attr);
    removeReflected(el, attr);
}

// The elements an attribute holding a list of ids names.
std::vector<dom::Element*> attrElementList(dom::Element* el, const char* attr) {
    const std::string ids = el->getAttribute(attr);
    if (ids.empty()) return namedByScript(el, attr);
    constexpr const char* kSpace = " \t\n\f\r";
    std::vector<dom::Element*> out;
    for (size_t at = ids.find_first_not_of(kSpace); at != std::string::npos;) {
        const size_t end = ids.find_first_of(kSpace, at);
        if (dom::Element* other = dom::elementByIdNear(el, ids.substr(at, end - at))) out.push_back(other);
        at = end == std::string::npos ? end : ids.find_first_not_of(kSpace, end);
    }
    return out;
}

// A frozen array of them: the one it answered with before while it holds the
// same elements.
Value frozenList(dom::Element* el, const char* idl, const std::vector<dom::Element*>& list) {
    HostNodeState* st = hostNodeStateFor(el);
    if (ev::isUndefined(st->membersObj.get())) st->membersObj.set(ev::createObject());
    const ev::Persistent had(ev::getProperty(st->membersObj.get(), idl));
    if (ev::isArray(had.get()) && ev::toDouble(ev::getProperty(had.get(), "length")) == static_cast<double>(list.size())) {
        bool same = true;
        for (size_t i = 0; same && i < list.size(); ++i)
            same = hostElementOf(ev::getElement(had.get(), static_cast<uint32_t>(i))) == list[i];
        if (same) return had.get();
    }
    ev::Persistent made(hostArrayOf(list.size(), [&](size_t i) -> Value { return hostElementValue(list[i]); }));
    made.set(ev::freeze(made.get()));
    st->membersObj.set(ev::setProperty(st->membersObj.get(), idl, made.get()));
    return made.get();
}

// WebIDL sequence<Element>.
std::vector<Named> elementSequence(Value given, const char* idl) {
    const ev::Persistent source(given);
    const bool iterable = ev::isObject(source.get()) &&
                          (ev::isArray(source.get()) || ev::isFunction(getSymbolKeyed(source.get(), symbolIterator())));
    if (!iterable) ev::throwTypeError(std::string(idl) + ": the value is not a sequence of Elements");
    const ev::Persistent array(ev::globalValue("Array").value);
    const ev::Persistent from(ev::getProperty(array.get(), "from"));
    const Value arg = source.get();
    const ev::CallResult made = ev::call(from.get(), array.get(), std::span<const Value>(&arg, 1));
    if (made.thrown) ev::throwValue(made.value);
    const ev::Persistent list(made.value);
    const double length = ev::toDouble(ev::getProperty(list.get(), "length"));
    std::vector<Named> out;
    for (uint32_t i = 0; i < length; ++i) {
        dom::Element* other = hostElementOf(ev::getElement(list.get(), i));
        if (!other) ev::throwTypeError(std::string(idl) + ": the sequence holds a value that is not an Element");
        out.emplace_back(other);
    }
    return out;
}

void decorateAttrElementList(ObjectBuilder& b, const char* idl, const char* attr) {
    b.accessor(
        idl,
        [idl, attr](Value self, std::span<const Value>) -> Value {
            dom::Element* el = hostElementOf(self);
            if (!el || !el->hasAttribute(attr)) return ev::null();
            return frozenList(el, idl, attrElementList(el, attr));
        },
        [idl, attr](Value self, std::span<const Value> a) -> Value {
            const ev::Persistent target(self);
            const Value given = argAt(a, 0);
            if (ev::isNull(given) || ev::isUndefined(given)) {
                if (dom::Element* el = hostElementOf(target.get())) clearNamed(el, attr);
                return ev::undefined();
            }
            std::vector<Named> named = elementSequence(given, idl);
            if (dom::Element* el = hostElementOf(target.get())) setNamed(el, attr, std::move(named));
            return ev::undefined();
        });
}

}  // namespace

dom::Element* attrElement(dom::Element* el, const char* attr) {
    if (!el || !el->hasAttribute(attr)) return nullptr;
    const std::string id = el->getAttribute(attr);
    if (!id.empty()) return dom::elementByIdNear(el, id);
    const std::vector<dom::Element*> named = namedByScript(el, attr);
    return named.empty() ? nullptr : named.front();
}

void decorateAttrElement(ObjectBuilder& b, const char* idl, const char* attr) {
    b.accessor(
        idl,
        [attr](Value self, std::span<const Value>) -> Value {
            return hostElementValue(attrElement(hostElementOf(self), attr));
        },
        [idl, attr](Value self, std::span<const Value> a) -> Value {
            const Value given = argAt(a, 0);
            dom::Element* el = hostElementOf(self);
            const bool none = ev::isNull(given) || ev::isUndefined(given);
            dom::Element* other = none ? nullptr : hostElementOf(given);
            if (!none && !other) return ev::throwTypeError(std::string(idl) + ": the value is not an Element");
            if (!el) return ev::undefined();
            if (none) clearNamed(el, attr);
            else setNamed(el, attr, {Named(other)});
            return ev::undefined();
        });
}

void decorateAriaElements(ObjectBuilder& b) {
    decorateAttrElement(b, "ariaActiveDescendantElement", "aria-activedescendant");
    decorateAttrElementList(b, "ariaControlsElements", "aria-controls");
    decorateAttrElementList(b, "ariaDescribedByElements", "aria-describedby");
    decorateAttrElementList(b, "ariaDetailsElements", "aria-details");
    decorateAttrElementList(b, "ariaErrorMessageElements", "aria-errormessage");
    decorateAttrElementList(b, "ariaFlowToElements", "aria-flowto");
    decorateAttrElementList(b, "ariaLabelledByElements", "aria-labelledby");
    decorateAttrElementList(b, "ariaOwnsElements", "aria-owns");
}

}  // namespace bro::bronze_host
