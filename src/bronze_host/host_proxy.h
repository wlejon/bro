#pragma once

// makeHostProxy (host_proxy.cpp): the property trap behind `style`, computed
// style, `dataset`, and `localStorage`.

#include "embed/embed.h"

#include <functional>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace ev = bronze::embed;
using Value = bronze::Value;

// A live view whose keys are not known when it is built: `el.style`,
// `el.dataset`, the computed declaration, `localStorage`. Each callback is
// optional; one left empty behaves as the absence of that capability (no keys,
// no membership, dropped writes) rather than as an error.
//
// `get` returns true when it HANDLED the key — false means "no such property",
// which is how a style object distinguishes an unset CSS property (handled,
// answers "") from a name that is not a property at all.
struct HostProxyTraps {
    // Consulted before `get` and `has`, and never enumerated: the object's
    // fixed method surface, which on the web would sit on a prototype. May be
    // undefined for a view that has none.
    Value methods = ev::undefined();
    // The view's prototype (a list interface's, NodeList.prototype): the
    // proxy's target is born on it, so `instanceof` and getPrototypeOf
    // answer it, and a key `methods` does not answer is looked up along it
    // before `get` is asked (`constructor`, `item`, `toString`), as the named
    // properties of a WebIDL collection never shadow its prototype's members.
    Value proto = ev::undefined();
    std::function<bool(const std::string& key, Value& out)> get;
    std::function<void(const std::string& key, Value v)> set;
    std::function<bool(const std::string& key)> has;
    std::function<std::vector<std::string>()> ownKeys;
    std::function<void(const std::string& key)> remove;

    // An indexed view's fast path (a live list): an array-index key reads
    // item(i) (false: past the end, undefined), and "length" reads length(),
    // before `methods` and the prototype are asked and without the key
    // decoded. A page walking a list by index (childNodes[i]) pays one call a
    // read, not two failed lookups and a string.
    std::function<bool(uint32_t index, Value& out)> item;
    std::function<uint32_t()> length;

    // A CALLABLE view. The four live views this file was written for are data,
    // and an empty object target is all they need; a view standing in for a
    // FUNCTION in another engine is not, because [[Call]] and [[Construct]]
    // are the target's and no trap can conjure them. So such a caller supplies
    // its own callable target — an unnamed host function, so that it carries
    // no own `name`/`length` for the 10.5 invariants to check the traps
    // against — and the two traps that forward through it.
    // Optional typed payload for shared prototype/method surfaces (e.g.
    // DOMTokenList.prototype or shared CSSStyleDeclaration methods): a method
    // unwraps `this` via hostProxyState(self, expectedKindTag) with zero
    // per-instance closures.
    uint32_t kindTag = 0;
    std::shared_ptr<void> state;

    Value target = ev::undefined();
    std::function<Value(Value thisValue, std::span<const Value> args)> apply;
    std::function<Value(std::span<const Value> args)> construct;
};

// The proxy itself. Builds its own empty target — see host_proxy.cpp for why
// the target must stay empty for the 10.5 invariants to stay vacuous.
Value makeHostProxy(HostProxyTraps traps);

// Unwrap the shared payload attached via `HostProxyTraps::state` when `val`
// (either the Proxy or its internal target) matches `expectedKindTag`, or
// nullptr otherwise.
void* hostProxyState(Value proxyOrTarget, uint32_t expectedKindTag);

}  // namespace bro::bronze_host
