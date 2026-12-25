#pragma once

#include "bronze_host/host_class.h"

#include <span>

namespace bro::dom {
class Document;
class ShadowRoot;
}

namespace bro::bronze_host {

const HostClass& shadowRootHostClass();
void installShadowRootClass();
Value hostShadowRootValue(dom::ShadowRoot* sr);
void decorateElementShadow(ObjectBuilder& b);
// HTMLSlotElement's assign, assignedNodes and assignedElements.
void decorateSlotProto(ObjectBuilder& b);
// `assignedSlot`, of elements and text nodes.
Value assignedSlotOf(Value self, std::span<const Value>);

// DocumentOrShadowRoot (host_document_or_shadow.cpp): of `doc`, seen from
// `root`, or from the document for null. An element in a shadow tree that is
// out of sight is its host.
Value activeElementIn(dom::Document* doc, dom::ShadowRoot* root);
Value elementFromPointIn(dom::Document* doc, dom::ShadowRoot* root, std::span<const Value> a);
Value elementsFromPointIn(dom::Document* doc, dom::ShadowRoot* root, std::span<const Value> a);

}  // namespace bro::bronze_host
