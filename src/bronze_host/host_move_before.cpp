// ParentNode.moveBefore (DOM 4.2.6): moves a node inside its own tree without
// taking it out, so focus, an open popover or modal dialog, and a custom
// element's connection survive, which insertBefore resets. A frame's document,
// animations, scroll offsets and media go by whether their element is in the
// document when they are next looked at, and never see it out of it.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_selected_content.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "dom/document_type.h"
#include "dom/element.h"
#include "dom/insertion.h"
#include "dom/node.h"
#include "dom/shadow_root.h"

#include <span>
#include <string>

namespace bro::bronze_host {

namespace {

const dom::Node* composedParent(const dom::Node* n) {
    if (const dom::Node* p = dom::treeParent(n)) return p;
    const auto* shadow = dynamic_cast<const dom::ShadowRoot*>(n);
    return shadow ? shadow->host() : nullptr;
}

const dom::Node* composedRoot(const dom::Node* n) {
    while (const dom::Node* p = composedParent(n)) n = p;
    return n;
}

bool holds(const dom::Node* outer, const dom::Node* inner) {
    for (const dom::Node* n = inner; n; n = composedParent(n)) {
        if (n == outer) return true;
    }
    return false;
}

Value refuse(const char* name, const std::string& why) {
    return ev::throwValue(
        hostMakeDomError(name, "Failed to execute 'moveBefore': " + why));
}

Value moveBefore(Value self_, std::span<const Value> a) {
    dom::Node* parent = hostAnyNodeOf(self_);
    if (!parent) return ev::undefined();
    dom::Node* node = hostAnyNodeOf(argAt(a, 0));
    if (!node) return ev::throwTypeError("moveBefore: parameter 1 is not a node");
    const Value refValue = argAt(a, 1);
    dom::Node* ref = hostAnyNodeOf(refValue);
    if (!ref && (a.size() < 2 || !(ev::isNull(refValue) || ev::isUndefined(refValue)))) {
        return ev::throwTypeError("moveBefore: parameter 2 is not a node or null");
    }

    if (composedRoot(parent) != composedRoot(node)) {
        return refuse("HierarchyRequestError", "the node is not in the same tree as its new parent.");
    }
    if (holds(node, parent)) {
        return refuse("HierarchyRequestError", "the node contains its new parent.");
    }
    const dom::NodeType type = node->nodeType();
    if (type != dom::NodeType::Element && type != dom::NodeType::Text &&
        type != dom::NodeType::Comment) {
        return refuse("HierarchyRequestError", "only an element or character data can be moved.");
    }
    switch (dom::checkInsertion(parent, node, ref, /*replacing=*/false)) {
    case dom::InsertError::None: break;
    case dom::InsertError::HierarchyRequest:
        return refuse("HierarchyRequestError", "the new parent may not have this node there.");
    case dom::InsertError::NotFound:
        return refuse("NotFoundError", "the node to move before is not a child of this node.");
    }

    if (ref == node) ref = dom::siblingAfter(node);
    dom::moveUnder(parent, node, ref);
    if (type == dom::NodeType::Element) {
        selectedContentMoved(static_cast<dom::Element*>(node));
        onCustomElementMoved(static_cast<dom::Element*>(node));
    }
    return ev::undefined();
}

}  // namespace

// (No declared arity: a missing second argument throws, an undefined one does not.)
void installMoveBefore(ObjectBuilder& b) { b.def("moveBefore", 0, moveBefore); }

}  // namespace bro::bronze_host
