#pragma once

// makeListProxy (host_list_proxy.cpp): a live list of the DOM as WebIDL's
// legacy platform object (WebIDL 3.9), a Proxy whose own properties are the
// list's indices, then the names of its items, then whatever a script set on
// it.
//
// An index or a name of the list is read-only: a set, a delete or a define of
// one is refused, which strict code sees as a TypeError. A name never hides a
// member of the prototype nor a property set before there was an item of that
// name.

#include "bronze_host/host_class.h"

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

struct ListView {
    // The interface's prototype, which has the list's members (`length`,
    // `item`): they find the list they are called on with listViewOf().
    Value proto = ev::undefined();

    std::function<uint32_t()> length;
    // False past the end.
    std::function<bool(uint32_t index, Value& out)> item;

    // The named properties; none of the three for a list without them.
    std::function<bool(const std::string& name)> hasName;
    std::function<bool(const std::string& name, Value& out)> named;
    std::function<std::vector<std::string>()> names;

    // `list[index] = value`, for a list which takes one.
    std::function<void(uint32_t index, Value value)> setItem;

    // For the members of one interface: what they read beside the list.
    uint32_t kindTag = 0;
    std::shared_ptr<void> state;
};

Value makeListProxy(ListView view);

// The view behind a list made here, or null for any other value (an object
// which only inherits from a list among them).
const ListView* listViewOf(Value list);

// The `state` of a list of that kind, or null.
void* listViewState(Value list, uint32_t kindTag);

// Reflect[name](...args), of at most four; what it throws propagates.
Value reflectCall(const char* name, std::initializer_list<Value> args);

}  // namespace bro::bronze_host
