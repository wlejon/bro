#pragma once

// The DOM's list interfaces (host_dom_lists.cpp): NodeList (DOM §4.2.10.1),
// HTMLCollection (§4.2.10.2), and HTML's HTMLOptionsCollection and
// HTMLFormControlsCollection, as interface objects a page can name
// (`x instanceof NodeList`, `NodeList.prototype.forEach`) and the list
// objects the DOM answers with.
//
// A static list (querySelectorAll) is an ordinary object born on
// NodeList.prototype holding its nodes as indexed properties. A live list is a
// list proxy (host_list_proxy.h) on its interface's prototype whose length and
// indices are read from the tree at each access: childNodes and children are
// one such object per node (`el.children === el.children`), cached on the
// node's entry.

#include "bronze_host/host_class.h"

#include <functional>
#include <vector>

namespace bro::dom {
class Node;
class Element;
}  // namespace bro::dom

namespace bro::bronze_host {

struct HostNodeState;

// NodeList, HTMLCollection, HTMLOptionsCollection, HTMLFormControlsCollection:
// constructors that throw (the web's "Illegal constructor") and the
// prototypes the list objects are born on. Once per realm, with the HTML
// interfaces.
void installDomListInterfaces();

// The prototypes of DOMTokenList (classList, relList), DOMStringMap (dataset)
// and MediaQueryList (matchMedia), installed with the lists; their members are
// the objects' own (host_element_dataset.cpp, host_matchmedia.cpp).
Value domTokenListProto();
Value domStringMapProto();
Value mediaQueryListProto();

// Implemented on host_element_dataset.cpp; attached to DOMTokenList.prototype once per realm.
void decorateDomTokenListProto(ObjectBuilder& b);

// querySelectorAll's: the nodes as they were when it ran.
Value makeStaticNodeList(const std::vector<dom::Element*>& nodes);

// A live NodeList over what `items` answers at each read.
Value makeLiveNodeList(std::function<std::vector<dom::Node*>()> items);
// A live NodeList over a list the DOM keeps (a node's children), read in
// place at each read; `list` answers null once the node is gone.
Value makeLiveNodeListOver(std::function<const std::vector<dom::Node*>*()> list);

enum class CollectionKind { HTMLCollection, FormControls, RadioNodes };

// A live HTMLCollection (a form's HTMLFormControlsCollection, a RadioNodeList)
// over what `items` answers at each read: indices, then the named properties
// (an element's id, or its name attribute) that the prototype's members do not
// shadow. (A select's options are host_select_options.cpp's.)
// With a `version`, `items` is asked only when that number has changed, so a
// loop over the indices does not make the list at each of them.
Value makeLiveCollection(std::function<std::vector<dom::Element*>()> items,
                         CollectionKind kind = CollectionKind::HTMLCollection,
                         std::function<uint64_t()> version = {});

// node.childNodes and parentNode.children: live, the same object every time.
Value hostChildNodesList(HostNodeState* st);
Value hostChildrenCollection(HostNodeState* st);

// `st`'s own object called `name`, made at the first ask: the same one every
// time after ([SameObject]).
Value hostCachedMember(HostNodeState* st, const char* name, const std::function<Value()>& make);

}  // namespace bro::bronze_host
