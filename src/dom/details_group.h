#pragma once

// <details>: at most one of those with the same non-empty `name` in a tree is
// open, and each change of `open`, whoever made it, is told to the host, which
// fires `toggle` (bronze_host/host_toggle_events.cpp).

#include <string_view>

namespace bro::dom {

class Element;
class Node;

/// `el`'s `open` came or went; `wasOpen` is what it was.
using DetailsToggleHook = void (*)(Element* el, bool wasOpen);
void setDetailsToggleHook(DetailsToggleHook hook);

/// An attribute of a <details> that has just been written or removed; `had`
/// says whether it was there before.
void noteDetailsAttribute(Element* el, std::string_view name, bool had);

/// `node` has just come into a tree with all that is in it: an open <details>
/// there closes when another of its group is open already.
void noteDetailsInserted(Node* node);

}  // namespace bro::dom
