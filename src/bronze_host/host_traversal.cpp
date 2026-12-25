// What js/traversal.js walks the tree with, on `__bro_dom_extras`:
//
//   isNode(v)                          whether v is a node, a document included
//   following(node, root, show, skip)  the next node in tree order under root
//                                      that the whatToShow mask lets through,
//                                      node's subtree passed over with `skip`
//   position(root)                     a NodeIterator's place (dom::IteratorPosition)
//   positionStep(p, forward, show)     moves it past a shown node: that node, or null
//   positionMove(p, to)                p to where `to` is
//   positionNode(p), positionBefore(p)

#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "dom/node_iterator.h"

#include <memory>
#include <span>

namespace bro::bronze_host {

namespace {

HostClass g_positionClass;

dom::IteratorPosition* positionOf(std::span<const Value> a, size_t i) {
    return static_cast<dom::IteratorPosition*>(g_positionClass.unwrap(argAt(a, i)));
}

}  // namespace

void installTraversalHooks(ObjectBuilder& b) {
    g_positionClass.install("NodeIteratorPosition", 0, nullptr, nullptr, /*global=*/false);

    b.def("isNode", 1, [](Value, std::span<const Value> a) -> Value {
        return ev::fromBool(hostAnyNodeOf(argAt(a, 0)) != nullptr);
    });
    b.def("following", 4, [](Value, std::span<const Value> a) -> Value {
        dom::Node* node = hostAnyNodeOf(argAt(a, 0));
        const dom::Node* root = hostAnyNodeOf(argAt(a, 1));
        const uint32_t show = u32At(a, 2);
        bool skip = boolAt(a, 3);
        while (node) {
            node = dom::followingUnder(node, root, skip);
            skip = false;
            if (node && dom::shownBy(show, node)) break;
        }
        return hostNodeValue(node);
    });
    b.def("position", 1, [](Value, std::span<const Value> a) -> Value {
        dom::Node* root = hostAnyNodeOf(argAt(a, 0));
        if (!root) return ev::null();
        return g_positionClass.createInstance(std::make_unique<dom::IteratorPosition>(root));
    });
    b.def("positionStep", 3, [](Value, std::span<const Value> a) -> Value {
        dom::IteratorPosition* p = positionOf(a, 0);
        return hostNodeValue(p ? p->step(boolAt(a, 1), u32At(a, 2)) : nullptr);
    });
    b.def("positionMove", 2, [](Value, std::span<const Value> a) -> Value {
        dom::IteratorPosition* p = positionOf(a, 0);
        const dom::IteratorPosition* to = positionOf(a, 1);
        if (p && to) p->moveTo(*to);
        return ev::undefined();
    });
    b.def("positionNode", 1, [](Value, std::span<const Value> a) -> Value {
        const dom::IteratorPosition* p = positionOf(a, 0);
        return hostNodeValue(p ? p->node() : nullptr);
    });
    b.def("positionBefore", 1, [](Value, std::span<const Value> a) -> Value {
        const dom::IteratorPosition* p = positionOf(a, 0);
        return ev::fromBool(p && p->before());
    });
}

}  // namespace bro::bronze_host
