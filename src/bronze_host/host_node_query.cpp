// What Node.prototype answers about the tree: where a node is against
// another, whether two are equal, the root, the namespaces in scope, and
// normalize(). One copy serves every node; a document is its documentNode()
// here (hostAnyNodeOf), whose children walk up to it by dom::treeParent.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "dom/document_type.h"
#include "dom/element.h"
#include "dom/insertion.h"
#include "dom/namespaced_attributes.h"
#include "dom/shadow_root.h"
#include "dom/text_offsets.h"

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

constexpr int kDisconnected = 1, kPreceding = 2, kFollowing = 4, kContains = 8, kContainedBy = 16, kByAddress = 32;

dom::Node* receiver(Value self) {
    dom::Node* n = hostAnyNodeOf(self);
    if (!n) ev::throwTypeError("Illegal invocation");
    return n;
}

bool inclusiveAncestor(const dom::Node* of, const dom::Node* n) {
    for (; n; n = dom::treeParent(n))
        if (n == of) return true;
    return false;
}

std::vector<dom::Node*> chainFromRoot(dom::Node* n) {
    std::vector<dom::Node*> out;
    for (; n; n = dom::treeParent(n)) out.push_back(n);
    std::reverse(out.begin(), out.end());
    return out;
}

int positionOf(dom::Node* other, dom::Node* self) {
    if (other == self) return 0;
    const std::vector<dom::Node*> a = chainFromRoot(other), b = chainFromRoot(self);
    if (a.front() != b.front()) {
        return kDisconnected | kByAddress | (std::less<dom::Node*>()(a.front(), b.front()) ? kPreceding : kFollowing);
    }
    size_t i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) ++i;
    if (i == a.size()) return kContains | kPreceding;
    if (i == b.size()) return kContainedBy | kFollowing;
    for (const dom::Node* k : a[i - 1]->childNodes()) {
        if (k == a[i]) return kPreceding;
        if (k == b[i]) return kFollowing;
    }
    return kDisconnected | kByAddress | kFollowing;
}

bool elementsEqual(dom::Element* a, dom::Element* b) {
    if (a->namespaceURI() != b->namespaceURI() || a->qualifiedName() != b->qualifiedName()) return false;
    if (a->attributes().size() != b->attributes().size() || a->hasAttribute("style") != b->hasAttribute("style"))
        return false;
    if (a->hasAttribute("style") && a->style().attributeText() != b->style().attributeText()) return false;
    for (const auto& [name, value] : a->attributes())
        if (!b->hasAttribute(name) || b->getAttribute(name) != value) return false;
    const dom::NamespacedAttributes *x = a->namespacedAttributes(), *y = b->namespacedAttributes();
    if ((x ? x->list.size() : 0) != (y ? y->list.size() : 0)) return false;
    if (!x) return true;
    for (const dom::NamespacedAttribute& at : x->list) {
        const dom::NamespacedAttribute* other =
            dom::findNamespacedAttribute(b, at.ns, dom::attributeLocalName(at.ns, at.name));
        if (!other || other->value != at.value) return false;
    }
    return true;
}

bool nodesEqual(dom::Node* a, dom::Node* b) {
    if (a == b) return true;
    if (a->domType() != b->domType()) return false;
    if (const std::string* data = dom::characterDataOf(a)) {
        // (A processing instruction's name is its target.)
        return a->nodeName() == b->nodeName() && *data == *dom::characterDataOf(b);
    }
    if (a->nodeType() == dom::NodeType::DocumentType) {
        const auto* x = static_cast<const dom::DocumentType*>(a);
        const auto* y = static_cast<const dom::DocumentType*>(b);
        return x->name() == y->name() && x->publicId() == y->publicId() && x->systemId() == y->systemId();
    }
    if (a->nodeType() == dom::NodeType::Element &&
        !elementsEqual(static_cast<dom::Element*>(a), static_cast<dom::Element*>(b)))
        return false;
    const auto &x = a->childNodes(), &y = b->childNodes();
    if (x.size() != y.size()) return false;
    for (size_t i = 0; i < x.size(); ++i)
        if (!nodesEqual(x[i], y[i])) return false;
    return true;
}

// The element whose scope a namespace lookup on `n` begins in.
dom::Element* scopeOf(dom::Node* n) {
    switch (n->nodeType()) {
        case dom::NodeType::Element: return static_cast<dom::Element*>(n);
        case dom::NodeType::Document: return n->document()->documentElement();
        case dom::NodeType::DocumentType:
        case dom::NodeType::DocumentFragment: return nullptr;
        default: return n->parentElement();
    }
}

std::string prefixOf(const dom::Element* el) {
    const std::string name = el->qualifiedName();
    const size_t colon = name.find(':');
    return colon == std::string::npos ? std::string() : name.substr(0, colon);
}

// "" is no namespace.
std::string namespaceFor(dom::Element* el, const std::string& prefix) {
    if (!el) return {};
    if (prefix == "xml") return "http://www.w3.org/XML/1998/namespace";
    if (prefix == "xmlns") return "http://www.w3.org/2000/xmlns/";
    const std::string attr = prefix.empty() ? "xmlns" : "xmlns:" + prefix;
    for (; el; el = el->parentElement()) {
        const std::string ns = el->namespaceURI();
        if (!ns.empty() && prefixOf(el) == prefix) return ns;
        if (el->hasAttribute(attr)) return el->getAttribute(attr);
    }
    return {};
}

std::string prefixFor(dom::Element* el, const std::string& ns) {
    for (; el; el = el->parentElement()) {
        if (const std::string own = prefixOf(el); !own.empty() && el->namespaceURI() == ns) return own;
        for (const auto& [name, value] : el->attributes())
            if (value == ns && name.rfind("xmlns:", 0) == 0) return name.substr(6);
    }
    return {};
}

std::string nullableText(Value v) {
    return ev::isNull(v) || ev::isUndefined(v) ? std::string() : hostDomString(v);
}

Value nullOr(const std::string& s) { return s.empty() ? ev::null() : ev::fromUtf8(s); }

}  // namespace

void installNodeQueries(ObjectBuilder& b) {
    // Null, and set to no effect, but for character data.
    b.accessor("nodeValue", [](Value, std::span<const Value>) { return ev::null(); },
               [](Value, std::span<const Value>) { return ev::undefined(); });
    b.accessor("isConnected", [](Value self, std::span<const Value>) {
        dom::Node* n = receiver(self);
        // (A document's own children, its element aside, are only under it.)
        dom::Document* doc = n->document();
        return ev::fromBool(hostIsConnected(n) || (doc && inclusiveAncestor(doc->documentNode(), n)));
    }, nullptr);
    b.def("contains", 1, [](Value self, std::span<const Value> a) {
        dom::Node* n = receiver(self);
        dom::Node* other = hostAnyNodeOf(argAt(a, 0));
        return ev::fromBool(other && inclusiveAncestor(n, other));
    });
    b.def("hasChildNodes", 0, [](Value self, std::span<const Value>) {
        return ev::fromBool(!receiver(self)->childNodes().empty());
    });
    b.def("isSameNode", 1, [](Value self, std::span<const Value> a) {
        return ev::fromBool(receiver(self) == hostAnyNodeOf(argAt(a, 0)));
    });
    b.def("isEqualNode", 1, [](Value self, std::span<const Value> a) {
        dom::Node* n = receiver(self);
        dom::Node* other = hostAnyNodeOf(argAt(a, 0));
        return ev::fromBool(other && nodesEqual(n, other));
    });
    b.def("compareDocumentPosition", 1, [](Value self, std::span<const Value> a) {
        dom::Node* n = receiver(self);
        const Value v = argAt(a, 0);
        dom::Node* other = hostAnyNodeOf(v);
        if (!other) {
            // An Attr is a node of its own here, in no tree.
            if (ev::isObject(v) && ev::toDouble(ev::getProperty(v, "nodeType")) == 2.0)
                return ev::fromDouble(kDisconnected | kByAddress | kFollowing);
            return ev::throwTypeError("Failed to execute 'compareDocumentPosition' on 'Node': parameter 1 is not of "
                                      "type 'Node'.");
        }
        return ev::fromDouble(positionOf(other, n));
    });
    b.def("getRootNode", 0, [](Value self, std::span<const Value> a) {
        dom::Node* n = receiver(self);
        // {composed: true} steps out of a shadow tree onto its host.
        const Value options = argAt(a, 0);
        const bool composed = ev::isObject(options) && ev::toBool(ev::getProperty(options, "composed"));
        for (;;) {
            if (dom::Node* parent = dom::treeParent(n)) {
                n = parent;
                continue;
            }
            auto* sr = composed ? dynamic_cast<dom::ShadowRoot*>(n) : nullptr;
            if (!sr || !sr->host()) return hostNodeValue(n);
            n = sr->host();
        }
    });
    b.def("normalize", 0, [](Value self, std::span<const Value>) {
        dom::normalizeText(receiver(self));
        return ev::undefined();
    });
    b.def("lookupNamespaceURI", 1, [](Value self, std::span<const Value> a) {
        dom::Node* n = receiver(self);
        return nullOr(namespaceFor(scopeOf(n), nullableText(argAt(a, 0))));
    });
    b.def("lookupPrefix", 1, [](Value self, std::span<const Value> a) {
        dom::Node* n = receiver(self);
        const std::string ns = nullableText(argAt(a, 0));
        return ns.empty() ? ev::null() : nullOr(prefixFor(scopeOf(n), ns));
    });
    b.def("isDefaultNamespace", 1, [](Value self, std::span<const Value> a) {
        dom::Node* n = receiver(self);
        return ev::fromBool(namespaceFor(scopeOf(n), {}) == nullableText(argAt(a, 0)));
    });
}

}  // namespace bro::bronze_host
