// A select's list of options as HTMLSelectElement and HTMLOptionsCollection
// have it (HTML 4.10.7, 2.6.3.3): both answer the same add, remove, length and
// indices, so each member here serves the two.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_form_objects.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_list_proxy.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_values.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/document_fragment.h"
#include "dom/element.h"
#include "dom/insertion.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

constexpr uint32_t kOptionsTag = 0x4F505453u;  // 'OPTS'
// A longer list is made by appending options, never by setting a length.
constexpr uint32_t kMaxOptions = 100000;

// The select a member was called on, itself or through its options.
dom::Element* selectBehind(Value self) {
    if (void* state = listViewState(self, kOptionsTag)) return (*static_cast<StateRef*>(state))->el;
    dom::Element* el = hostElementOf(self);
    return dom::isHtmlTag(el, "SELECT") ? el : nullptr;
}

dom::Element* requireSelect(Value self) {
    dom::Element* el = selectBehind(self);
    if (!el) ev::throwTypeError("Illegal invocation");
    return el;
}

bool optionNamed(const dom::Element* option, const std::string& name) {
    return !name.empty() && (option->getAttribute("id") == name || option->getAttribute("name") == name);
}

dom::Element* firstNamed(const dom::Element* select, const std::string& name) {
    for (dom::Element* o : dom::optionsOf(select))
        if (optionNamed(o, name)) return o;
    return nullptr;
}

void insertChecked(dom::Node* parent, dom::Node* node, dom::Node* before) {
    if (dom::checkInsertion(parent, node, before, false) != dom::InsertError::None)
        ev::throwValue(hostMakeDomError("HierarchyRequestError", "the element cannot be put in the select"));
    hostInsertNode(parent, node, before);
}

// `count` options with nothing in them, at the end.
void appendEmptyOptions(dom::Element* select, uint32_t count) {
    dom::Document* doc = select->document();
    if (!doc || count == 0) return;
    // (Leaving a fragment from its front takes time by how many are left.)
    if (count > 1000) {
        for (uint32_t i = 0; i < count; ++i) hostInsertNode(select, doc->createElement("option"), nullptr);
        return;
    }
    dom::Node* fragment = doc->createDocumentFragment();
    for (uint32_t i = 0; i < count; ++i) dom::insertUnder(fragment, doc->createElement("option"), nullptr);
    hostInsertNode(select, fragment, nullptr);
    if (fragment->childNodes().empty()) doc->freeUnlessRetained(fragment);
}

void setOptionCount(dom::Element* select, uint32_t count) {
    const std::vector<dom::Element*> options = dom::optionsOf(select);
    const auto now = static_cast<uint32_t>(options.size());
    if (count > now) {
        if (count <= kMaxOptions) appendEmptyOptions(select, count - now);
        return;
    }
    for (uint32_t i = now; i > count; --i) hostRemoveNode(options[i - 1]);
}

void removeOptionAt(const dom::Element* select, int32_t index) {
    const std::vector<dom::Element*> options = dom::optionsOf(select);
    if (index >= 0 && static_cast<size_t>(index) < options.size()) hostRemoveNode(options[static_cast<size_t>(index)]);
}

bool isAncestor(const dom::Node* above, const dom::Node* node) {
    for (const dom::Node* p = node; p; p = p->parentNode())
        if (p == above) return true;
    return false;
}

// add(element, before): `before` is an element in the select, an index, or null.
Value addOption(Value self, std::span<const Value> a) {
    dom::Element* select = requireSelect(self);
    dom::Element* el = hostElementOf(argAt(a, 0));
    if (!dom::isHtmlTag(el, "OPTION") && !dom::isHtmlTag(el, "OPTGROUP"))
        return ev::throwTypeError("add: parameter 1 is not an option or an optgroup");
    dom::Element* reference = nullptr;
    const Value before = argAt(a, 1);
    if (dom::Element* given = hostElementOf(before)) {
        if (isAncestor(el, select))
            return ev::throwValue(hostMakeDomError("HierarchyRequestError", "add: the element holds the select"));
        if (given == select || !isAncestor(select, given))
            return ev::throwValue(hostMakeDomError("NotFoundError", "add: the element to come after is not in the select"));
        if (given == el) return ev::undefined();
        reference = given;
    } else if (!ev::isUndefined(before) && !ev::isNull(before)) {
        const int32_t index = jsToInt32(hostNumber(before));
        const std::vector<dom::Element*> options = dom::optionsOf(select);
        if (index >= 0 && static_cast<size_t>(index) < options.size()) reference = options[static_cast<size_t>(index)];
        if (reference == el) return ev::undefined();
    }
    insertChecked(reference ? reference->parentNode() : select, el, reference);
    return ev::undefined();
}

Value lengthOf(Value self, std::span<const Value>) {
    return ev::fromDouble(static_cast<double>(dom::optionsOf(requireSelect(self)).size()));
}

Value setLength(Value self, std::span<const Value> a) {
    const uint32_t count = jsToUint32(hostNumber(argAt(a, 0)));
    setOptionCount(requireSelect(self), count);
    return ev::undefined();
}

Value makeOptionsCollection(HostNodeState* st) {
    auto ref = std::make_shared<StateRef>(st);
    ListView view;
    view.kindTag = kOptionsTag;
    view.state = ref;
    const ev::GlobalValue ctor = ev::globalValue("HTMLOptionsCollection");
    if (ctor.found && ev::isObject(ctor.value)) view.proto = ev::getProperty(ctor.value, "prototype");
    view.length = [ref] { return static_cast<uint32_t>(dom::optionsOf((*ref)->el).size()); };
    view.item = [ref](uint32_t i, Value& out) {
        const std::vector<dom::Element*> options = dom::optionsOf((*ref)->el);
        if (i >= options.size()) return false;
        out = hostElementValue(options[i]);
        return true;
    };
    view.hasName = [ref](const std::string& name) { return firstNamed((*ref)->el, name) != nullptr; };
    view.named = [ref](const std::string& name, Value& out) {
        dom::Element* option = firstNamed((*ref)->el, name);
        if (option) out = hostElementValue(option);
        return option != nullptr;
    };
    view.names = [ref] {
        std::vector<std::string> names;
        for (const dom::Element* o : dom::optionsOf((*ref)->el)) {
            if (o->hasAttribute("id")) names.push_back(o->getAttribute("id"));
            if (o->hasAttribute("name")) names.push_back(o->getAttribute("name"));
        }
        return names;
    };
    view.setItem = [ref](uint32_t i, Value value) {
        if (dom::Element* el = (*ref)->el) setOptionAt(el, i, value);
    };
    return makeListProxy(std::move(view));
}

}  // namespace

void setOptionAt(dom::Element* select, uint32_t index, Value value) {
    if (ev::isNull(value) || ev::isUndefined(value)) {
        removeOptionAt(select, static_cast<int32_t>(index));
        return;
    }
    dom::Element* option = hostElementOf(value);
    if (!dom::isHtmlTag(option, "OPTION")) ev::throwTypeError("the value is not an HTMLOptionElement");
    const std::vector<dom::Element*> options = dom::optionsOf(select);
    if (index < options.size()) {
        dom::Element* old = options[index];
        if (old == option) return;
        insertChecked(old->parentNode(), option, old);
        hostRemoveNode(old);
        return;
    }
    if (index >= kMaxOptions) return;
    appendEmptyOptions(select, index - static_cast<uint32_t>(options.size()));
    insertChecked(select, option, nullptr);
}

void decorateSelectOptions(ObjectBuilder& b) {
    b.accessor(
        "type",
        [](Value self, std::span<const Value>) -> Value {
            return ev::fromUtf8(requireSelect(self)->hasAttribute("multiple") ? "select-multiple" : "select-one");
        },
        nullptr);
    b.accessor("length", &lengthOf, &setLength);
    b.accessor(
        "options",
        [](Value self, std::span<const Value>) -> Value {
            requireSelect(self);
            HostNodeState* st = hostNodeStateOfValue(self);
            return hostCachedMember(st, "options", [st] { return makeOptionsCollection(st); });
        },
        nullptr);
    b.accessor(
        "selectedOptions",
        [](Value self, std::span<const Value>) -> Value {
            requireSelect(self);
            HostNodeState* st = hostNodeStateOfValue(self);
            return hostCachedMember(st, "selectedOptions", [st] {
                const StateRef ref(st);
                return makeLiveCollection([ref] {
                    std::vector<dom::Element*> out;
                    for (dom::Element* o : dom::optionsOf(ref->el))
                        if (dom::isSelected(o)) out.push_back(o);
                    return out;
                });
            });
        },
        nullptr);
    b.def("item", 1, [](Value self, std::span<const Value> a) -> Value {
        const uint32_t index = jsToUint32(hostNumber(argAt(a, 0)));
        const std::vector<dom::Element*> options = dom::optionsOf(requireSelect(self));
        return index < options.size() ? hostElementValue(options[index]) : ev::null();
    });
    b.def("namedItem", 1, [](Value self, std::span<const Value> a) -> Value {
        const std::string name = hostDomString(argAt(a, 0));
        dom::Element* named = firstNamed(requireSelect(self), name);
        return named ? hostElementValue(named) : ev::null();
    });
    b.def("add", 1, addOption);
    // Without an argument it is ChildNode's: the select itself goes. (Arity 0,
    // so that no argument is one that was not given.)
    b.def("remove", 0, [](Value self, std::span<const Value> a) -> Value {
        dom::Element* select = requireSelect(self);
        if (a.empty()) hostRemoveNode(select);
        else removeOptionAt(select, jsToInt32(hostNumber(a[0])));
        return ev::undefined();
    });
}

void decorateDataListProto(ObjectBuilder& b) {
    b.accessor(
        "options",
        [](Value self, std::span<const Value>) -> Value {
            HostNodeState* st = hostNodeStateOfValue(self);
            if (!st || !st->el) return ev::undefined();
            return hostCachedMember(st, "options", [st] {
                const StateRef ref(st);
                return makeLiveCollection(
                    [ref] { return ref->el ? ref->el->querySelectorAll("option") : std::vector<dom::Element*>{}; });
            });
        },
        nullptr);
}

void installOptionsCollectionMembers() {
    const ev::GlobalValue ctor = ev::globalValue("HTMLOptionsCollection");
    if (!ctor.found || !ev::isObject(ctor.value)) return;
    ObjectBuilder b(ev::getProperty(ctor.value, "prototype"));
    b.accessor("length", &lengthOf, &setLength);
    b.accessor(
        "selectedIndex",
        [](Value self, std::span<const Value>) -> Value {
            return ev::fromDouble(dom::selectedIndexOf(requireSelect(self)));
        },
        [](Value self, std::span<const Value> a) -> Value {
            const int32_t index = jsToInt32(hostNumber(argAt(a, 0)));
            dom::setSelectedIndexOf(requireSelect(self), index);
            return ev::undefined();
        });
    b.def("add", 1, addOption);
    b.def("remove", 1, [](Value self, std::span<const Value> a) -> Value {
        const int32_t index = jsToInt32(hostNumber(argAt(a, 0)));
        removeOptionAt(requireSelect(self), index);
        return ev::undefined();
    });
}

}  // namespace bro::bronze_host
