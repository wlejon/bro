// The DOM's list interfaces and list objects (host_dom_lists.h).
//
// The prototypes carry what the web puts there: NodeList's length / item /
// forEach / entries / keys / values / [Symbol.iterator], HTMLCollection's
// length / item / namedItem / [Symbol.iterator]. The iteration members are
// Array.prototype's, generic over anything with a length and indices
// (host_list_iteration.h), so they serve a static list and a live one alike.

#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_list_iteration.h"
#include "bronze_host/host_list_proxy.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_values.h"
#include "dom/control_state.h"
#include "dom/element.h"
#include "dom/node.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>

namespace bro::bronze_host {

namespace {

HostClass g_nodeListClass;
HostClass g_htmlCollectionClass;
HostClass g_htmlOptionsCollectionClass;
HostClass g_htmlFormControlsCollectionClass;
HostClass g_radioNodeListClass;
HostClass g_domTokenListClass;
HostClass g_domStringMapClass;
HostClass g_mediaQueryListClass;

constexpr uint32_t kElementsTag = 0x454C5453u;  // 'ELTS'
constexpr uint32_t kRadiosTag = 0x5241444Fu;    // 'RADO'

// What `items` answered, asked again when `version` has moved (or at every
// read, without one).
struct ElementSource {
    std::function<std::vector<dom::Element*>()> items;
    std::function<uint64_t()> version;
    CollectionKind kind = CollectionKind::HTMLCollection;
    std::vector<dom::Element*> els;
    uint64_t at = 0;
    bool read = false;

    const std::vector<dom::Element*>& operator()() {
        const uint64_t now = version ? version() : 0;
        if (!version || !read || now != at) els = items();
        read = true;
        at = now;
        return els;
    }
};

Value illegalListConstructor(Value, std::span<const Value>) {
    return ev::throwTypeError("Illegal constructor");
}

uint32_t listLength(Value self) {
    uint32_t n = 0;
    lengthWithin(ev::toDouble(ev::getProperty(self, "length")), kMaxHostListLength, n);
    return n;
}

// A live list's length. (A static one has its own.)
Value liveLength(Value self, std::span<const Value>) {
    const ListView* v = listViewOf(self);
    return v ? ev::fromDouble(v->length()) : ev::throwTypeError("Illegal invocation");
}

// item(index): the node at `index`, or null.
Value listItem(Value self, std::span<const Value> a) {
    const ev::Persistent held(self);
    const uint32_t index = jsToUint32(hostNumber(argAt(a, 0)));
    if (const ListView* v = listViewOf(held.get())) {
        Value out = ev::undefined();
        return v->item(index, out) ? out : ev::null();
    }
    if (index >= listLength(held.get())) return ev::null();
    const Value v = ev::getElement(held.get(), index);
    return ev::isUndefined(v) ? ev::null() : v;
}

bool isHtml(const dom::Element* el) { return el->ns() == dom::Element::Namespace::HTML; }

// An element's own name for a collection's named properties: its id, or (an
// HTML element's) name attribute.
bool elementNamed(const dom::Element* el, const std::string& name) {
    if (!el || name.empty()) return false;
    return el->getAttribute("id") == name || (isHtml(el) && el->getAttribute("name") == name);
}

// The first element whose id, or whose name, is `name`. Several of one name
// in a form's controls (radios, checkboxes) are given together.
bool elementCalled(const std::shared_ptr<ElementSource>& src, const std::string& name, Value& out) {
    const std::vector<dom::Element*>& els = (*src)();
    const auto called = [&name](const dom::Element* el) { return elementNamed(el, name); };
    const auto first = std::find_if(els.begin(), els.end(), called);
    if (first == els.end()) return false;
    if (src->kind == CollectionKind::FormControls && std::find_if(first + 1, els.end(), called) != els.end()) {
        out = makeLiveCollection(
            [src, name]() {
                std::vector<dom::Element*> all = (*src)();
                std::erase_if(all, [&name](const dom::Element* el) { return !elementNamed(el, name); });
                return all;
            },
            CollectionKind::RadioNodes);
        return true;
    }
    out = hostElementValue(*first);
    return true;
}

Value listNamedItem(Value self, std::span<const Value> a) {
    const ev::Persistent held(self);
    const std::string name = hostDomString(argAt(a, 0));
    const ListView* v = listViewOf(held.get());
    if (!v) return ev::throwTypeError("Illegal invocation");
    Value out = ev::undefined();
    return v->named && v->named(name, out) ? out : ev::null();
}

std::vector<std::string> namesOf(const std::vector<dom::Element*>& els) {
    std::vector<std::string> names;
    for (const dom::Element* el : els) {
        if (el->hasAttribute("id")) names.push_back(el->getAttribute("id"));
        if (isHtml(el) && el->hasAttribute("name")) names.push_back(el->getAttribute("name"));
    }
    return names;
}

std::string radioValue(const dom::Element* el) {
    return el->hasAttribute("value") ? el->getAttribute("value") : std::string("on");
}

ElementSource& radiosOf(Value self) {
    void* state = listViewState(self, kRadiosTag);
    if (!state) ev::throwTypeError("Illegal invocation");
    return *static_cast<ElementSource*>(state);
}

// RadioNodeList.value: the checked radio's; setting it checks the first radio
// of that value.
Value checkedRadioValue(Value self, std::span<const Value>) {
    for (const dom::Element* el : radiosOf(self)())
        if (dom::isRadio(el) && dom::isChecked(el)) return ev::fromUtf8(radioValue(el));
    return ev::fromUtf8("");
}

Value checkRadioOfValue(Value self, std::span<const Value> a) {
    const ev::Persistent held(self);
    const std::string want = hostDomString(argAt(a, 0));
    for (dom::Element* el : radiosOf(held.get())()) {
        if (!dom::isRadio(el) || radioValue(el) != want) continue;
        dom::setChecked(el, true);
        break;
    }
    return ev::undefined();
}

void decorateNodeListProto(ObjectBuilder& b) {
    b.accessor("length", liveLength, nullptr);
    b.def("item", 1, listItem);
    installArrayLikeIteration(b.get(), /*withForEach=*/true);
}

void decorateCollectionProto(ObjectBuilder& b) {
    b.accessor("length", liveLength, nullptr);
    b.def("item", 1, listItem);
    b.def("namedItem", 1, listNamedItem);
    installArrayLikeIteration(b.get(), /*withForEach=*/false);
}

void decorateRadioNodeListProto(ObjectBuilder& b) {
    b.accessor("value", checkedRadioValue, checkRadioOfValue);
}

const HostClass& collectionClass(CollectionKind kind) {
    switch (kind) {
        case CollectionKind::FormControls: return g_htmlFormControlsCollectionClass;
        case CollectionKind::RadioNodes: return g_radioNodeListClass;
        case CollectionKind::HTMLCollection: break;
    }
    return g_htmlCollectionClass;
}

}  // namespace

void installDomListInterfaces() {
    g_nodeListClass.install("NodeList", 0, illegalListConstructor, decorateNodeListProto);
    g_htmlCollectionClass.install("HTMLCollection", 0, illegalListConstructor, decorateCollectionProto);
    g_htmlOptionsCollectionClass.install("HTMLOptionsCollection", 0, illegalListConstructor, nullptr);
    g_htmlOptionsCollectionClass.inherit(g_htmlCollectionClass);
    g_htmlFormControlsCollectionClass.install("HTMLFormControlsCollection", 0, illegalListConstructor,
                                              nullptr);
    g_htmlFormControlsCollectionClass.inherit(g_htmlCollectionClass);
    g_radioNodeListClass.install("RadioNodeList", 0, illegalListConstructor, decorateRadioNodeListProto);
    g_radioNodeListClass.inherit(g_nodeListClass);
    g_domTokenListClass.install("DOMTokenList", 0, illegalListConstructor, decorateDomTokenListProto);
    g_domStringMapClass.install("DOMStringMap", 0, illegalListConstructor, nullptr);
    g_mediaQueryListClass.install("MediaQueryList", 0, illegalListConstructor, nullptr);
    // A MediaQueryList is an EventTarget (host_matchmedia.cpp).
    ev::GlobalValue et = ev::globalValue("EventTarget");
    if (et.found && ev::isFunction(et.value)) {
        ev::Persistent etCtor(et.value);
        ev::Persistent etProto(ev::getProperty(etCtor.get(), "prototype"));
        if (ev::isObject(etProto.get())) {
            ev::Persistent mqlProto(g_mediaQueryListClass.prototype());
            ev::setPrototype(mqlProto.get(), etProto.get());
            ev::Persistent mqlCtor(g_mediaQueryListClass.constructor());
            ev::setPrototype(mqlCtor.get(), etCtor.get());
        }
    }
}

Value domTokenListProto() { return g_domTokenListClass.prototype(); }
Value domStringMapProto() { return g_domStringMapClass.prototype(); }
Value mediaQueryListProto() { return g_mediaQueryListClass.prototype(); }

Value makeStaticNodeList(const std::vector<dom::Element*>& nodes) {
    ev::Persistent list(ev::createObject());
    Value proto = g_nodeListClass.prototype();
    if (ev::isObject(proto)) ev::setPrototype(list.get(), proto);
    for (size_t i = 0; i < nodes.size(); ++i) {
        Value v = hostElementValue(nodes[i]);
        list.set(ev::setElement(list.get(), static_cast<uint32_t>(i), v));
    }
    ev::PropertyAttributes lengthAttrs{false, false, true};
    list.set(ev::defineProperty(list.get(), "length", ev::fromDouble(static_cast<double>(nodes.size())),
                                lengthAttrs));
    return list.get();
}

Value makeLiveNodeList(std::function<std::vector<dom::Node*>()> items) {
    ListView view;
    view.proto = g_nodeListClass.prototype();
    view.length = [items]() { return static_cast<uint32_t>(items().size()); };
    view.item = [items](uint32_t i, Value& out) {
        const std::vector<dom::Node*> nodes = items();
        if (i >= nodes.size()) return false;
        out = hostNodeValue(nodes[i]);
        return true;
    };
    return makeListProxy(std::move(view));
}

Value makeLiveNodeListOver(std::function<const std::vector<dom::Node*>*()> list) {
    ListView view;
    view.proto = g_nodeListClass.prototype();
    view.length = [list]() {
        const std::vector<dom::Node*>* nodes = list();
        return nodes ? static_cast<uint32_t>(nodes->size()) : 0u;
    };
    view.item = [list](uint32_t i, Value& out) {
        const std::vector<dom::Node*>* nodes = list();
        if (!nodes || i >= nodes->size()) return false;
        out = hostNodeValue((*nodes)[i]);
        return true;
    };
    return makeListProxy(std::move(view));
}

Value makeLiveCollection(std::function<std::vector<dom::Element*>()> items, CollectionKind kind,
                         std::function<uint64_t()> version) {
    auto src = std::make_shared<ElementSource>();
    src->items = std::move(items);
    src->version = std::move(version);
    src->kind = kind;
    ListView view;
    view.proto = collectionClass(kind).prototype();
    view.kindTag = kind == CollectionKind::RadioNodes ? kRadiosTag : kElementsTag;
    view.state = src;
    view.length = [src]() { return static_cast<uint32_t>((*src)().size()); };
    view.item = [src](uint32_t i, Value& out) {
        const std::vector<dom::Element*>& els = (*src)();
        if (i >= els.size()) return false;
        out = hostElementValue(els[i]);
        return true;
    };
    if (kind != CollectionKind::RadioNodes) {
        view.hasName = [src](const std::string& name) {
            const std::vector<dom::Element*>& els = (*src)();
            return std::any_of(els.begin(), els.end(), [&name](const dom::Element* el) { return elementNamed(el, name); });
        };
        view.named = [src](const std::string& name, Value& out) { return elementCalled(src, name, out); };
        view.names = [src]() { return namesOf((*src)()); };
    }
    return makeListProxy(std::move(view));
}

Value hostChildNodesList(HostNodeState* st) {
    if (!st || !st->node) return ev::undefined();
    if (ev::isUndefined(st->childNodesObj.get())) {
        StateRef ref(st);
        // (Read in place: walking it by index copies nothing.)
        st->childNodesObj.set(makeLiveNodeListOver([ref]() -> const std::vector<dom::Node*>* {
            return ref->node ? &ref->node->childNodes() : nullptr;
        }));
    }
    return st->childNodesObj.get();
}

Value hostChildrenCollection(HostNodeState* st) {
    if (!st || !st->node) return ev::undefined();
    if (ev::isUndefined(st->childrenObj.get())) {
        StateRef ref(st);
        st->childrenObj.set(makeLiveCollection([ref]() -> std::vector<dom::Element*> {
            std::vector<dom::Element*> out;
            if (!ref->node) return out;
            for (dom::Node* n : ref->node->childNodes())
                if (n->nodeType() == dom::NodeType::Element) out.push_back(static_cast<dom::Element*>(n));
            return out;
        }, CollectionKind::HTMLCollection, [ref]() -> uint64_t {
            // (Never the number of a list: the node may go, and leave none.)
            return ref->node ? ref->node->childListVersion() : ~uint64_t{0};
        }));
    }
    return st->childrenObj.get();
}

Value hostCachedMember(HostNodeState* st, const char* name, const std::function<Value()>& make) {
    if (ev::isUndefined(st->membersObj.get())) st->membersObj.set(ev::createObject());
    const Value had = ev::getProperty(st->membersObj.get(), name);
    if (!ev::isUndefined(had)) return had;
    const ev::Persistent made(make());
    st->membersObj.set(ev::setProperty(st->membersObj.get(), name, made.get()));
    return made.get();
}

}  // namespace bro::bronze_host
